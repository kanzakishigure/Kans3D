#pragma once
#include "Kans3D/Renderer/Shading/Library/ShaderFamily.h"
#include "Kans3D/Renderer/Graph/RenderGraph.h"
#include "Kans3D/Renderer/View/RenderView.h"
#include "Kans3D/Renderer/Resource/RenderAssetCache.h"
#include "Kans3D/Renderer/Shading/Pipeline/FrameUniforms.h"
#include "Kans3D/Renderer/Shading/Library/InternalShader.h"
namespace Kans
{
    // Linear, dual quaternion, four vertex weights and four texture channels.
    constexpr unsigned SkinningKernelCount = 10 * 3;
    struct DeformationCache
    {
        struct Result
        {
            RenderHardware::Handle<RenderHardware::Buffer> Vertices;
            uint32_t                                       Stride, Users;
            std::shared_ptr<FrameUniforms>                 Lease;
        };
        std::weak_ptr<CameraWork> Batch;
        uint64_t Serial = 0, Shared = 0, Dispatches = 0;
        // Keyed by vertices, pose, pose version and whether normals/tangents are written.
        std::map<std::tuple<const RenderHardware::Buffer*,
                            const SkinningPose*,
                            uint64_t,
                            bool,
                            unsigned,
                            const RenderHardware::Texture*>,
                 Result>
                                                                                Results;
        std::array<RenderHardware::Handle<RenderHardware::ComputePipeline>, SkinningKernelCount> Pipelines;
        std::vector<std::shared_ptr<FrameUniforms>>                             Pool;
    };
    namespace DeformationDetail
    {
        using namespace RenderHardware;
        struct Deformation
        {
            Handle<RenderHardware::Buffer> Vertices;
            GraphBuffer                    Resource;
            uint32_t                       Stride = 0;
            std::shared_ptr<FrameUniforms> Lease;
        };

        class FrameDeformation
        {
            struct Dispatch
            {
                Handle<ComputePipeline> Pipeline;
                Handle<BindGroup>       Group;
                uint32_t                Vertices, Width, Height;
            };

        public:
            FrameDeformation(RenderGraph&      graph,
                             RenderAssetCache* assets,
                             Device&           device,
                             ShadowStatistics* shadows = nullptr) :
                m_Graph(graph), m_Assets(assets), m_Device(device), m_Stats(shadows)
            {}
            ~FrameDeformation()
            {
                if (m_Storage)
                    m_Storage->End();
            }

            Deformation Get(const GpuMesh&                 mesh,
                            Handle<RenderHardware::Buffer> palette,
                            const Ref<const SkinningPose>& pose,
                            bool                           attributes,
                            unsigned                       variant = 0,
                            Handle<RenderHardware::Texture>                blend   = {},
                            Handle<RenderHardware::Sampler>                sampler = {})
            {
                auto& cache = m_Assets->Deformations;
                if (!cache)
                    cache = std::make_shared<DeformationCache>();
                const auto serial = m_Device.GetFrameSerials().first;
                const auto batch  = m_Assets->CameraBatch.lock();
                if ((batch && cache->Batch.lock() != batch) || (!batch && cache->Serial != serial))
                {
                    cache->Batch = batch;
                    cache->Results.clear();
                    cache->Shared = cache->Dispatches = 0;
                }
                cache->Serial           = serial;
                const auto     version  = pose ? pose->Version : 0;
                const unsigned consumer = m_Stats ? 1 : 2;
                // Positions sit at offset 0 in both layouts, so a positions request may reuse an attribute
                // result; an attribute request never reuses a positions-only one.
                if (!attributes)
                    if (auto wide =
                            cache->Results.find({mesh.Vertices.get(), pose.get(), version, true, variant, blend.get()});
                        wide != cache->Results.end() && wide->second.Vertices)
                        attributes = true;
                auto& result =
                    cache->Results[{mesh.Vertices.get(), pose.get(), version, attributes, variant, blend.get()}];
                if (result.Vertices)
                {
                    if (!(result.Users & consumer))
                        ++cache->Shared;
                    result.Users |= consumer;
                    return {result.Vertices,
                            m_Graph.ImportBuffer("Shadow deformed vertices", result.Vertices),
                            result.Stride,
                            result.Lease};
                }
                Deformation deformation;
                if (!palette)
                {
                    const auto& rest = mesh.RestPaletteData;
                    palette          = m_Device.CreateBuffer(
                        {rest.size() * sizeof(glm::mat4), BufferUsage::Storage, MemoryUsage::Upload});
                    palette->Write(0, rest.data(), rest.size() * sizeof(glm::mat4));
                }

                const bool                                    smooth = attributes && bool(mesh.SmoothNormals);
                std::array<Handle<RenderHardware::Buffer>, 5> inputs {mesh.Vertices,
                                                                      mesh.Skin,
                                                                      palette,
                                                                      mesh.MorphDeltas ? mesh.MorphDeltas : palette,
                                                                      smooth ? mesh.SmoothNormals : palette};
                const auto                                    limit  = m_Device.GetBufferLimits();
                const auto                                    stride = attributes ? DeformedStride : PositionStride;
                const auto                                    bytes  = uint64_t(mesh.VertexCount) * stride;
                if (!bytes || bytes > (std::min)(limit.MaxBufferBytes, limit.MaxStorageBytes) ||
                    std::any_of(inputs.begin(), inputs.end(), [&](const auto& buffer) {
                        return !buffer || !(uint32_t(buffer->GetDesc().Usage) & uint32_t(BufferUsage::Storage)) ||
                               buffer->GetDesc().Bytes > limit.MaxStorageBytes;
                    }))
                    return deformation;

                const auto groups = 1 + (mesh.VertexCount - 1) / SkinningGroupSize;
                const auto count  = m_Device.GetComputeLimits().MaxGroupCount;
                if (!count[0] || !count[1] || uint64_t(groups) > uint64_t(count[0]) * count[1])
                    return deformation;
                const auto width = (std::min)(groups, count[0]);

                const unsigned kernel = 3 * variant + unsigned(attributes) + unsigned(smooth);
                auto& pipeline = cache->Pipelines.at(kernel);
                if (!pipeline)
                {
                    const auto* name = !attributes ? "Shadow skinning positions" :
                                       smooth      ? "Shadow skinning with smooth normals" :
                                                     "Shadow skinning attributes";
                    const auto& shader = Shaders::SkinDeformation(kernel).Product();
                    if (const auto* error = std::get_if<AssetError>(&shader))
                        throw std::runtime_error(error->Message);
                    // These buffers are bound whole. Set 1 avoids consuming dynamic descriptor slots.
                    BindGroupLayoutDesc layout {1};
                    for (uint32_t i = 0; i < inputs.size(); ++i)
                        layout.Entries.push_back({i, BindingType::ReadOnlyStorageBuffer});
                    layout.Entries.push_back({uint32_t(inputs.size()), BindingType::StorageBuffer});
                    if (blend)
                        layout.Entries.push_back({6, BindingType::CombinedTextureSampler});
                    pipeline = m_Device.CreateComputePipeline({m_Device.CreateShader(std::get<ShaderData>(shader)),
                                                               {m_Device.CreateBindGroupLayout(layout)},
                                                               sizeof(uint32_t),
                                                               name});
                }
                Handle<RenderHardware::Buffer> output;
                try
                {
                    if (!m_Storage)
                        m_Storage = FrameUniforms::Acquire(cache->Pool);
                    output = m_Storage->AcquireBuffer(
                        m_Device,
                        {size_t(bytes),
                         BufferUsage::Vertex | BufferUsage::Storage | BufferUsage::CopySource |
                             (m_Device.GetRayTracingCapabilities().AccelerationStructures ? BufferUsage::AccelerationStructureInput :
                                                                              BufferUsage {}),
                         MemoryUsage::DeviceLocal,
                         "Shadow deformed vertices"});
                    if (palette != mesh.BindPalette && pose && !pose->Palette.empty())
                    {
                        // A retained compute descriptor must not pin the mutable palette in the asset cache.
                        // Snapshot the packed palette into this lease and reuse its descriptor after the fence.
                        auto& snapshot = m_Palettes[palette.get()];
                        if (!snapshot)
                        {
                            const auto& data   = m_Assets->GetSkinningPaletteData(pose, &mesh);
                            auto        upload = m_Storage->AcquireBuffer(m_Device,
                                                                          {palette->GetDesc().Bytes,
                                                                           BufferUsage::Storage,
                                                                           MemoryUsage::Upload,
                                                                           "Shadow skinning palette"});
                            upload->Write(0, data.data(), data.size() * sizeof(glm::mat4));
                            snapshot = std::move(upload);
                        }
                        inputs[2] = snapshot;
                        if (!mesh.MorphDeltas)
                            inputs[3] = snapshot;
                        if (!smooth)
                            inputs[4] = snapshot;
                    }
                }
                catch (const std::runtime_error&)
                {
                    return deformation;
                }
                deformation = {output, m_Graph.ImportBuffer("Shadow deformed vertices", output), stride, m_Storage};
                if (!m_Dispatches)
                {
                    m_Dispatches = std::make_shared<std::vector<Dispatch>>();
                    m_Pass       = m_Graph.AddPass(
                        "Shadow skinning",
                        GraphPassKind::Compute,
                        {},
                        [jobs = m_Dispatches, storage = m_Storage](auto& c) {
                            c.Commands.Retain(storage);
                            for (const auto& job : *jobs)
                            {
                                c.Commands.BindComputePipeline(job.Pipeline);
                                c.Commands.BindGroup(job.Group);
                                c.Commands.PushConstants(0, &job.Vertices, sizeof(job.Vertices));
                                c.Commands.Dispatch(job.Width, job.Height, 1);
                            }
                        },
                        false,
                        RenderGraph::Recording::Parallel);
                }
                BindGroupDesc group {pipeline->GetDesc().GroupLayouts.front()};
                for (uint32_t i = 0; i < inputs.size(); ++i)
                {
                    const auto& buffer = inputs[i];
                    const auto  id     = m_Graph.ImportBuffer("Shadow skinning input", buffer);
                    if (m_Inputs.insert(id.Index).second)
                        m_Graph.AddUse(m_Pass, {id, GraphAccess::StorageRead});
                    group.Entries.push_back({i, buffer, 0, buffer->GetDesc().Bytes});
                }
                m_Graph.AddUse(m_Pass, {deformation.Resource, GraphAccess::StorageWrite});
                group.Entries.push_back({uint32_t(inputs.size()), output, 0, size_t(bytes)});
                if (blend)
                    group.Entries.push_back({6, {}, 0, 0, blend, sampler});
                m_Dispatches->push_back(
                    {pipeline, m_Storage->Group(m_Device, group), mesh.VertexCount, width, 1 + (groups - 1) / width});
                result = {output, stride, consumer, m_Storage};
                ++cache->Dispatches;
                if (m_Stats)
                {
                    ++m_Stats->SkinningDispatches;
                    m_Stats->SkinningBytes += bytes;
                }
                return deformation;
            }

        private:
            RenderGraph&                                                                      m_Graph;
            RenderAssetCache*                                                                 m_Assets;
            std::shared_ptr<FrameUniforms>                                                    m_Storage;
            std::unordered_map<const RenderHardware::Buffer*, Handle<RenderHardware::Buffer>> m_Palettes;
            Device&                                                                           m_Device;
            ShadowStatistics*                                                                 m_Stats;
            GraphPass                                                                         m_Pass = 0;
            std::shared_ptr<std::vector<Dispatch>>                                            m_Dispatches;
            std::unordered_set<uint32_t>                                                      m_Inputs;
        };

    } // namespace DeformationDetail
    using DeformationDetail::FrameDeformation;
} // namespace Kans
