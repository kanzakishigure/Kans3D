#include "kspch.h"
#include "RayTracingScene.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFamily.h"
#include "RayVariants.h"

#include <regex>
#include "Kans3D/Asset/Runtime/MaterialShaderInterface.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/RHI/RayTracing.h"
#include "Kans3D/RHI/Vulkan/VulkanDevice.h"
#include "Kans3D/Renderer/Lighting/DynamicGI.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Renderer/Resource/RenderAssetCache.h"
#include "Kans3D/Renderer/Shading/Deformation/FrameDeformation.h"
#include "Kans3D/Renderer/Shading/Library/InternalShader.h"
#include "Kans3D/Renderer/View/ViewTarget.h"
#include "../Shading/Pipeline/PipelineLibrary.h"
#include "../Shading/Library/ShaderLibrary.h"
#include "RayAO.h"
#include "RayShadowShaders.h"

namespace Kans
{
    namespace RH = RenderHardware;
#include "MaterialTrace.inl"

    // Classic material samplers use the existing bindless texture pool. Only the
    // texture IDs are copied into this adapter. Uniform bytes stay in the SBT.
    struct RayTracingScene::TextureRows
    {
        struct Entry
        {
            GpuMaterialBindings Proxy;
            uint64_t            LastUse = 0;
        };
        std::map<std::vector<std::pair<uint32_t, AssetID>>, Entry> Rows;
        // A sprite page gets a fresh view-local binding every frame. Keep its Standard
        // row alive so the SBT still references the same index on the next frame.
        using PageKey = std::pair<const RH::Buffer*, std::vector<std::pair<uint32_t, AssetID>>>;
        std::map<PageKey, Entry>                                   Pages;
        uint64_t                                                   Generation = 0;
        bool                                                       Incomplete = false;
        std::shared_ptr<BindlessMaterial> Resolve(RenderAssetCache& assets, const GpuMaterialBindings& binding)
        {
            if (binding.Textures.empty())
                return {};
            const auto* shader = assets.GetShader(StandardShaderID());
            if (!shader)
                return {};
            auto [it, inserted] = Rows.try_emplace(binding.Textures);
            auto& row           = it->second;
            row.LastUse         = Generation;
            if (inserted)
            {
                auto material = ResolveStandardMaterial({});
                row.Proxy     = std::get<GpuMaterialBindings>(
                    MakeGpuMaterialBindings(std::get<MaterialData>(material), GetStandardShader(), assets.GetDevice()));
                row.Proxy.Textures.clear();
                uint32_t slot = 1;
                for (auto& texture : binding.Textures)
                    row.Proxy.Textures.emplace_back(slot++, texture.second);
            }
            return assets.GetBindlessMaterial(*shader, row.Proxy, 0);
        }
    };
    namespace
    {
        template<class T>
        void UploadTable(const RH::Handle<RH::Buffer>& buffer, const std::vector<T>& rows)
        {
            if (!rows.empty())
                buffer->Write(0, rows.data(), rows.size() * sizeof(T));
        }

        struct MeshBuild
        {
            std::vector<glm::uvec4> Surfaces;
            RH::BottomLevelDesc                            Desc;
            std::vector<uint32_t>                          Layout;
            std::vector<RayTracingScene::GeometryRecord>   Records;
            std::vector<std::shared_ptr<BindlessMaterial>> Materials;
            uint64_t                                       MaterialHash = 14695981039346656037ull;
            uint64_t                                       Triangles  = 0;
            uint8_t                                        Mask       = 0;
            bool                                           Attributes = false, CustomHit = false;
            Bounds                                         LocalBounds;
        };

        // Raster has already resolved screen size and hysteresis. Static batching
        // replaces the mesh and transform but preserves the source entity/root.
        using DrawLevels = std::unordered_multimap<uint64_t, const ViewShaderDraw*>;

        uint8_t DrawLevel(const RenderView& view, const DrawLevels& levels, const RenderWorld::DrawProxy& proxy)
        {
            auto [it, end] = levels.equal_range(proxy.EntityID);
            for (; it != end; ++it)
            {
                const auto& draw = *it->second;
                if (draw.InstanceRoot != proxy.InstanceRoot)
                    continue;
                if (draw.Mesh == proxy.Mesh && draw.Transform == proxy.Transform)
                    return draw.Lod;
                auto batch = view.MeshResources.find(draw.Mesh);
                if (batch != view.MeshResources.end() && batch->second && !batch->second->BakedLodBounds.empty() &&
                    draw.WorldBounds.Min == proxy.WorldBounds.Min && draw.WorldBounds.Max == proxy.WorldBounds.Max)
                    return draw.Lod;
            }
            return 0;
        }

        using FrameMaterials = std::unordered_map<const GpuMaterialBindings*, std::shared_ptr<BindlessMaterial>>;
        MeshBuild Describe(FrameMaterials&                            materials,
                           const RenderView&                          view,
                           uint8_t                                    level,
                           const GpuMesh&                             mesh,
                           const std::shared_ptr<StaticGeometry>&     pool,
                           const RenderWorld::DrawProxy*              draws,
                           size_t                                     count,
                           bool                                       dynamic,
                           bool                                       whole,
                           bool                                       indirect,
                           std::vector<RayTracingScene::MaterialHit>& hits,
                           size_t&                                    hitCount,
                           RayTracingScene::TextureRows&              textures,
                           RayTracingStatistics&                      stats)
        {
            MeshBuild      build;
            auto*          assets      = view.Assets.get();
            const auto&    original    = pool ? pool->Vertices : mesh.Vertices;
            const auto&    indices     = pool ? pool->Indices : mesh.Indices;
            const uint32_t stride      = mesh.VertexBindings.front().Stride;
            const size_t   offset      = size_t(pool ? pool->VertexOffset : 0) * stride;
            build.Desc.AllowCompaction = !dynamic;
            build.Desc.AllowUpdate     = dynamic;
            build.Desc.PreferFastTrace = !dynamic;
            build.Desc.DebugName       = dynamic ? "Deformable mesh BLAS" : "Rigid mesh BLAS";
            for (size_t j = 0; j < (whole ? mesh.Sections.size() : count); ++j)
            {
                const auto&    draw    = draws[whole ? 0 : j];
                const uint32_t section = whole ? uint32_t(j) : draw.Section;
                if (section >= mesh.Sections.size())
                    continue;
                auto range = mesh.IndexRange(section, level);
                if (!range.IndexCount)
                    continue;
                auto        it      = view.MaterialResources.find(draw.Material);
                const auto* binding = it != view.MaterialResources.end() ? it->second.Bindings.get() :
                                      assets ? assets->GetMaterialBindings(draw.Material, false) :
                                               nullptr;
                const auto* layout = binding;
                if (binding && assets && draw.Parameters)
                    binding = assets->GetInstanceMaterialBindings(*binding, draw.Parameters);
                auto mode = binding ? binding->Render.AlphaMode : MaterialAlphaMode::Opaque;
                const bool reference = view.DebugMode == SceneViewMode::PathTraced;
                if (!reference && IsTransparentMaterial(mode))
                {
                    ++stats.ExcludedTransparentSections;
                    continue;
                }
                const auto* shader = it != view.MaterialResources.end() && it->second.Shader ? it->second.Shader.get() :
                                     assets && binding ? assets->GetShader(binding->Shader) :
                                                         nullptr;
                if (mesh.Skin && shader && binding)
                    for (auto& pass : shader->Passes)
                        build.Attributes |= pass.Tag == "ShadowCaster" && binding->PassEnabled(pass.Name);
                const uint32_t                  first = (pool ? pool->FirstIndex : 0) + range.FirstIndex;
                RayTracingScene::GeometryRecord row {indices->GetDeviceAddress(),
                                                     original->GetDeviceAddress() + offset,
                                                     4,
                                                     first,
                                                     offsetof(MeshVertexData, UV),
                                                     stride,
                                                     UINT32_MAX,
                                                     1,
                                                     0};
                row.Normals = row.Vertices + offsetof(MeshVertexData, Normal);
                row.NormalStride = stride;
                row.Positions    = row.Vertices;
                row.Time         = view.Time;
                row.Wetness      = view.Environment.SurfaceWetness;
                uint32_t index = UINT32_MAX;
                bool walk = false;
                const auto resolveMaterial = [&]() -> std::shared_ptr<BindlessMaterial> {
                    if (!assets || !shader || !binding)
                        return {};
                    if (draw.Sprite && IsStandardShader(binding->Shader) && !binding->Blocks.empty() &&
                        binding->Defaults.size() == 1)
                    {
                        auto& cached = materials[binding];
                        if (!cached)
                        {
                            auto& page =
                                textures.Pages[{binding->Blocks.front().second.Resource().get(), binding->Textures}];
                            page.LastUse = textures.Generation;
                            if (page.Proxy.Defaults.empty() ||
                                page.Proxy.Defaults.front().Bytes != binding->Defaults.front().Bytes ||
                                page.Proxy.Render.AlphaCutoff != binding->Render.AlphaCutoff)
                                page.Proxy = binding->Snapshot();
                            cached = assets->GetBindlessMaterial(*shader, page.Proxy, 0);
                        }
                        return cached;
                    }
                    if (draw.Parameters || it != view.MaterialResources.end())
                        return assets->GetBindlessMaterial(*shader, *binding, 0);
                    auto& cached = materials[binding];
                    if (!cached)
                        cached = assets->GetBindlessMaterial(*shader, *binding, 0);
                    return cached;
                };
                if (indirect && binding && !binding->Defaults.empty())
                {
                    // Instance snapshots contain the resolved bytes. Reflection belongs to the base binding.
                    for (const auto& slot : layout->ParameterSlots)
                    {
                        auto* value = slot.Name == "BaseColor" ? &row.Base.x :
                                      slot.Name == "EmissiveColor" ? &row.Emission.x :
                                      slot.Name == "EmissiveIntensity" ? &row.Emission.w : nullptr;
                        if (!value)
                            continue;
                        const auto& bytes = binding->Defaults.at(slot.Block).Bytes;
                        std::memcpy(value, bytes.data() + slot.Offset, slot.Components * sizeof(float));
                    }
                    if (auto surface = IsStandardShader(binding->Shader) ? resolveMaterial() : nullptr)
                    {
                        index = surface->Index;
                        walk = mode == MaterialAlphaMode::Opaque && (surface->Features & StandardSubsurface) != 0;
                        if (reference && IsTransparentMaterial(mode))
                        {
                            row.AlphaMaterial = surface->Index;
                            row.AlphaFactor = surface->AlphaFactor;
                            row.Cutoff = -1;
                        }
                        row.SurfaceIndex = surface->Index;
                        row.EmissionTexture = surface->EmissionTexture;
                        build.Materials.push_back(surface);
                    }
                }
                auto       program  = shader ? shader->Source() : nullptr;
                const bool standard = binding && IsStandardShader(binding->Shader) && program && program->HasSurface &&
                                      program->RaySurfaceSource.empty();
                const bool custom   = program && !program->RaySurfaceSource.empty();
                // Only the preprocessed ray program can read KansSurfaceInput.Time.
                // Path dithering draws from the per-sample RNG, even with a paused clock.
                if (reference)
                {
                    static const std::regex timeRead(R"(\.\s*Time\b)");
                    if (!custom || program->RaySurfaceSource.find("Time") == std::string::npos ||
                        !std::regex_search(program->RaySurfaceSource, timeRead))
                        row.Time = 0;
                }
                build.CustomHit |= custom;
                auto mapped = assets && binding && !IsStandardShader(binding->Shader) ?
                                  textures.Resolve(*assets, *binding) :
                                  nullptr;
                if (mapped)
                {
                    index = mapped->Index;
                    build.Materials.push_back(mapped);
                }
                if (!custom && (mode == MaterialAlphaMode::Mask || mode == MaterialAlphaMode::Dithered))
                {
                    if (!mapped && assets && it == view.MaterialResources.end() && !IsStandardShader(binding->Shader))
                    {
                        binding = assets->GetMaterialBindings(draw.Material, true);
                        if (binding && draw.Parameters)
                            binding = assets->GetInstanceMaterialBindings(*binding, draw.Parameters);
                        shader = binding ? assets->GetShader(binding->Shader) : nullptr;
                    }
                    auto material = mapped ? mapped : resolveMaterial();
                    if (material)
                    {
                        row.AlphaMaterial = material->Index;
                        row.AlphaFactor  = material->AlphaFactor;
                        row.Cutoff        = mode == MaterialAlphaMode::Dithered ? (reference ? -1.f : .5f) :
                                                                                  binding->Render.AlphaCutoff;
                        if (!mapped)
                            build.Materials.push_back(material);
                    }
                    else
                        ++stats.AlphaTestFallbacks;
                }
                if (draw.Sprite)
                {
                    const auto& sprite = *draw.Sprite;
                    // Procedural Surfaces have a generated sprite sampler outside the authored ray source.
                    // Give it a Standard texture row shared by ray queries and hit programs.
                    if (custom && binding)
                    {
                        row.Cutoff = mode == MaterialAlphaMode::Mask ? binding->Render.AlphaCutoff : 0.f;
                        for (const auto& stage : program->Reflection)
                            for (const auto& sampler : stage.Bindings)
                                if (sampler.Set == 1 && sampler.Name == "kans_SpriteImage")
                                    for (const auto& entry : binding->Textures)
                                        if (entry.first == sampler.Binding)
                                        {
                                            GpuMaterialBindings image;
                                            image.Textures.push_back(entry);
                                            if (auto atlas = textures.Resolve(*assets, image))
                                            {
                                                row.AlphaMaterial = atlas->Index;
                                                build.Materials.push_back(atlas);
                                            }
                                            else
                                                textures.Incomplete = true;
                                        }
                    }
                    row.SpriteRect  = sprite.Rect;
                    row.SpriteColor = sprite.Color;
                    row.SpriteRepeat =
                        glm::vec4(sprite.Repeat, sprite.Unlit ? 2.f : 1.f, sprite.Facing.BothSides ? 0.f : 1.f);
                    row.AlphaFactor *= sprite.Color.a;
                    row.Base *= sprite.Color;
                    if (sprite.Facing.FixedNormal)
                        row.SpriteNormal = glm::vec4(glm::vec3(sprite.Instance(draw.Transform)[2]), 1);
                }
                const bool opaque = row.AlphaMaterial == UINT32_MAX && !custom;
                if (hits.size() == hitCount)
                    hits.emplace_back();
                auto& hit = hits[hitCount++];
                hit.Parameters.clear();
                hit.Program  = program;
                hit.Index    = index != UINT32_MAX ? index : row.AlphaMaterial;
                hit.NonCaster = reference && !draw.CastShadows;
                hit.Standard = standard && hit.Index != UINT32_MAX;
                hit.Entity = draw.EntityID;
                hit.Root = draw.InstanceRoot;
                hit.Material = draw.Material;
                hit.Section = section;
                hit.Caster = draw.CastShadows;
                hit.TestsOpacity = custom || mode == MaterialAlphaMode::Mask || mode == MaterialAlphaMode::Dithered;
                hit.MissingTexture = (indirect && standard && !hit.Standard) ||
                                     (custom && binding && !binding->Textures.empty() && hit.Index == UINT32_MAX) ||
                                     (opaque && hit.TestsOpacity);
                if (hit.MissingTexture)
                    textures.Incomplete = true;
                if (view.RequireRayMaterials && program && (!program->HasSurface || !program->RayTracingWarning.empty()))
                    throw std::runtime_error("Cannot export a ray material without a supported surface: " + program->DebugName);
                hit.Dither   = reference && custom && IsTransparentMaterial(mode) ? 2u :
                               uint32_t(mode == MaterialAlphaMode::Dithered);
                if (custom && binding && !binding->Defaults.empty() &&
                    program->RaySurfaceSource.find("uniform ") != std::string::npos)
                {
                    const auto& bytes = binding->Defaults.front().Bytes;
                    hit.Parameters.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                }
                build.Mask |= opaque ? 1 : 2;
                build.Layout.push_back(section * 2 + opaque);
                if (reference)
                {
                    auto mix = [&](uint64_t value) { build.MaterialHash = (build.MaterialHash ^ value) * 1099511628211ull; };
                    mix(reinterpret_cast<uintptr_t>(program.get()));
                    mix(hit.Standard);
                    mix(hit.Index != UINT32_MAX);
                    mix(hit.Dither);
                    mix(hit.NonCaster);
                    uint32_t digest = 2166136261u;
                    if (binding)
                        for (const auto& block : binding->Defaults)
                            for (auto byte : block.Bytes)
                                digest = (digest ^ uint32_t(byte)) * 16777619u;
                    // A triangle count is bounded by UINT32_MAX / 3. The high bit marks sections eligible for a walk.
                    build.Surfaces.push_back({index, (range.IndexCount / 3) | (standard && walk ? 0x80000000u : 0u), UINT32_MAX, digest});
                }
                build.Records.push_back(row);
                build.Desc.Geometries.push_back({original,
                                                 offset,
                                                 stride,
                                                 mesh.VertexCount,
                                                 indices,
                                                 size_t(first) * 4,
                                                 RH::IndexType::Uint32,
                                                 range.IndexCount,
                                                 opaque});
                build.Triangles += range.IndexCount / 3;
                build.LocalBounds.Expand(draw.LocalBounds);
            }
            return build;
        }
    } // namespace

    RayTracingStatistics RayTracingScene::Statistics() const
    {
        auto stats = m_Stats;
        if (auto cache = m_Deformations.lock(); cache && cache->Serial == m_Serial)
        {
            stats.SharedDeformations    = cache->Shared;
            stats.DeformationDispatches = cache->Dispatches;
        }
        return stats;
    }

    bool RayTracingScene::Available(const RH::Device& device, const RenderWorld& world)
    {
        return world.Settings.RayTracing.Enabled && device.GetRayTracingCapabilities().RayTracingPipeline;
    }

    bool RayTracingScene::Declare(RenderGraph&                       graph,
                                  RenderWorld&                       world,
                                  const RenderView&                  view,
                                  ViewTarget&                        target,
                                  const std::shared_ptr<RH::Device>& device,
                                  RayTracingStatistics&              stats, bool shadows)
    {
        const bool reference = view.DebugMode == SceneViewMode::PathTraced;
        auto& scene = reference ? world.ReferenceScene : world.RayTracing;
        // An interrupted BLAS update can leave unbuilt handles in the geometry cache.
        if (scene && (scene->m_Device != device || scene->m_BlasPending))
            scene.reset();
        const auto caps = device->GetRayTracingCapabilities();
        if (!shadows && (view.DebugMode != SceneViewMode::RayTracedInstances || !caps.RayQuery ||
                         !world.Settings.RayTracing.Enabled))
            return false;
        if (shadows && !(reference ? caps.RayTracingPipeline : Available(*device, world)))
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
        scene->m_Prepared = world.RayMaterials && world.RayMaterials->Device.lock() == device ?
                                world.RayMaterials : nullptr;
        scene->m_RequireRayMaterials = view.RequireRayMaterials;
        scene->m_Consumed = true;
        auto serial       = device->GetFrameSerials().first;
        // Cameras in the same window frame can select different silhouettes.
        std::vector<Selection> selection;
        for (const auto& draw : view.Draws)
            if ((!reference && draw.Lod) || draw.Sprite)
            {
                std::array<float, 16> transform;
                std::memcpy(transform.data(), &draw.Transform, sizeof(transform));
                selection.emplace_back(draw.EntityID, draw.InstanceRoot, draw.Mesh, transform, draw.Lod);
            }
        std::sort(selection.begin(), selection.end());
        if (!scene->m_Top || scene->m_Serial != serial || selection != scene->m_Selection ||
            scene->m_HiddenHierarchy != view.HiddenHierarchy || scene->m_LayerLights != view.LayerLights)
        {
            scene->m_Selection = std::move(selection);
            scene->m_HiddenHierarchy = view.HiddenHierarchy;
            scene->m_LayerLights     = view.LayerLights;
            if (serial != scene->m_Serial)
                scene->m_ViewIndex = 0;
            scene->m_Serial = 0;
            scene->m_BlasPending = true;
            scene->Prepare(graph, world, view, serial);
        }
        // The instance table represents the TLAS and its matching custom indices as one graph resource.
        auto table = graph.ImportBuffer("Ray tracing TLAS", scene->m_Table);
        if (!shadows)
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
        KANS_PROFILE_SCOPE("Prepare ray tracing scene");
        size_t hitCount = 0;
        if (!m_TextureRows)
            m_TextureRows = std::make_shared<TextureRows>();
        m_TextureRows->Generation = generation;
        m_TextureRows->Incomplete = false;
        m_Records.clear();
        std::vector<std::shared_ptr<void>> leases;
        m_Geometries.clear();
        m_Materials.reset();
        m_Images.clear();
        m_MaterialHash = 14695981039346656037ull;
        auto& normals = m_NormalMatrices;
        std::vector<Bottom*>   builds, compactions;
        struct Update
        {
            RH::Handle<RH::AccelerationStructure>   Target;
            bool                                    Refit;
            std::vector<RH::RayTracingGeometryDesc> Inputs;
        };
        std::vector<Update>          updates;
        std::vector<GraphUse>        inputs;
        std::unordered_set<uint32_t> reads;
        auto*                        assets = view.Assets.get();
        FrameDeformation             deformation(graph, assets, *m_Device);
        const auto&                  settings = world.Settings.RayTracing;
        // Pass pipelines are owned by their view. Retire the matching RT cache
        // after that view (or an old descriptor layout) has gone away.
        for (auto it = m_TraceCache.begin(); it != m_TraceCache.end();)
            if (it->first.use_count() == 1 && std::exchange(it->second->Retiring, true))
                it = m_TraceCache.erase(it);
            else
                ++it;
        const bool reference = view.DebugMode == SceneViewMode::PathTraced;
        uint64_t remaining = settings.TriangleBudget, dynamicRemaining = settings.DeformableTriangleBudget;
        // Reserve work in age order, without reordering instances or their hit records.
        // Partial credit also lets a mesh larger than one frame's budget make progress.
        if (!reference && dynamicRemaining)
        {
            std::vector<Bottom*> waiting;
            for (auto& [key, levels] : m_Dynamic)
                for (auto& [level, item] : levels.Items)
                    if (item.WaitingSince && item.LastUse + 1 == generation)
                        waiting.push_back(&item);
            std::stable_sort(waiting.begin(), waiting.end(), [](const Bottom* a, const Bottom* b) {
                return a->WaitingSince < b->WaitingSince;
            });
            for (auto* item : waiting)
            {
                if (item->PendingTriangles <= settings.DeformableTriangleBudget)
                {
                    item->Credit = 0;
                    if (item->PendingTriangles > dynamicRemaining)
                        continue;
                }
                const auto grant = std::min(dynamicRemaining, item->PendingTriangles - item->Credit);
                item->Credit += grant;
                dynamicRemaining -= grant;
                if (!dynamicRemaining)
                    break;
            }
        }
        auto     draws = world.CollectDraws(0, view.HiddenHierarchy);
        for (const auto& draw : view.Draws)
            if (draw.Sprite)
            {
                RenderWorld::DrawProxy proxy {draw.Mesh,
                                              draw.Material,
                                              draw.Section,
                                              draw.Transform,
                                              draw.LocalBounds,
                                              draw.LocalBounds.Transformed(draw.Transform),
                                              draw.EntityID,
                                              draw.InstanceRoot};
                proxy.CastShadows = draw.CastShadows;
                if (draw.HasWorldBounds)
                    proxy.WorldBounds = draw.WorldBounds;
                proxy.SkinPose    = draw.SkinPose;
                proxy.Sprite      = draw.Sprite;
                proxy.Parameters  = draw.Parameters ? draw.Parameters : draw.Sprite->Parameters;
                draws.push_back(std::move(proxy));
            }
        auto* gi = view.DebugMode == SceneViewMode::PathTraced ? nullptr : world.DynamicGI.get();
        Surfaces.clear();
        const bool indirect = reference || gi || view.Environment.Reflections.Method == ReflectionMethod::RayTraced;
        if (gi)
            gi->Changes.clear();
        FrameMaterials materials;
        DrawLevels levels;
        if (!reference)
            for (const auto& draw : view.Draws)
                if (draw.Lod)
                    levels.emplace(draw.EntityID, &draw);
        std::map<std::pair<uint64_t, uint64_t>, uint32_t> occurrences;
        for (size_t begin = 0, end; begin < draws.size(); begin = end)
        {
            const auto&    proxy  = draws[begin];
            const uint64_t entity = proxy.EntityID;
            end                   = begin + 1;
            while (end < draws.size() && draws[end].EntityID == proxy.EntityID && draws[end].Mesh == proxy.Mesh &&
                   draws[end].Section > draws[end - 1].Section)
                ++end;
            auto  resource = view.MeshResources.find(proxy.Mesh);
            auto* mesh     = resource != view.MeshResources.end() ? resource->second.get() :
                             assets                               ? assets->GetMesh(proxy.Mesh, false) :
                                                                    nullptr;
            if (!mesh)
                continue;
            const auto& stream  = proxy.Mesh.Stream;
            const auto& pose    = proxy.SkinPose;
            const bool  dynamic = pose || stream || mesh->Skin || mesh->HasSkeletonSkin || !mesh->MorphTargets.empty();
            if (!dynamic && !mesh->GeometryIdentity() && !mesh->EnsureBuffers())
                continue;
            auto pool = dynamic ? nullptr : assets ? assets->GetStaticGeometry(proxy.Mesh, *mesh) : mesh->Geometry;
            if (!pool && !mesh->EnsureBuffers())
                continue;
            auto original = pool ? pool->Vertices : mesh->Vertices;
            auto indices  = pool ? pool->Indices : mesh->Indices;

            // Procedural draws may supply a single material for the entire mesh.
            const bool whole = end == begin + 1 && !proxy.Section && !stream && !world.GetAssetManager();
            const auto firstHit = hitCount;
            const uint8_t level = levels.empty() || mesh->Lods.empty() ? 0 : DrawLevel(view, levels, proxy);
            auto       build    = Describe(materials, view,
                                           level,
                                           *mesh,
                                           pool,
                                           &draws[begin],
                                           end - begin,
                                           dynamic,
                                           whole,
                                           indirect,
                                           m_Hits,
                                           hitCount,
                                           *m_TextureRows,
                                           m_Stats);
            if (!build.Triangles)
                continue;
            const uint64_t root     = proxy.InstanceRoot;
            auto& cache = dynamic ?
                m_Dynamic[{entity, root, occurrences[{entity, root}]++, stream ? nullptr : mesh->GeometryIdentity(), build.Layout}] :
                m_Bottoms[{mesh->GeometryIdentity(), build.Layout}];
            cache.Seen = generation;
            auto& wanted = cache.Items[level];
            auto& budget = dynamic ? dynamicRemaining : remaining;
            const auto limit = dynamic ? settings.DeformableTriangleBudget : settings.TriangleBudget;
            auto reserve = [&](Bottom& item) {
                if (reference)
                    return true;
                if (dynamic)
                {
                    if (item.Credit >= build.Triangles)
                        return limit != 0;
                    const auto needed = build.Triangles - item.Credit;
                    if (needed <= budget)
                    {
                        budget -= needed;
                        return true;
                    }
                    if (!item.WaitingSince)
                        item.WaitingSince = generation;
                    item.PendingTriangles = build.Triangles;
                    if (build.Triangles > limit)
                        item.Credit += std::exchange(budget, uint64_t(0));
                    return false;
                }
                if (build.Triangles <= budget)
                {
                    budget -= build.Triangles;
                    return true;
                }
                if (build.Triangles > limit && item.LastUse != generation)
                    item.Credit += std::exchange(budget, uint64_t(0));
                return item.Credit >= build.Triangles;
            };
            Bottom* selected = &wanted;
            if (!wanted.Structure && !reserve(wanted))
            {
                const bool firstRequest = wanted.LastUse != generation;
                wanted.LastUse = generation;
                wanted.LastFrame = serial;
                for (auto& [lod, candidate] : cache.Items)
                    if (candidate.Structure && (!selected->Structure || candidate.LastFrame > selected->LastFrame))
                        selected = &candidate;
                if (!selected->Structure)
                {
                    hitCount = firstHit;
                    if (firstRequest)
                        ++m_Stats.Pending;
                    continue;
                }
                // Layout keys guarantee identical section/material order and opacity.
                // Keep this instance's hits and bindings, but address the resident triangles.
                for (size_t i = 0; i < build.Records.size(); ++i)
                    build.Records[i].FirstIndex = selected->Records[i].FirstIndex;
            }
            auto& bottom = *selected;
            const bool visiting = bottom.LastUse != generation;
            bottom.LastFrame = serial;
            const auto version       = pose ? pose->Version : 0;
            const auto streamVersion = stream ? stream->Version : 0;
            const auto extent =
                build.LocalBounds.IsValid() ? build.LocalBounds.Max - build.LocalBounds.Min : glm::vec3(0);
            const float volume   = extent.x * extent.y * extent.z;
            bool        topology = !bottom.Structure;
            if (dynamic && bottom.Structure && selected == &wanted)
            {
                const auto& old = std::get<RH::BottomLevelDesc>(bottom.Structure->GetDesc()).Geometries;
                topology        = (!stream && original != bottom.Original) || old.size() != build.Records.size();
                if (stream && (bottom.StreamVersion != streamVersion || bottom.Stream.lock() != stream))
                    topology |= stream->Post ? indices != bottom.Indices : bottom.Connectivity != stream->Data.Indices;
                for (size_t i = 0; !topology && i < old.size(); ++i)
                {
                    const auto& next = build.Desc.Geometries[i];
                    topology         = old[i].VertexCount != next.VertexCount || old[i].IndexCount != next.IndexCount ||
                                       old[i].IndexOffset != next.IndexOffset || old[i].Opaque != next.Opaque;
                }
            }
            const bool dirty = topology || (dynamic && (bottom.Version != version || bottom.StreamVersion != streamVersion ||
                                                  bottom.Stream.lock() != stream || bottom.Pose.lock() != pose ||
                                                  (pose && bottom.Weights != pose->MorphWeights)));
            const bool stale = dirty && bottom.Structure && (selected != &wanted || !reserve(bottom));
            bottom.LastUse = generation;
            if (stale)
                ++m_Stats.StaleDeformable;
            // UVs remain in the source stream. Posed normals use the same deformation as the BLAS.
            std::shared_ptr<FrameUniforms> attributes;
            if ((indirect || build.CustomHit) && mesh->Skin && assets && !stale)
            {
                build.Attributes = true;
                auto result = deformation.Get(*mesh, assets->GetSkinningPalette(pose, mesh), pose, true);
                if (!result.Vertices)
                    throw std::runtime_error("Unable to deform GI normals");
                if (reads.insert(result.Resource.Index).second)
                    inputs.emplace_back(result.Resource, GraphAccess::StorageRead);
                attributes = result.Lease;
                for (auto& row : build.Records)
                {
                    row.Positions    = result.Vertices->GetDeviceAddress();
                    row.Normals      = row.Positions + 12;
                    row.NormalStride = result.Stride;
                }
            }
            if (dirty && !stale)
            {
                bottom.Credit    = 0;
                bottom.PoolLease = pool;
                if (dynamic)
                {
                    auto palette = assets && mesh->Skin ? assets->GetSkinningPalette(pose, mesh) : nullptr;
                    if (mesh->Skin)
                    {
                        if (!assets)
                            throw std::runtime_error("Skinning requires a render asset cache");
                        // At rest use the same compute layout so a zero morph weight can refit.
                        auto result = deformation.Get(*mesh, palette, pose, build.Attributes);
                        if (!result.Vertices)
                            throw std::runtime_error("Unable to deform ray tracing mesh");
                        if (reads.insert(result.Resource.Index).second)
                            inputs.emplace_back(result.Resource, GraphAccess::StorageRead);
                        for (auto& geometry : build.Desc.Geometries)
                        {
                            geometry.Vertices     = result.Vertices;
                            geometry.VertexStride = result.Stride;
                        }
                        topology |= bottom.Structure && std::get<RH::BottomLevelDesc>(bottom.Structure->GetDesc())
                                                                .Geometries.front()
                                                                .VertexStride != result.Stride;
                    }
                    const bool refit = !topology && bottom.Refits < settings.DeformableRebuildInterval &&
                                       volume <= bottom.BuildVolume * 2.f;
                    if (!refit)
                    {
                        bottom.Structure   = m_Device->CreateBottomLevel(build.Desc);
                        if (stream && !stream->Post)
                            bottom.Connectivity = stream->Data.Indices;
                        bottom.BuildVolume = volume;
                        bottom.Refits      = 0;
                        ++m_Stats.DeformableRebuilds;
                    }
                    else
                    {
                        ++bottom.Refits;
                        ++m_Stats.DeformableRefits;
                    }
                    updates.push_back({bottom.Structure, refit, std::move(build.Desc.Geometries)});
                    bottom.Version       = version;
                    bottom.StreamVersion = streamVersion;
                    bottom.Pose          = pose;
                    bottom.Stream        = stream;
                    if (pose)
                        bottom.Weights = pose->MorphWeights;
                }
                else
                {
                    bottom.Structure = m_Device->CreateBottomLevel(build.Desc);
                    builds.push_back(&bottom);
                    ++m_Stats.BlasBuilt;
                    m_Stats.TrianglesBuilt += build.Triangles;
                }
            }
            else if (!dynamic && visiting)
            {
                auto size = bottom.Structure->GetCompactedBytes();
                if (size && *size < bottom.Structure->GetAllocationBytes())
                    compactions.push_back(&bottom);
            }
            if (!stale)
            {
                bottom.WaitingSince = bottom.PendingTriangles = bottom.Credit = 0;
                bottom.AttributeLease = std::move(attributes);
                bottom.Original  = original;
                bottom.Indices   = indices;
                bottom.Records   = std::move(build.Records);
                bottom.Mask      = build.Mask;
            }
            else
            {
                // A stale pose still uses the current instance's material rows and SBT.
                for (size_t i = 0; i < bottom.Records.size(); ++i)
                {
                    auto& row = build.Records[i];
                    const auto& previous = bottom.Records[i];
                    row.Indices = previous.Indices;
                    row.Vertices = previous.Vertices;
                    row.FirstIndex = previous.FirstIndex;
                    row.Positions = previous.Positions;
                    row.Normals = previous.Normals;
                    row.NormalStride = previous.NormalStride;
                    row.VertexStride = previous.VertexStride;
                }
                bottom.Records = std::move(build.Records);
            }
            bottom.Materials = std::move(build.Materials);
            if (visiting)
            {
                auto bytes = bottom.Structure->GetAllocationBytes();
                ++m_Stats.BlasCount;
                m_Stats.BlasBytes += bytes;
                if (bottom.Compacted)
                    m_Stats.CompactedBytes += bytes;
                if (dynamic)
                {
                    ++m_Stats.DeformableBlasCount;
                    m_Stats.DeformableBlasBytes += bytes;
                }
                m_Stats.AlphaTestedGeometries += std::count_if(bottom.Records.begin(), bottom.Records.end(),
                    [](const auto& row) { return row.AlphaMaterial != UINT32_MAX; });
            }
            if (!bottom.Materials.empty())
                m_Materials = assets->GetBindlessMaterialGroup();
            for (auto& material : bottom.Materials)
            {
                leases.push_back(material);
                if (reference)
                    for (const auto& image : material->Images)
                        build.MaterialHash = (build.MaterialHash ^ reinterpret_cast<uintptr_t>(image.get())) * 1099511628211ull;
                if (reference || (!m_TextureRows->Rows.empty()))
                {
                    for (size_t i = 0; i < material->Images.size(); ++i)
                        if (material->Images[i] && (i != 11 || material->Transmission) &&
                            (i != 12 || (material->Features & StandardSubsurface)))
                            m_Images.push_back(material->Images[i]);
                }
                else
                {
                    m_Images.push_back(material->Images[0]);
                    if (indirect) m_Images.push_back(material->Images[4]);
                    if (indirect && material->Transmission) m_Images.push_back(material->Images[11]);
                }
            }
            if (reference)
            {
                m_MaterialHash = (m_MaterialHash ^ build.MaterialHash) * 1099511628211ull;
                m_MaterialHash = (m_MaterialHash ^ version) * 1099511628211ull;
                m_MaterialHash = (m_MaterialHash ^ streamVersion) * 1099511628211ull;
            }
            leases.push_back(bottom.Original);
            leases.push_back(bottom.Indices);
            if (bottom.AttributeLease)
                leases.push_back(bottom.AttributeLease);
            if (bottom.PoolLease)
                leases.push_back(bottom.PoolLease);
            const auto row = m_Records.size();
            if (row == m_Instances.size())
                m_Instances.emplace_back();
            auto& instance = m_Instances[row];
            if (instance.BottomLevel != bottom.Structure)
                instance.BottomLevel = bottom.Structure;
            // One record per section per pass. The geometry stride is one, visibility
            // reuses the same any-hit with SkipClosestHit. BLASes can be instanced
            // with entirely different material lists.
            instance.ShaderBindingTableRecordOffset = uint32_t(firstHit);
            instance.CustomIndex = uint32_t(m_Records.size());
            // Vulkan accepts any common bit. Non-casters must not retain the geometry bits.
            instance.ForceNoOpaque =
                (reference && !proxy.CastShadows) || (proxy.Sprite && !proxy.Sprite->Facing.BothSides);
            // Bits 0 and 1 identify ordinary casters, 2 non-casters, 3 shadow-only sprites.
            instance.Mask    = proxy.Sprite && proxy.Sprite->Facing.ShadowOnly ? (proxy.CastShadows ? 8 : 0) :
                               proxy.CastShadows                               ? bottom.Mask :
                                                                                 4;
            const bool moved = row >= m_PreviousTransforms.size() || m_PreviousTransforms[row] != proxy.Transform;
            if (moved)
                for (int axis = 0; axis < 3; ++axis)
                    for (int column = 0; column < 4; ++column)
                        instance.Transform[axis][column] = proxy.Transform[column][axis];
            const auto layers = view.LayerLights ? world.LayersOf(proxy.EntityID) : UINT32_MAX;
            m_Records.push_back(
                {uint32_t(entity), uint32_t(entity >> 32), uint32_t(m_Geometries.size()), layers});
            // Any cut-out section can be reached from another section of this instance.
            // Keep the whole walk local when the boundary is not solid.
            const bool solid = (build.Mask & 2) == 0;
            for (auto data : build.Surfaces)
            {
                if (!solid)
                    data.y &= 0x7fffffffu;
                // Reserve bits 4..7 for four disjoint groups of walking instances.
                // Candidate confirmation still checks the full owner index.
                if (data.y >> 31)
                    instance.Mask |= uint8_t(16u << (instance.CustomIndex % 4u));
                // Keep the caster flag alongside the material and deformation digest.
                data.w = ((data.w ^ uint32_t(version) ^ uint32_t(streamVersion)) << 1) | uint32_t(proxy.CastShadows);
                Surfaces.push_back({proxy.Transform, data});
            }
            m_Geometries.insert(m_Geometries.end(), bottom.Records.begin(), bottom.Records.end());
            if (row == normals.size())
            {
                m_PreviousTransforms.push_back(proxy.Transform);
                normals.push_back(glm::transpose(glm::inverse(proxy.Transform)));
            }
            else if (moved)
            {
                m_PreviousTransforms[row] = proxy.Transform;
                normals[row] = glm::transpose(glm::inverse(proxy.Transform));
            }
            if (gi)
            {
                // Record both swept endpoints, including objects outside the camera frustum.
                DynamicGIStorage::GeometryState next {proxy.Transform, build.LocalBounds.Transformed(proxy.Transform),
                    version, streamVersion, mesh->GeometryIdentity().get()};
                auto index = row;
                if (index == gi->Geometry.size())
                {
                    gi->Geometry.push_back(next);
                    gi->Changes.push_back(next.Box);
                }
                else
                {
                    auto& old = gi->Geometry[index];
                    if (old.Transform != next.Transform || old.Pose != version || old.Stream != streamVersion ||
                        old.Mesh != next.Mesh || (dynamic && dirty && !stale))
                    {
                        gi->Changes.push_back(old.Box);
                        gi->Changes.push_back(next.Box);
                    }
                    old = next;
                }
            }
        }
        m_Instances.resize(m_Records.size());
        if (assets && assets->Deformations && assets->Deformations->Serial == serial)
        {
            m_Deformations                = assets->Deformations;
            m_Stats.SharedDeformations    = assets->Deformations->Shared;
            m_Stats.DeformationDispatches = assets->Deformations->Dispatches;
        }
        // Two seconds at 60 Hz. Bound idle BLAS storage to 64 MiB across both
        // caches so a cut through large assets cannot double scene residency.
        constexpr uint64_t idleLimit = 64ull << 20;
        std::vector<std::tuple<uint64_t, Levels*, uint8_t>> idle;
        m_RetainedBytes = 0;
        auto retire = [&](auto& groups) {
            for (auto it = groups.begin(); it != groups.end();)
            {
                auto& group = it->second;
                if (group.Seen != generation)
                {
                    it = groups.erase(it);
                    continue;
                }
                for (auto entry = group.Items.begin(); entry != group.Items.end();)
                {
                    const auto& item = entry->second;
                    if (serial - item.LastFrame >= 120)
                    {
                        entry = group.Items.erase(entry);
                        continue;
                    }
                    if (item.Structure && item.LastFrame != serial)
                    {
                        idle.emplace_back(item.LastFrame, &group, entry->first);
                        m_RetainedBytes += item.Structure->GetAllocationBytes();
                    }
                    ++entry;
                }
                ++it;
            }
        };
        retire(m_Bottoms);
        retire(m_Dynamic);
        if (m_RetainedBytes > idleLimit)
        {
            std::sort(idle.begin(), idle.end());
            for (auto [frame, group, level] : idle)
            {
                m_RetainedBytes -= group->Items.at(level).Structure->GetAllocationBytes();
                group->Items.erase(level);
                if (m_RetainedBytes <= idleLimit)
                    break;
            }
        }
        if (gi)
            while (gi->Geometry.size() > m_Instances.size())
            {
                gi->Changes.push_back(gi->Geometry.back().Box);
                gi->Geometry.pop_back();
            }
        normals.resize(m_Instances.size());
        m_PreviousTransforms.resize(m_Instances.size());
        m_Hits.resize(hitCount);
        if (!reference)
            m_MaterialHash = 1;
        // Zero denotes a temporary texture fallback, including a masked caster
        // that could not obtain a bindless row yet.
        if (m_TextureRows->Incomplete || m_Stats.AlphaTestFallbacks)
            m_MaterialHash = 0;
        for (auto it = m_TextureRows->Pages.begin(); it != m_TextureRows->Pages.end();)
            it = it->second.LastUse != generation ? m_TextureRows->Pages.erase(it) : std::next(it);
        for (auto it = m_TextureRows->Rows.begin(); it != m_TextureRows->Rows.end();)
            if (it->second.LastUse != generation)
                it = m_TextureRows->Rows.erase(it);
            else
                ++it;
        m_Stats.Instances = m_Instances.size();
        if (m_Frames.empty())
            m_Frames.resize(m_Device->GetDesc().FramesInFlight + 1);
        // Grow every frame slot together, but only write the current slot.
        // A steady view must not allocate on subsequent frames in flight.
        auto ensureTable = [&](auto& buffer, const auto& rows) {
            const auto bytes = sizeof(rows.front()) * std::max<size_t>(1, rows.size());
            if (!buffer || buffer->GetDesc().Bytes < bytes)
            {
                buffer = m_Device->CreateBuffer({bytes, RH::BufferUsage::Storage, RH::MemoryUsage::Upload});
                ++m_Allocations;
            }
        };
        for (auto& views : m_Frames)
        {
            if (views.size() <= m_ViewIndex)
                views.emplace_back();
            auto& slot = views[m_ViewIndex];
            if (!slot.Top || std::get<RH::TopLevelDesc>(slot.Top->GetDesc()).MaxInstances < m_Instances.size())
            {
                slot.Top = m_Device->CreateTopLevel({std::max(1u, uint32_t(m_Instances.size())), false, "World TLAS"});
                ++m_Allocations;
            }
            ensureTable(slot.Instances, m_Records);
            ensureTable(slot.Sections, m_Geometries);
            ensureTable(slot.Normals, normals);
        }
        auto& current = m_Frames[serial % m_Frames.size()][m_ViewIndex++];
        m_Top = current.Top;
        m_Stats.TlasBytes = m_Top->GetAllocationBytes();
        m_Table = current.Instances;
        m_Sections = current.Sections;
        m_Normals = current.Normals;
        UploadTable(m_Table, m_Records);
        UploadTable(m_Sections, m_Geometries);
        UploadTable(m_Normals, normals);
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
        // Keep changes to cached geometry even when the last ray consumer disappears.
        // An unchanged scene can safely skip the TLAS build and reuse its frame slots.
        const bool changes = !builds.empty() || !compactions.empty() || !updates.empty();
        if (!updates.empty() || !inputs.empty())
        {
            inputs.emplace_back(geometry, GraphAccess::StorageReadWrite);
            graph.AddPass("Ray tracing deformable BLAS updates",
                          GraphPassKind::Compute,
                          std::move(inputs),
                          [jobs = std::move(updates)](RenderGraphContext& context) {
                              for (auto& job : jobs)
                                  context.Commands.BuildBottomLevel(job.Target, job.Refit, job.Inputs);
                          });
        }
        graph.AddPass("Ray tracing TLAS build",
                      GraphPassKind::Compute,
                      {{geometry, GraphAccess::StorageRead}, {table, GraphAccess::StorageWrite}},
                      [this, serial, leases = std::move(leases)](RenderGraphContext& context) {
                          for (auto& lease : leases)
                              context.Commands.Retain(lease);
                          context.Commands.BuildTopLevel(m_Top, m_Instances);
                          m_Serial = serial;
                          m_BlasPending = false;
                      },
                      changes);
        m_BlasPending = changes;
        m_Stats.PreparationMilliseconds = RenderClockMilliseconds() - start;
    }

    namespace
    {
        constexpr char DebugShader[] = R"(#version 460
#define KANS_RAY_GEOMETRY
#include <Kans3D/RayQuery.glsl>
layout(local_size_x=8,local_size_y=8) in;
layout(set=0,binding=0) uniform accelerationStructureEXT scene;
layout(set=0,binding=1,rgba8) uniform writeonly image2D outputImage;
layout(set=0,binding=4,std430) readonly buffer Normals { mat4 normalMatrices[]; };
layout(push_constant) uniform Camera { mat4 inverseVP; vec4 background; };
vec3 normalAt(KansGeometry section, uint index) {
    uint base = (section.stride / 4u) * KansVertex(section,index) + 3u;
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
    if (KansClosestHit(scene, 7u, start, 0.0, direction, length(delta), 0u, hit)) {
        KansGeometry section = sections[records[hit.customIndex].z + hit.geometry];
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
        auto& selected = m_Materials ? m_AlphaPipeline : m_Pipeline;
        if (!selected)
        {
            const auto& data = Shaders::RayInstances(bool(m_Materials)).Product();
            if (auto error = std::get_if<AssetError>(&data))
                throw std::runtime_error(error->Message);
            auto layout = m_Device->CreateBindGroupLayout({0,
                                                           {{0, BindingType::AccelerationStructure},
                                                            {1, BindingType::StorageTexture},
                                                            {2, BindingType::ReadOnlyStorageBuffer},
                                                            {3, BindingType::ReadOnlyStorageBuffer},
                                                            {4, BindingType::ReadOnlyStorageBuffer}}});
            std::vector<RH::Handle<RH::BindGroupLayout>> layouts {layout};
            if (m_Materials)
                layouts.push_back(view.Assets->GetBindlessMaterialLayout());
            selected = m_Device->CreateComputePipeline({m_Device->CreateShader(std::get<ShaderData>(data)),
                                                        layouts,
                                                        sizeof(CameraData),
                                                        "Ray traced instances"});
        }
        const auto  pipeline = selected;
        const auto& camera   = view.Scene.sceneCamera;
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
                          RH::BindGroupDesc group {pipeline->GetDesc().GroupLayouts.front()};
                          group.Entries                    = {{0}, {1}, {2, m_Table}, {3, m_Sections}, {4, m_Normals}};
                          group.Entries[0].Structure       = m_Top;
                          group.Entries[1].TextureResource = context.Texture(output);
                          group.Entries[1].Subresource     = RH::TextureSubresource {};
                          context.Commands.BindComputePipeline(pipeline);
                          context.Commands.BindGroup(context.Device.CreateBindGroup(group));
                          if (m_Materials)
                              context.Commands.BindGroup(m_Materials);
                          for (auto& image : m_Images)
                              context.Commands.UseBindlessTexture(image);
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

#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::RayInstances {2, [](unsigned i) -> Shaders::Source {
                                                     std::string source = DebugShader;
                                                     if (i)
                                                         source.insert(source.find('#', 1), "#define KANS_RAY_ALPHA\n");
                                                     return {"Ray traced instances", {}, {}, std::move(source)};
                                                 }};
#endif

} // namespace Kans

#include "RayShadows.inl"
