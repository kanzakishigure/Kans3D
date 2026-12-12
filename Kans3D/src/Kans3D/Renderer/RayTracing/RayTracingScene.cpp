#include "kspch.h"
#include "RayTracingScene.h"
#include "Kans3D/Renderer/RenderWorld.h"
#include "Kans3D/Renderer/Resource/RenderAssetCache.h"
#include "Kans3D/Renderer/Shading/InternalShader.h"
#include "Kans3D/Renderer/ViewTarget.h"

namespace Kans
{
    namespace RH = RenderHardware;
    namespace
    {
        template<class T>
        RH::Handle<RH::Buffer> Table(RH::Device& device, const std::vector<T>& rows)
        {
            auto result = device.CreateBuffer(
                {sizeof(T) * std::max<size_t>(rows.size(), 1), RH::BufferUsage::Storage, RH::MemoryUsage::Upload});
            if (!rows.empty())
                result->Write(0, rows.data(), rows.size() * sizeof(T));
            return result;
        }
        struct Section
        {
            uint64_t Vertices, Indices;
        };

        RH::BottomLevelDesc Describe(const GpuMesh& mesh, const std::shared_ptr<StaticGeometry>& pool)
        {
            RH::BottomLevelDesc desc;
            desc.AllowCompaction  = true;
            desc.DebugName        = "Rigid mesh BLAS";
            const uint32_t stride = mesh.VertexBindings.front().Stride;
            for (uint32_t i = 0; i < mesh.Sections.size(); ++i)
            {
                auto range = mesh.IndexRange(i, 0);
                desc.Geometries.push_back({pool ? pool->Vertices : mesh.Vertices,
                                           size_t(pool ? pool->VertexOffset : 0) * stride,
                                           stride,
                                           mesh.VertexCount,
                                           pool ? pool->Indices : mesh.Indices,
                                           (size_t(pool ? pool->FirstIndex : 0) + range.FirstIndex) * sizeof(uint32_t),
                                           RH::IndexType::Uint32,
                                           range.IndexCount});
            }
            return desc;
        }
    } // namespace

    bool RayTracingScene::Available(const RH::Device& device, const RenderWorld& world)
    {
        return world.Settings.RayTracing.Enabled && device.GetRayTracingCapabilities().RayQuery;
    }

    bool RayTracingScene::Declare(RenderGraph&                       graph,
                                  RenderWorld&                       world,
                                  const RenderView&                  view,
                                  ViewTarget&                        target,
                                  const std::shared_ptr<RH::Device>& device,
                                  RayTracingStatistics&              stats)
    {
        auto& scene = world.RayTracing;
        if (scene && scene->m_Device != device)
            scene.reset();
        if (view.DebugMode != SceneViewMode::RayTracedInstances || !Available(*device, world))
            return false;
        if (!scene)
        {
            scene           = std::make_shared<RayTracingScene>();
            scene->m_Device = device;
            // Only the device knows when the last view has rendered. The world may already be gone.
            device->ObserveFrameEnd([weak = std::weak_ptr<RayTracingScene>(scene)] {
                auto current = weak.lock();
                if (!current)
                    return false;
                if (std::exchange(current->m_Consumed, false))
                    return true;
                *current = RayTracingScene {};
                return false;
            });
        }
        scene->m_Consumed = true;
        auto serial = device->GetFrameSerials().first;
        if (!scene->m_Top || scene->m_Serial != serial)
            scene->Prepare(graph, world, view, serial);
        // The instance table represents the TLAS and its matching custom indices as one graph resource.
        auto table = graph.ImportBuffer("Ray tracing TLAS", scene->m_Table);
        scene->Debug(graph, view, target, table);
        stats = scene->m_Stats;
        return true;
    }

    void RayTracingScene::Prepare(RenderGraph& graph, RenderWorld& world, const RenderView& view, uint64_t serial)
    {
        const auto start = RenderClockMilliseconds();
        // Section indices refer to this preparation, even if a graph is retried in one device frame.
        const auto generation = ++m_Preparation;
        m_Stats               = {};
        m_Instances.clear();
        m_Records.clear();
        std::vector<Section>   sections;
        std::vector<glm::mat4> normals;
        std::vector<Bottom*>   builds, compactions;
        uint64_t               remaining = world.Settings.RayTracing.TriangleBudget;
        for (const auto& proxy : world.CollectDraws(0, view.HiddenHierarchy))
        {
            // Draw proxies expand sections. Each BLAS already contains all sections.
            if (proxy.Section != 0)
                continue;
            if (proxy.SkinPose || proxy.Mesh.Stream)
            {
                ++m_Stats.ExcludedDeformable;
                continue;
            }
            auto  resource = view.MeshResources.find(proxy.Mesh);
            auto* mesh     = resource != view.MeshResources.end() ? resource->second.get() :
                             view.Assets                          ? view.Assets->GetMesh(proxy.Mesh, false) :
                                                                    nullptr;
            if (!mesh)
                continue;
            if (mesh->HasSkeletonSkin || mesh->Skin || !mesh->MorphTargets.empty())
            {
                ++m_Stats.ExcludedDeformable;
                continue;
            }
            if (!mesh->GeometryIdentity())
                mesh->EnsureBuffers();
            auto& bottom = m_Bottoms[mesh->GeometryIdentity()];
            if (bottom.LastUse != generation)
            {
                bottom.LastUse = generation;
                if (!bottom.Structure)
                {
                    uint64_t triangles = 0;
                    for (auto& section : mesh->Sections)
                        triangles += section.IndexCount / 3;
                    // Only oversized meshes may carry credit. Normal builds must fit this frame.
                    if (triangles > remaining)
                    {
                        ++m_Stats.Pending;
                        if (triangles <= world.Settings.RayTracing.TriangleBudget)
                            continue;
                        bottom.Credit += remaining;
                        remaining = 0;
                        if (bottom.Credit < triangles)
                            continue;
                        --m_Stats.Pending;
                    }
                    else
                        remaining -= triangles;
                    auto pool = view.Assets ? view.Assets->GetStaticGeometry(proxy.Mesh, *mesh) : mesh->Geometry;
                    if (!pool)
                        mesh->EnsureBuffers();
                    bottom.PoolLease = pool;
                    bottom.Structure = m_Device->CreateBottomLevel(Describe(*mesh, pool));
                    builds.push_back(&bottom);
                    ++m_Stats.BlasBuilt;
                    m_Stats.TrianglesBuilt += triangles;
                }
                else if (auto size = bottom.Structure->GetCompactedBytes();
                         size && *size < bottom.Structure->GetAllocationBytes())
                    compactions.push_back(&bottom);
                bottom.Geometry = uint32_t(sections.size());
                for (auto& geometry : std::get<RH::BottomLevelDesc>(bottom.Structure->GetDesc()).Geometries)
                    sections.push_back({geometry.Vertices->GetDeviceAddress() + geometry.VertexOffset,
                                        geometry.Indices->GetDeviceAddress() + geometry.IndexOffset});
                ++m_Stats.BlasCount;
                m_Stats.BlasBytes += bottom.Structure->GetAllocationBytes();
                if (bottom.Compacted)
                    m_Stats.CompactedBytes += bottom.Structure->GetAllocationBytes();
            }
            if (!bottom.Structure)
                continue;
            RH::RayTracingInstance instance;
            instance.BottomLevel = bottom.Structure;
            instance.CustomIndex = uint32_t(m_Records.size());
            instance.Mask        = proxy.CastShadows ? 1 : 4;
            for (int row = 0; row < 3; ++row)
                for (int column = 0; column < 4; ++column)
                    instance.Transform[row][column] = proxy.Transform[column][row];
            const uint64_t entity = proxy.EntityID;
            m_Records.push_back(
                {uint32_t(entity), uint32_t(entity >> 32), bottom.Geometry, mesh->Sections.front().MaterialSlot});
            normals.push_back(glm::transpose(glm::inverse(proxy.Transform)));
            m_Instances.push_back(instance);
        }
        for (auto it = m_Bottoms.begin(); it != m_Bottoms.end();)
            if (it->second.LastUse != generation)
                it = m_Bottoms.erase(it);
            else
                ++it;
        m_Stats.Instances = m_Instances.size();
        if (!m_Top || std::get<RH::TopLevelDesc>(m_Top->GetDesc()).MaxInstances < m_Instances.size())
            m_Top = m_Device->CreateTopLevel({std::max(1u, uint32_t(m_Instances.size())), false, "World TLAS"});
        m_Stats.TlasBytes = m_Top->GetAllocationBytes();
        m_Table           = Table(*m_Device, m_Records);
        m_Sections        = Table(*m_Device, sections);
        m_Normals         = Table(*m_Device, normals);
        auto geometry     = graph.ImportBuffer("Ray tracing geometry", m_Sections);
        auto table        = graph.ImportBuffer("Ray tracing TLAS", m_Table);
        graph.AddPass(
            "Ray tracing BLAS builds",
            GraphPassKind::Compute,
            {{geometry, GraphAccess::StorageWrite}},
            [this, builds, compactions](RenderGraphContext& context) {
                for (auto* bottom : builds)
                    context.Commands.BuildBottomLevel(bottom->Structure);
                std::unordered_map<const RH::AccelerationStructure*, RH::Handle<RH::AccelerationStructure>> swaps;
                for (auto* bottom : compactions)
                {
                    auto old          = bottom->Structure;
                    bottom->Structure = context.Commands.Compact(old);
                    bottom->Compacted = true;
                    m_Stats.BlasBytes -= old->GetAllocationBytes() - bottom->Structure->GetAllocationBytes();
                    m_Stats.CompactedBytes += bottom->Structure->GetAllocationBytes();
                    swaps.emplace(old.get(), bottom->Structure);
                }
                if (!swaps.empty())
                    for (auto& instance : m_Instances)
                        if (auto found = swaps.find(instance.BottomLevel.get()); found != swaps.end())
                            instance.BottomLevel = found->second;
            });
        graph.AddPass("Ray tracing TLAS build",
                      GraphPassKind::Compute,
                      {{geometry, GraphAccess::StorageRead}, {table, GraphAccess::StorageWrite}},
                      [this, serial](RenderGraphContext& context) {
                          // Keep suballocations live while the debug shader follows their buffer references.
                          for (const auto& entry : m_Bottoms)
                              if (entry.second.PoolLease)
                                  context.Commands.Retain(entry.second.PoolLease);
                          context.Commands.BuildTopLevel(m_Top, m_Instances);
                          m_Serial = serial;
                      });
        m_Stats.PreparationMilliseconds = RenderClockMilliseconds() - start;
    }

    namespace
    {
        constexpr char DebugShader[] = R"(#version 460
#extension GL_EXT_buffer_reference2 : require
#include <Kans3D/RayQuery.glsl>
layout(local_size_x=8,local_size_y=8) in;
layout(set=0,binding=0) uniform accelerationStructureEXT scene;
layout(set=0,binding=1,rgba8) uniform writeonly image2D outputImage;
layout(set=0,binding=2,std430) readonly buffer Records { uvec4 records[]; };
layout(buffer_reference,std430,buffer_reference_align=4) readonly buffer Vertices { float values[]; };
layout(buffer_reference,std430,buffer_reference_align=4) readonly buffer Indices { uint ids[]; };
struct Section { Vertices vertices; Indices indices; };
layout(set=0,binding=3,std430) readonly buffer Sections { Section sections[]; };
layout(set=0,binding=4,std430) readonly buffer Normals { mat4 normalMatrices[]; };
layout(push_constant) uniform Camera { mat4 inverseVP; vec4 background; };
vec3 normalAt(Section section, uint index) {
    uint base = 16u * section.indices.ids[index] + 3u;
    return vec3(section.vertices.values[base], section.vertices.values[base+1], section.vertices.values[base+2]);
}
void main() {
    ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
    ivec2 extent = imageSize(outputImage);
    if (any(greaterThanEqual(pixel, extent))) return;
    vec2 ndc = (vec2(pixel) + 0.5) * 2.0 / vec2(extent) - 1.0;
    vec4 a = inverseVP * vec4(ndc,0,1);
    vec4 b = inverseVP * vec4(ndc,1,1);
    vec3 start = a.xyz/a.w;
    vec3 delta = b.xyz/b.w - start;
    vec3 direction = normalize(delta);
    KansRayHit hit;
    vec4 color = background;
    if (KansClosestHit(scene, 255u, start, 0.0, direction, length(delta), 0u, hit)) {
        Section section = sections[records[hit.customIndex].z + hit.geometry];
        uint first = hit.primitive * 3u;
        vec2 uv = hit.barycentrics;
        vec3 n = normalAt(section, first) * (1.0-uv.x-uv.y)
               + normalAt(section, first+1) * uv.x + normalAt(section, first+2) * uv.y;
        n = normalize(mat3(normalMatrices[hit.customIndex]) * n);
        uint hash = (hit.customIndex + 1u) * 0x9e3779b9u;
        vec3 rgb = vec3(uvec3(hash, hash >> 8, hash >> 16) & 255u) / 255.0;
        color = vec4(rgb * abs(dot(n, direction)), 1);
    }
    imageStore(outputImage, pixel, color);
}
)";
    }

    void RayTracingScene::Debug(RenderGraph& graph, const RenderView& view, ViewTarget& target, GraphBuffer table)
    {
        using RH::BindingType;
        struct CameraData
        {
            glm::mat4 Inverse;
            glm::vec4 Background;
        };
        if (!m_Pipeline)
        {
            const auto& data = GetInternalComputeShaderData("Ray traced instances", DebugShader);
            if (auto error = std::get_if<AssetError>(&data))
                throw std::runtime_error(error->Message);
            auto layout = m_Device->CreateBindGroupLayout({0,
                                                           {{0, BindingType::AccelerationStructure},
                                                            {1, BindingType::StorageTexture},
                                                            {2, BindingType::ReadOnlyStorageBuffer},
                                                            {3, BindingType::ReadOnlyStorageBuffer},
                                                            {4, BindingType::ReadOnlyStorageBuffer}}});
            m_Pipeline  = m_Device->CreateComputePipeline({m_Device->CreateShader(std::get<ShaderData>(data)),
                                                           {layout},
                                                           sizeof(CameraData),
                                                           "Ray traced instances"});
        }
        const auto& camera = view.Scene.sceneCamera;
        auto projection = DeviceProjection(camera.camera.GetProjectionMatrix(), m_Device->GetCoordinateConventions());
        CameraData constants {glm::inverse(projection * camera.viewMatrix),
                              glm::vec4(view.Environment.BackgroundColor, 1)};
        auto       color = target.GetColors().front();
        auto       desc  = color->GetDesc();
        desc.Usage       = RH::TextureUsage::Storage | RH::TextureUsage::CopySource;
        auto output      = graph.CreateTexture("Ray tracing debug", desc);
        auto destination = graph.ImportTexture("View color", color);
        auto sections    = graph.ImportBuffer("Ray tracing geometry", m_Sections);
        auto normals     = graph.ImportBuffer("Ray tracing normals", m_Normals);
        graph.AddPass("Ray traced instances",
                      GraphPassKind::Compute,
                      {{table, GraphAccess::StorageRead},
                       {sections, GraphAccess::StorageRead},
                       {normals, GraphAccess::StorageRead},
                       {output, GraphAccess::StorageWrite}},
                      [=](RenderGraphContext& context) {
                          RH::BindGroupDesc group {m_Pipeline->GetDesc().GroupLayouts.front()};
                          group.Entries                    = {{0}, {1}, {2, m_Table}, {3, m_Sections}, {4, m_Normals}};
                          group.Entries[0].Structure       = m_Top;
                          group.Entries[1].TextureResource = context.Texture(output);
                          group.Entries[1].Subresource     = RH::TextureSubresource {};
                          context.Commands.BindComputePipeline(m_Pipeline);
                          context.Commands.BindGroup(context.Device.CreateBindGroup(group));
                          context.Commands.PushConstants(0, &constants, sizeof(constants));
                          context.Commands.Dispatch((desc.Width + 7) / 8, (desc.Height + 7) / 8);
                      });
        graph.AddPass(
            "Display ray traced instances",
            GraphPassKind::Transfer,
            {{output, GraphAccess::TransferRead}, {destination, GraphAccess::TransferWrite}},
            [=](RenderGraphContext& context) {
                context.Commands.CopyTexture(context.Texture(output), {}, context.Texture(destination));
            },
            true);
    }
} // namespace Kans
