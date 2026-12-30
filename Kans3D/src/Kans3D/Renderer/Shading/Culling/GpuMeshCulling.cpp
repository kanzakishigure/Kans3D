#include "kspch.h"
#include "GpuMeshCulling.h"
#include <cstring>
#include "Kans3D/Renderer/View/RenderView.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFamily.h"
#include "Kans3D/Renderer/Shading/Library/InternalShader.h"

namespace Kans
{
    using namespace RenderHardware;

    namespace
    {
        struct CullCommand
        {
            uint32_t IndexCount, InstanceCount, FirstIndex;
            int32_t  VertexOffset;
            uint32_t FirstInstance, DrawCount;
            uint32_t TestedSections, FrustumSections, VisibleSections, FrustumInstances, TestedInstances,
                SubmissionCount;
        };
        static_assert(sizeof(CullCommand) == 48);
        static_assert(sizeof(GpuMeshInstance) == 160);

        const char* CullShader = R"(
layout(local_size_x=32) in;
struct Instance { mat4 world; mat4 normal; vec4 lower; vec3 upper; uint sectionCount; };
struct Matrices { mat4 world; mat4 normal; };
struct Command {
    uint indexCount, instanceCount, firstIndex;
    int vertexOffset;
    uint firstInstance, drawCount;
    uint testedSections, frustumSections, visibleSections, frustumInstances, testedInstances, submissionCount;
};
layout(std430,set=0,binding=0) readonly buffer Source { Instance source[]; };
layout(std430,set=0,binding=1) readonly buffer Batches { uint data[]; };
layout(std430,set=0,binding=2) writeonly buffer Vertices { Matrices visible[]; };
layout(std430,set=0,binding=3) writeonly buffer Commands { Command commands[]; };
#ifdef OCCLUSION
layout(set=0,binding=4) uniform sampler2D pyramid;
#endif
#ifdef SHADOW_VIEWS
struct CullView { mat4 clip; uint tableOffset, instanceOffset, commandOffset, padding; };
layout(std430,set=0,binding=4) readonly buffer Views { CullView views[]; };
#else
layout(push_constant) uniform View { mat4 clip; mat4 projection; };
#endif
shared uint flags[32], sections[32], offsets[32], emitted;

bool outsidePlane(vec4 plane, vec3 lower, vec3 upper) {
    vec3 extent = mix(lower, upper, greaterThanEqual(plane.xyz, vec3(0)));
    precise vec3 term = plane.xyz * extent;
    precise float distance = ((term.x + term.y) + term.z) + plane.w;
    float tolerance = 1e-5 * (abs(term.x) + abs(term.y) + abs(term.z) + abs(plane.w) + 1);
    return !isinf(distance) && distance < -tolerance;
}

bool inFrustum(Instance item, mat4 clipMatrix) {
    if (item.lower.w == 0) return true;
    vec3 lower = item.lower.xyz, upper = item.upper.xyz;
    mat4 rows = transpose(clipMatrix);
    return !outsidePlane(rows[3]+rows[0], lower, upper) && !outsidePlane(rows[3]-rows[0], lower, upper) &&
           !outsidePlane(rows[3]+rows[1], lower, upper) && !outsidePlane(rows[3]-rows[1], lower, upper) &&
           !outsidePlane(rows[2], lower, upper) && !outsidePlane(rows[3]-rows[2], lower, upper);
}

#ifdef OCCLUSION
bool occluded(Instance item) {
    if (item.lower.w == 0) return false;
    vec2 minimumUV = vec2(1), maximumUV = vec2(0);
    float nearestDepth = 1;
    for (uint corner = 0; corner < 8; ++corner) {
        bvec3 upper = notEqual(uvec3(corner) & uvec3(1,2,4), uvec3(0));
        vec4 p = projection * vec4(mix(item.lower.xyz, item.upper.xyz, upper), 1);
        if (any(isnan(p)) || any(isinf(p)) || p.w <= 1e-5 || p.z <= 0) return false;
        vec3 ndc = p.xyz / p.w;
        vec2 uv = ndc.xy * 0.5 + 0.5;
        minimumUV = min(minimumUV, uv);
        maximumUV = max(maximumUV, uv);
        nearestDepth = min(nearestDepth, ndc.z);
    }
    // Pad the projected bounds and test every touched footprint at the selected mip.
    // A clear or farther sample anywhere in the footprint keeps the instance visible.
    ivec2 size = textureSize(pyramid, 0);
    ivec2 lower = max(ivec2(floor(clamp(minimumUV, 0, 1) * size)) - 1, ivec2(0));
    ivec2 upper = min(ivec2(ceil(clamp(maximumUV, 0, 1) * size)) + 1, size - 1);
    ivec2 extent = max(upper - lower + 1, ivec2(1));
    int level = min(findMSB(max(extent.x, extent.y)), textureQueryLevels(pyramid) - 1);
    ivec2 last = textureSize(pyramid, level) - 1;
    lower = min(lower >> level, last);
    upper = min(upper >> level, last);
    for (int y = lower.y; y <= upper.y; ++y)
        for (int x = lower.x; x <= upper.x; ++x)
            if (!(texelFetch(pyramid, ivec2(x,y), level).r + 0.0001 < nearestDepth)) return false;
    return true;
}
#endif

void main() {
    uint batch = gl_WorkGroupID.x + gl_WorkGroupID.y * gl_NumWorkGroups.x;
    uint tableOffset = 0, instanceOffset = 0, commandOffset = 0;
#ifdef SHADOW_VIEWS
    CullView view = views[gl_WorkGroupID.z];
    mat4 clip = view.clip;
    tableOffset = view.tableOffset;
    instanceOffset = view.instanceOffset;
    commandOffset = view.commandOffset;
#endif
    uint batches = data[tableOffset];
    if (batch >= batches) return;
    uint descriptor = tableOffset + 1 + 7 * batch;
    uint start = data[descriptor], count = data[descriptor+1];
    uint lane = gl_LocalInvocationIndex;
    uint testedSections = 0, frustumSections = 0, visibleSections = 0, frustumCount = 0;
    if (lane == 0) emitted = 0;
    barrier();
    for (uint chunk = 0; chunk < count; chunk += gl_WorkGroupSize.x) {
        uint index = chunk + lane;
        Instance item;
        uint status = 0, sectionCount = 0;
        if (index < count) {
            item = source[data[tableOffset + 1 + batches*7 + start + index]];
            sectionCount = item.sectionCount;
            if (inFrustum(item, clip)) {
                status = 2;
#ifdef OCCLUSION
                if (occluded(item)) status = 1;
#endif
            }
        }
        flags[lane] = status;
        sections[lane] = sectionCount;
        barrier();
        if (lane == 0) {
            for (uint i = 0; i < min(count-chunk, gl_WorkGroupSize.x); ++i) {
                offsets[i] = emitted;
                testedSections += sections[i];
                if (flags[i] != 0) {
                    frustumCount++;
                    frustumSections += sections[i];
                }
                if (flags[i] == 2) {
                    emitted++;
                    visibleSections += sections[i];
                }
            }
        }
        barrier();
        if (status == 2) visible[instanceOffset + start + offsets[lane]] = Matrices(item.world, item.normal);
        barrier();
    }
    if (lane == 0) {
        commands[commandOffset + batch] = Command(data[descriptor+3], emitted, data[descriptor+2], int(data[descriptor+5]), data[descriptor+4],
                                                   uint(emitted != 0), testedSections, frustumSections, visibleSections,
                                                   frustumCount, count, data[descriptor+6]);
    }
}
)";
    } // namespace

    namespace
    {
        size_t StorageLimit(const Device& device)
        {
            const auto limits = device.GetBufferLimits();
            return size_t((std::min)({limits.MaxBufferBytes, limits.MaxStorageBytes, uint64_t(SIZE_MAX)}));
        }
    } // namespace

    GpuMeshInstance GpuMeshInstance::Make(const glm::mat4&       transform,
                                          const Bounds&          bounds,
                                          uint32_t               sections,
                                          const GpuMeshInstance* previous)
    {
        const bool sameTransform =
            previous && std::memcmp(&previous->Matrices.Transform, &transform, sizeof(transform)) == 0;
        if (sameTransform && previous->Sections == sections && previous->Lower.w == 1 &&
            std::memcmp(&previous->Lower, &bounds.Min, sizeof(bounds.Min)) == 0 &&
            std::memcmp(&previous->Upper, &bounds.Max, sizeof(bounds.Max)) == 0)
            return *previous;
        GpuMeshInstance result;
        result.Matrices.Transform = transform;
        result.Matrices.NormalMatrix =
            sameTransform ? previous->Matrices.NormalMatrix : glm::transpose(glm::inverse(transform));
        if (bounds.IsValid() && glm::all(glm::not_(glm::isnan(bounds.Min))) &&
            glm::all(glm::not_(glm::isinf(bounds.Min))) && glm::all(glm::not_(glm::isnan(bounds.Max))) &&
            glm::all(glm::not_(glm::isinf(bounds.Max))))
        {
            result.Lower = glm::vec4(bounds.Min, 1);
            result.Upper = bounds.Max;
        }
        result.Sections = sections;
        return result;
    }

    GraphBuffer GpuMeshSource::Update(RenderGraph& graph, Device& device, std::vector<GpuMeshInstance> instances)
    {
        m_UploadedSlots = 0;
        if (instances.empty())
            return {};
        const size_t bytes = instances.size() * sizeof(GpuMeshInstance);
        if (!m_Buffer || m_Buffer->GetDesc().Bytes < bytes)
        {
            m_Buffer = device.CreateBuffer({(std::min)(StorageLimit(device), bytes + bytes / 2),
                                            BufferUsage::Storage | BufferUsage::CopyDestination,
                                            MemoryUsage::DeviceLocal,
                                            "GPU mesh culling source"});
            m_Mirror.clear();
        }
        const auto source = graph.ImportBuffer("GPU mesh culling source", m_Buffer);
        struct Copy
        {
            size_t Source, Target, Bytes;
        };
        std::vector<Copy>            copies;
        std::vector<GpuMeshInstance> changed;
        for (size_t i = 0; i < instances.size(); ++i)
        {
            if (i < m_Mirror.size() && std::memcmp(&instances[i], &m_Mirror[i], sizeof(GpuMeshInstance)) == 0)
                continue;
            const size_t target = i * sizeof(GpuMeshInstance);
            if (copies.empty() || copies.back().Target + copies.back().Bytes != target)
                copies.push_back({changed.size() * sizeof(GpuMeshInstance), target, 0});
            copies.back().Bytes += sizeof(GpuMeshInstance);
            changed.push_back(instances[i]);
        }
        m_Mirror        = std::move(instances);
        m_UploadedSlots = changed.size();
        if (!changed.empty())
        {
            const size_t uploadBytes = changed.size() * sizeof(GpuMeshInstance);
            auto         upload      = device.CreateBuffer(
                {uploadBytes, BufferUsage::CopySource, MemoryUsage::Upload, "GPU mesh culling changed slots"});
            upload->Write(0, changed.data(), uploadBytes);
            // Keep the persistent mirror coherent even when a consuming draw pass is culled.
            graph.AddPass(
                "Upload changed mesh instances",
                GraphPassKind::Transfer,
                {{graph.ImportBuffer("GPU mesh culling upload", upload), GraphAccess::TransferRead},
                 {source, GraphAccess::TransferWrite}},
                [upload, source, copies = std::move(copies)](auto& c) {
                    for (const auto& copy : copies)
                        c.Commands.CopyBuffer(upload, copy.Source, c.Buffer(source), copy.Target, copy.Bytes);
                },
                true);
        }
        return source;
    }

    GpuMeshCullPass::GpuMeshCullPass(size_t capacity, bool reuseBatchTable) : m_ReusesBatchTable(reuseBatchTable)
    {
        if (!reuseBatchTable)
            m_Slots.reserve(capacity);
    }

    GpuMeshCullPass::Draw GpuMeshCullPass::BeginDraw() const
    {
        return {{m_Compacted, size_t(m_InstanceBase + m_Instances) * sizeof(InstanceMatrices)},
                m_Arguments,
                (m_CommandBase + m_Batches.size()) * sizeof(CullCommand),
                0,
                0,
                sizeof(CullCommand)};
    }

    void GpuMeshCullPass::AppendCommands(Draw&    draw,
                                         uint32_t start,
                                         uint32_t count,
                                         uint32_t firstIndex,
                                         uint32_t indexCount,
                                         int32_t  vertexOffset,
                                         bool     split,
                                         uint8_t  lod)
    {
        const uint32_t remaining = m_MaxDrawCount - draw.Commands;
        // Preserve submission order while letting large instance groups cull in parallel.
        constexpr uint32_t instancesPerWorkgroup = 128;
        const uint32_t     chunk = split ? (std::max)(instancesPerWorkgroup, (count - 1) / remaining + 1) : count;
        const auto firstInstance = m_InstanceBase + start - uint32_t(draw.Instances.Offset / sizeof(InstanceMatrices));
        for (uint32_t instance = 0; instance < count;)
        {
            const auto size = (std::min)(chunk, count - instance);
            m_Batches.push_back(
                {start + instance, size, firstIndex, indexCount, firstInstance + instance, vertexOffset, 0});
            if (lod || !m_CommandLods.empty())
            {
                m_CommandLods.resize(m_Batches.size());
                m_CommandLods.back() = lod;
            }
            ++draw.Commands;
            instance += size;
        }
    }

    GpuMeshCullPass::Draw GpuMeshCullPass::EndDraw(Draw draw)
    {
        const auto first = uint32_t(draw.ArgumentOffset / sizeof(CullCommand)) - m_CommandBase;
        if (draw.Commands > 1)
        {
            // Commands with no visible instances remain in place. Keeping their order also
            // keeps equal-depth results deterministic in passes that write color or stencil.
            m_Batches[first].SubmissionCount = draw.Commands;
            m_MultiDraws.emplace_back(first, draw.Commands);
            draw.CountOffset = draw.ArgumentOffset + offsetof(CullCommand, SubmissionCount);
        }
        else
            draw.CountOffset = draw.ArgumentOffset + offsetof(CullCommand, DrawCount);
        return draw;
    }

    bool GpuMeshCulling::Fits(Device& device, size_t instances)
    {
        const auto bytes  = StorageLimit(device);
        const auto limits = device.GetComputeLimits();
        return instances <= bytes / sizeof(GpuMeshInstance) &&
               instances <= uint64_t(limits.MaxGroupCount[0]) * limits.MaxGroupCount[1];
    }

    GpuMeshCullPass GpuMeshCulling::Prepare(Device& device, size_t capacity, bool reuseBatchTable)
    {
        GpuMeshCullPass result(capacity, reuseBatchTable);
        if (!capacity)
            return result;
        // All consumers declare vertex and indirect reads, so the graph serializes
        // the next dispatch before reusing these buffers for another light or phase.
        auto&      out  = m_Outputs;
        const auto grow = [&](auto& buffer, size_t bytes, BufferUsage usage, const char* name) {
            if (!buffer || buffer->GetDesc().Bytes < bytes)
                buffer = device.CreateBuffer(
                    {(std::min)(StorageLimit(device), bytes + bytes / 2), usage, MemoryUsage::DeviceLocal, name});
        };
        grow(out.Instances,
             capacity * sizeof(InstanceMatrices),
             BufferUsage::Storage | BufferUsage::Vertex,
             "GPU mesh culling compacted matrices");
        grow(out.Arguments,
             capacity * sizeof(CullCommand),
             BufferUsage::Storage | BufferUsage::Indirect | BufferUsage::CopySource,
             "GPU mesh culling arguments");
        result.m_Compacted = out.Instances;
        result.m_Arguments = out.Arguments;
        const auto capabilities = device.GetIndirectCapabilities();
        if (capabilities.MultiDraw && capabilities.FirstInstance)
            result.m_MaxDrawCount = (std::max)(1u, capabilities.MaxDrawCount);
        return result;
    }

    struct GpuMeshCulling::ShadowBatch
    {
        struct View
        {
            glm::mat4 Frustum;
            uint32_t  TableOffset, InstanceBase, CommandBase, Padding = 0;
        };
        static_assert(sizeof(View) == 80);

        Outputs                 Buffers;
        GraphBuffer             Source, Vertices, Arguments, Tables, Views, Readback;
        GraphPass               Pass;
        Handle<ComputePipeline> Pipeline;
        std::vector<View>       PendingViews;
        std::vector<uint32_t>   BatchTables;
        std::vector<Sample>     Samples;
        uint32_t                InstanceCount = 0, CommandCount = 0, WidestView = 0;
    };

    std::shared_ptr<GpuMeshCulling::ShadowBatch> GpuMeshCulling::BeginShadowBatch(RenderGraph& graph,
                                                                                  Device&      device,
                                                                                  GraphBuffer  source,
                                                                                  size_t       casters,
                                                                                  size_t       views,
                                                                                  bool         cache)
    {
        // Large scenes can keep using the per-view path when all views do not fit together.
        const auto storageRange = StorageLimit(device);
        if (!views || views * (cache ? 2 : 1) > device.GetComputeLimits().MaxGroupCount[2] ||
            casters > storageRange / sizeof(InstanceMatrices) / views)
            return {};

        const auto capacity = casters * views; // Static and movable caster lists are disjoint.
        auto&      outputs  = m_ShadowOutputs;
        if (!outputs.Instances || outputs.Instances->GetDesc().Bytes < capacity * sizeof(InstanceMatrices))
        {
            Outputs larger;
            try
            {
                larger.Instances = device.CreateBuffer({capacity * sizeof(InstanceMatrices),
                                                        BufferUsage::Storage | BufferUsage::Vertex,
                                                        MemoryUsage::DeviceLocal,
                                                        "Shadow cull compacted instances"});
                larger.Arguments =
                    device.CreateBuffer({capacity * sizeof(CullCommand),
                                         BufferUsage::Storage | BufferUsage::Indirect | BufferUsage::CopySource,
                                         MemoryUsage::DeviceLocal,
                                         "Shadow cull indirect commands"});
            }
            catch (const std::runtime_error&)
            {
                return {}; // Allocation pressure can still leave room for the single-view buffers.
            }
            outputs = std::move(larger);
        }

        if (!m_ShadowPipeline)
        {
            const BindGroupLayoutDesc desc {0,
                                            {{0, BindingType::ReadOnlyStorageBuffer},
                                             {1, BindingType::ReadOnlyStorageBuffer},
                                             {2, BindingType::StorageBuffer},
                                             {3, BindingType::StorageBuffer},
                                             {4, BindingType::ReadOnlyStorageBuffer}}};
            const auto*               name = "Shadow mesh culling";
            const auto&               shader = Shaders::MeshCull(2).Product();
            if (const auto* error = std::get_if<AssetError>(&shader))
                throw std::runtime_error(error->Message);
            m_ShadowPipeline = device.CreateComputePipeline(
                {device.CreateShader(std::get<ShaderData>(shader)), {device.CreateBindGroupLayout(desc)}, 0, name});
        }

        auto batch       = std::make_shared<ShadowBatch>();
        batch->Buffers   = outputs;
        batch->Source    = source;
        batch->Vertices  = graph.ImportBuffer("Shadow cull compacted instances", outputs.Instances);
        batch->Arguments = graph.ImportBuffer("Shadow cull indirect commands", outputs.Arguments);
        batch->Pipeline  = m_ShadowPipeline;
        batch->Pass      = graph.AddPass(
            "Shadow mesh culling",
            GraphPassKind::Compute,
            {{source, GraphAccess::StorageRead},
             {batch->Vertices, GraphAccess::StorageWrite},
             {batch->Arguments, GraphAccess::StorageWrite}},
            [batch](auto& c) {
                if (batch->PendingViews.empty())
                    return;
                BindGroupDesc                    group {batch->Pipeline->GetDesc().GroupLayouts.front()};
                const std::array<GraphBuffer, 5> inputs {
                    batch->Source, batch->Tables, batch->Vertices, batch->Arguments, batch->Views};
                for (uint32_t i = 0; i < inputs.size(); ++i)
                {
                    auto buffer = c.Buffer(inputs[i]);
                    group.Entries.push_back({i, buffer, 0, buffer->GetDesc().Bytes});
                }
                const auto width = (std::min)(batch->WidestView, c.Device.GetComputeLimits().MaxGroupCount[0]);
                c.Commands.BindComputePipeline(batch->Pipeline);
                c.Commands.BindGroup(c.Device.CreateBindGroup(group));
                c.Commands.Dispatch(width, 1 + (batch->WidestView - 1) / width, uint32_t(batch->PendingViews.size()));
                c.Commands.CopyBuffer(c.Buffer(batch->Arguments),
                                      0,
                                      c.Buffer(batch->Readback),
                                      0,
                                      batch->CommandCount * sizeof(CullCommand));
            },
            true);
        return batch;
    }

    GpuMeshCullPass
    GpuMeshCulling::PrepareShadowView(Device& device, size_t capacity, const ShadowBatch& batch, bool reuse)
    {
        GpuMeshCullPass result(capacity, reuse);
        result.m_Compacted      = batch.Buffers.Instances;
        result.m_Arguments      = batch.Buffers.Arguments;
        result.m_InstanceBase   = batch.InstanceCount;
        result.m_CommandBase    = batch.CommandCount;
        const auto capabilities = device.GetIndirectCapabilities();
        if (capabilities.MultiDraw && capabilities.FirstInstance)
            result.m_MaxDrawCount = (std::max)(1u, capabilities.MaxDrawCount);
        return result;
    }

    void GpuMeshCulling::AddShadowView(ShadowBatch&             batch,
                                       GpuMeshCullPass          pass,
                                       const glm::mat4&         frustum,
                                       std::vector<GraphUse>&   drawUses,
                                       std::string              name,
                                       std::optional<uint32_t>& tableOffset)
    {
        const auto commands = uint32_t(pass.m_Batches.size());
        if (!tableOffset)
        {
            constexpr auto batchWords = sizeof(GpuMeshCullPass::Batch) / sizeof(uint32_t);
            static_assert(batchWords == 7);
            const size_t offset = batch.BatchTables.size();
            tableOffset         = uint32_t(offset);
            batch.BatchTables.resize(offset + 1 + commands * batchWords + pass.m_Slots.size());
            auto* packed = batch.BatchTables.data() + offset;
            *packed++    = commands;
            std::memcpy(packed, pass.m_Batches.data(), commands * sizeof(GpuMeshCullPass::Batch));
            std::copy(pass.m_Slots.begin(), pass.m_Slots.end(), packed + commands * batchWords);
        }
        batch.PendingViews.push_back({frustum, *tableOffset, pass.m_InstanceBase, pass.m_CommandBase});
        batch.InstanceCount += pass.m_Instances;
        batch.CommandCount += commands;
        batch.WidestView = (std::max)(batch.WidestView, commands);

        drawUses.push_back({batch.Vertices, GraphAccess::VertexRead});
        drawUses.push_back({batch.Arguments, GraphAccess::IndirectRead});
        uint32_t recordedDraws = commands;
        for (const auto& draw : pass.m_MultiDraws)
            recordedDraws -= draw.second - 1;
        batch.Samples.push_back({{std::move(name), 0, 0, 0, 0, 0, 0, 0, 0, recordedDraws, DrawCategory::Shadow},
                                 {},
                                 commands,
                                 std::move(pass.m_MultiDraws),
                                 size_t(pass.m_CommandBase) * sizeof(CullCommand),
                                 std::move(pass.m_CommandLods), std::move(pass.m_CommandMeshlets)});
    }

    void GpuMeshCulling::ScheduleShadowBatch(RenderGraph& graph, Device& device, ShadowBatch& batch)
    {
        if (batch.PendingViews.empty())
            return;
        const auto upload = [&](const auto& data, const char* name) {
            const auto bytes  = data.size() * sizeof(data.front());
            auto       buffer = device.CreateBuffer({bytes, BufferUsage::Storage, MemoryUsage::Upload, name});
            buffer->Write(0, data.data(), bytes);
            const auto resource = graph.ImportBuffer(name, std::move(buffer));
            graph.AddUse(batch.Pass, {resource, GraphAccess::StorageRead});
            return resource;
        };
        batch.Tables   = upload(batch.BatchTables, "Shadow cull batch tables");
        batch.Views    = upload(batch.PendingViews, "Shadow cull views");
        auto readback  = device.CreateBuffer({batch.CommandCount * sizeof(CullCommand),
                                              BufferUsage::CopyDestination,
                                              MemoryUsage::Readback,
                                              "Shadow cull counters"});
        batch.Readback = graph.ImportBuffer("Shadow cull counters", readback);
        graph.AddUse(batch.Pass, {batch.Readback, GraphAccess::TransferWrite});
        for (auto& sample : batch.Samples)
        {
            sample.Readback = readback;
            m_Current.Samples.push_back(std::move(sample));
        }
    }

    void GpuMeshCulling::Schedule(RenderGraph&                    graph,
                                  Device&                         device,
                                  GpuMeshCullPass                 pass,
                                  GraphBuffer                     source,
                                  const glm::mat4&                frustum,
                                  std::vector<GraphUse>&          drawUses,
                                  std::string                     name,
                                  DrawCategory                    category,
                                  GraphTexture                    depthPyramid,
                                  const glm::mat4&                projection,
                                  Handle<RenderHardware::Buffer>* sharedBatches,
                                  GpuMeshCullPass::BatchTable*    cameraTable,
                                  std::shared_ptr<FrameUniforms>  storage)
    {
        if (pass.Empty())
            return;
        const bool occlusion = depthPyramid != GraphTexture(-1);
        auto&      pipeline  = m_Pipelines[occlusion];
        if (!pipeline)
        {
            BindGroupLayoutDesc desc {0,
                                      {{0, BindingType::ReadOnlyStorageBuffer},
                                       {1, BindingType::ReadOnlyStorageBuffer},
                                       {2, BindingType::StorageBuffer},
                                       {3, BindingType::StorageBuffer}}};
            if (occlusion)
            {
                desc.Entries.push_back({4, BindingType::CombinedTextureSampler});
                SamplerDesc sampler;
                sampler.Min = sampler.Mag = sampler.Mip = Filter::Nearest;
                m_Point                                 = device.CreateSampler(sampler);
            }
            const auto* shaderName = occlusion ? "Mesh frustum and occlusion culling" : "Mesh frustum culling";
            const auto& shader     = Shaders::MeshCull(occlusion).Product();
            if (const auto* error = std::get_if<AssetError>(&shader))
                throw std::runtime_error(error->Message);
            pipeline = device.CreateComputePipeline({device.CreateShader(std::get<ShaderData>(shader)),
                                                     {device.CreateBindGroupLayout(desc)},
                                                     128,
                                                     shaderName});
        }
        const uint32_t batches    = uint32_t(pass.m_Batches.size());
        auto           parameters = sharedBatches ? *sharedBatches : Handle<RenderHardware::Buffer>();
        constexpr auto batchWords = sizeof(GpuMeshCullPass::Batch) / sizeof(uint32_t);
        static_assert(sizeof(GpuMeshCullPass::Batch) == 7 * sizeof(uint32_t));
        if (cameraTable && cameraTable->Buffer && cameraTable->Batches.size() == batches &&
            cameraTable->Slots == pass.m_Slots &&
            std::memcmp(cameraTable->Batches.data(), pass.m_Batches.data(), batches * sizeof(GpuMeshCullPass::Batch)) ==
                0)
            parameters = cameraTable->Buffer;
        if (!parameters)
        {
            const size_t bytes =
                sizeof(batches) + batches * sizeof(GpuMeshCullPass::Batch) + pass.m_Slots.size() * sizeof(uint32_t);
            const BufferDesc desc {bytes, BufferUsage::Storage, MemoryUsage::Upload, "GPU mesh culling batches"};
            parameters = storage ? storage->AcquireBuffer(device, desc) : device.CreateBuffer(desc);
            std::vector<uint32_t> packed(1 + batches * batchWords + pass.m_Slots.size());
            packed[0] = batches;
            std::memcpy(packed.data() + 1, pass.m_Batches.data(), batches * sizeof(GpuMeshCullPass::Batch));
            std::copy(pass.m_Slots.begin(), pass.m_Slots.end(), packed.begin() + 1 + batches * batchWords);
            parameters->Write(0, packed.data(), bytes);
            if (sharedBatches)
                *sharedBatches = parameters;
            if (cameraTable && !cameraTable->Buffer)
            {
                cameraTable->Batches = std::move(pass.m_Batches);
                cameraTable->Slots   = std::move(pass.m_Slots);
                cameraTable->Buffer  = parameters;
            }
        }

        const auto            batchData = graph.ImportBuffer("GPU mesh culling batches", parameters);
        const auto            vertices  = graph.ImportBuffer("GPU mesh culling compacted matrices", pass.m_Compacted);
        const auto            args      = graph.ImportBuffer("GPU mesh culling arguments", pass.m_Arguments);
        std::vector<GraphUse> uses {{source, GraphAccess::StorageRead},
                                    {batchData, GraphAccess::StorageRead},
                                    {vertices, GraphAccess::StorageWrite},
                                    {args, GraphAccess::StorageWrite}};
        if (occlusion)
            uses.push_back({depthPyramid, GraphAccess::SampledRead});
        const auto                     limit = device.GetComputeLimits().MaxGroupCount[0];
        const auto                     width = (std::min)(limit, batches);
        const std::array<glm::mat4, 2> matrices {frustum, projection};
        const size_t                   resultBytes = batches * sizeof(CullCommand);
        auto                           readback    = device.CreateBuffer(
            {resultBytes, BufferUsage::CopyDestination, MemoryUsage::Readback, "GPU mesh culling counters"});
        uses.push_back({graph.ImportBuffer("GPU mesh culling counters", readback), GraphAccess::TransferWrite});
        graph.AddPass(
            name + " cull",
            GraphPassKind::Compute,
            std::move(uses),
            [=, point = m_Point](auto& c) {
                if (storage)
                    c.Commands.Retain(storage);
                BindGroupDesc                    group {pipeline->GetDesc().GroupLayouts.front()};
                const std::array<GraphBuffer, 4> buffers {source, batchData, vertices, args};
                for (uint32_t i = 0; i < buffers.size(); ++i)
                {
                    auto buffer = c.Buffer(buffers[i]);
                    group.Entries.push_back({i, buffer, 0, buffer->GetDesc().Bytes});
                }
                if (occlusion)
                    group.Entries.push_back({4, {}, 0, 0, c.Texture(depthPyramid), point});
                c.Commands.BindComputePipeline(pipeline);
                c.Commands.BindGroup(c.Device.CreateBindGroup(group));
                c.Commands.PushConstants(0, matrices.data(), sizeof(matrices));
                c.Commands.Dispatch(width, 1 + (batches - 1) / width);
                c.Commands.CopyBuffer(c.Buffer(args), 0, readback, 0, resultBytes);
            },
            true);
        drawUses.push_back({vertices, GraphAccess::VertexRead});
        drawUses.push_back({args, GraphAccess::IndirectRead});

        uint32_t recordedDraws = batches;
        for (const auto& draw : pass.m_MultiDraws)
            recordedDraws -= draw.second - 1;
        m_Current.Samples.push_back({{std::move(name), 0, 0, 0, 0, 0, 0, 0, 0, recordedDraws, category},
                                     readback,
                                     batches,
                                     std::move(pass.m_MultiDraws),
                                     0,
                                     std::move(pass.m_CommandLods), std::move(pass.m_CommandMeshlets)});
    }

    void GpuMeshCulling::Begin(uint64_t frame)
    {
        m_Current       = {};
        m_Current.Frame = frame;
        Camera.Begin();
        Shadows.Begin();
        for (auto it = m_Pending.begin(); it != m_Pending.end();)
        {
            if (!std::all_of(it->Samples.begin(), it->Samples.end(), [](const auto& sample) {
                    return sample.Readback->IsReadbackReady();
                }))
            {
                ++it;
                continue;
            }
            if (!m_Latest || it->Frame > m_Latest->Frame)
            {
                auto result            = std::make_shared<GpuMeshCullFrameStats>();
                result->Frame          = it->Frame;
                result->Detailed       = it->Detailed;
                result->Camera         = it->Camera;
                result->Draws          = it->Draws;
                result->DrawCategories = it->DrawCategories;
                result->Shadows        = std::move(it->Shadows);
                for (const auto& sample : it->Samples)
                {
                    auto       stats = sample.Stats;
                    const auto bytes =
                        sample.Readback->Read(sample.ReadbackOffset, sample.Commands * sizeof(CullCommand));
                    auto       multiDraw   = sample.MultiDraws.begin();
                    bool       visibleDraw = false;
                    for (size_t offset = 0; offset < bytes.size(); offset += sizeof(CullCommand))
                    {
                        CullCommand command;
                        std::memcpy(&command, bytes.data() + offset, sizeof(command));
                        stats.Tested += command.TestedInstances;
                        stats.InFrustum += command.FrustumInstances;
                        stats.Visible += command.InstanceCount;
                        stats.TestedSections += command.TestedSections;
                        stats.InFrustumSections += command.FrustumSections;
                        stats.VisibleSections += command.VisibleSections;
                        const size_t index = offset / sizeof(CullCommand);
                        if (multiDraw != sample.MultiDraws.end() && index >= multiDraw->first)
                        {
                            visibleDraw |= command.DrawCount != 0;
                            if (index + 1 == multiDraw->first + multiDraw->second)
                            {
                                stats.Draws += visibleDraw;
                                visibleDraw = false;
                                ++multiDraw;
                            }
                        }
                        else
                            stats.Draws += command.DrawCount;
                        const auto triangles = uint64_t(command.IndexCount / 3) * command.InstanceCount;
                        stats.Triangles += triangles;
                        if (!sample.CommandMeshlets.empty())
                            stats.VisibleMeshlets += uint64_t(sample.CommandMeshlets[index]) * command.InstanceCount;
                        stats.TrianglesByLod[sample.CommandLods.empty() ? 0 : sample.CommandLods[index]] += triangles;
                    }
                    if (stats.Category == DrawCategory::Opaque)
                    {
                        result->Camera.InFrustum += stats.InFrustumSections;
                        result->Camera.Drawn += stats.VisibleSections;
                        KANS_FRAME_STAT(result->Camera.BoundsTested += stats.Tested;
                                        result->Camera.BoundsVisible += stats.InFrustum;)
                    }
                    if (stats.Category == DrawCategory::Shadow)
                        for (auto& shadow : result->Shadows)
                        {
                            const bool staticPass = stats.Name == shadow.Name + " static cache";
                            if (staticPass || stats.Name == shadow.Name)
                            {
                                shadow.CastersDrawn += stats.VisibleSections;
                                shadow.CastersCulled += stats.TestedSections - stats.VisibleSections;
                                (staticPass ? shadow.StaticCastersRendered : shadow.MovableCastersRendered) +=
                                    stats.VisibleSections;
                                if (!staticPass)
                                    shadow.MovableTriangles += stats.Triangles;
                                break;
                            }
                        }
                    if (result->Draws)
                    {
                        result->Draws->DrawCalls = result->Draws->DrawCalls - stats.RecordedDraws + stats.Draws;
                        result->Draws->Triangles += stats.Triangles;
                        result->Draws->IndirectDraws = result->Draws->IndirectDraws - stats.RecordedDraws + stats.Draws;
                    }
                    KANS_FRAME_STAT(if (it->Detailed) {
                        auto& category         = result->DrawCategories[size_t(stats.Category)];
                        category.DrawCalls     = category.DrawCalls - stats.RecordedDraws + stats.Draws;
                        category.IndirectDraws = category.IndirectDraws - stats.RecordedDraws + stats.Draws;
                        category.Triangles += stats.Triangles;
                        category.Instances += stats.Visible;
                    })
                    result->Passes.push_back(std::move(stats));
                }
                m_Latest = std::move(result);
            }
            it = m_Pending.erase(it);
        }
    }

    void GpuMeshCulling::Finish(FrameStatistics& statistics, bool detailed)
    {
        if (m_Current.Samples.empty())
            return;
        m_Current.Detailed = detailed;
        m_Current.Camera   = statistics.Culling;
        m_Current.Draws    = statistics.Draws;
        m_Current.Shadows  = statistics.Shadows;
        KANS_FRAME_STAT(m_Current.DrawCategories = statistics.DrawCategories;)
        m_Pending.push_back(std::move(m_Current));

        if (!m_Latest)
            return;
        statistics.GpuCulling = m_Latest;
        statistics.Culling    = m_Latest->Camera;
        statistics.Draws      = m_Latest->Draws;
        statistics.Shadows    = m_Latest->Shadows;
        KANS_FRAME_STAT(if (detailed && m_Latest->Detailed) statistics.DrawCategories = m_Latest->DrawCategories;)
    }

    void GpuMeshCulling::Invalidate()
    {
        Camera.Invalidate();
        Shadows.Invalidate();
        m_Current = {};
    }

#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::MeshCull {3, [](unsigned i) -> Shaders::Source {
                                                 return {"Mesh culling",
                                                         {},
                                                         {},
                                                         std::string(i == 2 ? "#version 450\n#define SHADOW_VIEWS\n" :
                                                                     i == 1 ? "#version 450\n#define OCCLUSION\n" :
                                                                              "#version 450\n") +
                                                             CullShader};
                                             }};
#endif

} // namespace Kans

#include "ClusterCulling.inl"
