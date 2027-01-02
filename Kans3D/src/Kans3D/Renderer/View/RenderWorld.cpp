#include "kspch.h"
#include "Kans3D/Renderer/View/RenderLayers.h"
#include "Kans3D/Renderer/View/Sorting.h"
#include "RenderWorld.h"
#include "Kans3D/Tiles/TileSet.h"
#include <stdexcept>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Asset/Runtime/TextureData.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Physics/Cloth/ClothSolver.h"
#include "Kans3D/Physics/Motion/GeometryCache.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/UI/PictureCanvas.h"
#include "Kans3D/VFX/VfxWorld.h"
#include "Kans3D/Renderer/2D/SpriteDeformation.h"
#include "Kans3D/Renderer/2D/SpriteLayout.h"
#include "Kans3D/Renderer/Lighting/PlaneLighting.h"
#include "Kans3D/Renderer/Geometry/OcclusionMap.h"
#include "Kans3D/Renderer/Resource/RenderAssetCache.h"

namespace Kans
{
    std::atomic<uint64_t> RenderWorld::s_Identity {1};

    namespace
    {
        template<class... Components>
        struct ShadowMotion
        {
            static bool Contains(Entity entity) { return (entity.HasComponent<Components>() || ...); }

            static void Collect(const entt::registry& registry, std::unordered_set<UUID>& roots)
            {
                const auto append = [&](auto component) {
                    using Component = std::remove_pointer_t<decltype(component)>;
                    const auto view = registry.view<const Component, const IDComponent>();
                    for (const auto entity : view)
                        roots.insert(view.template get<const IDComponent>(entity).ID);
                };
                (append(static_cast<Components*>(nullptr)), ...);
            }
        };

        // Importing a skeleton also installs an animator with the rest controller.
        // Its rigid siblings can reuse shadow depth. Skinned draws are rejected
        // separately and rigid world transforms are part of the cache key.
        bool AnimatedHierarchy(const AnimatorComponent& animator, const PrefabInstanceComponent* instance)
        {
            return !instance || animator.ControllerSource || !instance->IsGeneratedAnimator(animator);
        }

        using ShadowMotionComponents = ShadowMotion<ModelPoseComponent,
                                                    SpringBoneComponent,
                                                    GeometryCacheComponent,
                                                    ClothComponent,
                                                    AimConstraintComponent,
                                                    MultiParentConstraintComponent,
                                                    SurfaceAnchorComponent,
                                                    IKComponent,
                                                    ShapeKeysComponent,
                                                    CharacterControllerComponent,
                                                    VehicleComponent,
                                                    RagdollComponent>;
    } // namespace

    void RenderWorld::UpdateCover()
    {
        if (!m_Scene) return;
        Entity selected;
        for (auto handle : m_Scene->m_Registry.view<VolumeComponent, TransformComponent, IDComponent>())
        {
            Entity entity {handle,m_Scene};
            const auto& p=entity.GetComponent<VolumeComponent>();
            if (p.Enabled && p.CaptureOcclusion && m_Scene->IsEntityActive(entity) &&
                (!selected || p.Priority>selected.GetComponent<VolumeComponent>().Priority ||
                 (p.Priority==selected.GetComponent<VolumeComponent>().Priority && entity.GetUUID()<selected.GetUUID())))
                selected=entity;
        }
        if (!selected) { Cover.reset(); return; }
        const auto& p=selected.GetComponent<VolumeComponent>();
        auto direction=glm::length(p.CaptureDirection)>.001f ? glm::normalize(p.CaptureDirection) : glm::vec3(0,-1,0);
        auto axis=glm::normalize(glm::cross(direction,std::abs(direction.y)>.99f ? glm::vec3(0,0,1) : glm::vec3(0,1,0)));
        glm::mat4 basis(glm::mat3(axis,glm::cross(direction,axis),direction));
        auto extent=glm::max(p.HalfExtents,glm::vec3(.001f));
        auto projection=glm::translate(glm::mat4(1),glm::vec3(.5f)) *
            glm::scale(glm::mat4(1),.5f/glm::vec3(extent.x,extent.z,extent.y)) *
            glm::transpose(basis)*glm::inverse(m_Scene->GetWorldTransform(selected));
        if (!std::isfinite(projection[0][0])) { Cover.reset(); return; }
        std::vector<OcclusionMap::Input> inputs;
        for (const auto& entry : m_Order)
        {
            const auto& record = m_Records.at(entry.second);
            if (!record.MeshSource) continue;
            for (const auto& proxy : record.Draws)
            {
            if (proxy.RenderMobility!=Mobility::Static || proxy.SkinPose || proxy.Mesh.Stream) continue;
            const auto& bounds=proxy.WorldBounds;
            glm::vec3 center(projection*glm::vec4(bounds.Center(),1));
            auto half=(bounds.Max-bounds.Min)*.5f;
            auto radius=glm::abs(glm::vec3(projection[0]))*half.x+glm::abs(glm::vec3(projection[1]))*half.y+
                        glm::abs(glm::vec3(projection[2]))*half.z;
            if (glm::any(glm::lessThan(center+radius,glm::vec3(0))) ||
                glm::any(glm::greaterThan(center-radius,glm::vec3(1)))) continue;
            inputs.push_back({record.MeshSource,proxy.Section,proxy.Transform});
            }
        }
        if (!Cover) Cover=std::make_shared<OcclusionMap>();
        Cover->Update(std::clamp(p.CaptureResolution,16,2048),projection,std::move(inputs));
    }

    bool RenderWorld::IsStaticShadowCaster(const DrawProxy& proxy) const
    {
        if (proxy.RenderMobility != Mobility::Static || proxy.SkinPose || proxy.Mesh.Stream || proxy.Parameters)
            return false;
        if (m_Scene)
            for (auto entity = m_Scene->GetEntityByUUID(proxy.EntityID); entity; entity = m_Scene->GetParent(entity))
            {
                if (ShadowMotionComponents::Contains(entity))
                    return false;
                if (entity.HasComponent<AnimatorComponent>() &&
                    AnimatedHierarchy(entity.GetComponent<AnimatorComponent>(),
                                      entity.HasComponent<PrefabInstanceComponent>() ?
                                          &entity.GetComponent<PrefabInstanceComponent>() : nullptr))
                    return false;
                if (entity.HasComponent<RigidBodyComponent>() &&
                    entity.GetComponent<RigidBodyComponent>().Type != RigidBodyType::Static)
                    return false;
            }
        return true;
    }

    std::unordered_set<UUID> RenderWorld::CollectDynamicShadowEntities() const
    {
        KANS_PROFILE_SCOPE("Collect dynamic shadow hierarchies");
        if (!m_Scene)
            return {};
        const auto&              registry = m_Scene->m_Registry;
        std::unordered_set<UUID> roots;
        ShadowMotionComponents::Collect(registry, roots);
        const auto animators = registry.view<const AnimatorComponent, const IDComponent>();
        for (const auto entity : animators)
            if (AnimatedHierarchy(animators.get<const AnimatorComponent>(entity),
                                  registry.try_get<PrefabInstanceComponent>(entity)))
                roots.insert(animators.get<const IDComponent>(entity).ID);
        const auto bodies = registry.view<const RigidBodyComponent, const IDComponent>();
        for (const auto entity : bodies)
            if (bodies.get<const RigidBodyComponent>(entity).Type != RigidBodyType::Static)
                roots.insert(bodies.get<const IDComponent>(entity).ID);
        return ResolveHiddenEntities(roots);
    }

    Vfx::VfxWorld* RenderWorld::GetVfxWorld() const { return m_Scene ? &m_Scene->GetVfxWorld() : nullptr; }
    std::vector<RenderWorld::Probe> RenderWorld::CollectProbes() const
    {
        std::vector<Probe> result;
        if (m_Scene)
            for (auto handle : m_Scene->m_Registry.view<ReflectionProbeComponent, TransformComponent, IDComponent>())
            {
                Entity entity {handle, m_Scene};
                if (m_Scene->IsEntityActive(entity))
                    result.push_back({entity.GetUUID(), entity.GetComponent<ReflectionProbeComponent>(),
                                      m_Scene->GetWorldTransform(entity)});
            }
        return result;
    }
    std::vector<RenderWorld::Volume> RenderWorld::CollectVolumes() const
    {
        std::vector<Volume> result;
        if (m_Scene)
            for (auto handle : m_Scene->m_Registry.view<IrradianceVolumeComponent, TransformComponent, IDComponent>())
            {
                Entity entity {handle, m_Scene};
                if (m_Scene->IsEntityActive(entity))
                    result.push_back({entity.GetUUID(), entity.GetComponent<IrradianceVolumeComponent>(),
                                      m_Scene->GetWorldTransform(entity)});
            }
        return result;
    }

    AssetManager*  RenderWorld::GetAssetManager() const { return m_Scene ? m_Scene->m_PrefabAssets : nullptr; }
    void           RenderWorld::RefreshSpotTransform(SpotLight& light, const glm::mat4& world)
    {
        light.Position = glm::vec3(world[3]);
        // Aim follows the full parent transform, but scale never changes range.
        const auto direction = -glm::vec3(world[2]);
        light.Direction      = glm::length(direction) > 1e-6f ? glm::normalize(direction) : glm::vec3(0, 0, -1);
        const auto up        = glm::vec3(world[1]);
        light.Up             = glm::length(up) > 1e-6f ? glm::normalize(up) : glm::vec3(0, 1, 0);
    }

    void RenderWorld::RefreshAreaTransform(AreaLight& light, const glm::mat4& world)
    {
        light.Position = glm::vec3(world[3]);
        // Match spot local -Z, including mirrored transforms; metric size ignores scale/shear.
        auto [right, up] = AreaLightAxes(world);
        light.Right      = right;
        light.Up         = up;
    }

    void RenderWorld::SetAssetManager(AssetManager* assets)
    {
        if (m_Scene)
            m_Scene->SetPrefabAssetManager(assets);
    }
    RenderWorld::Record RenderWorld::ExtractEntity(Entity entity) const
    {
        Record record;
        const auto layers = entity.GetComponent<TransformComponent>().RenderLayers;
        if (layers && (layers & ~ReportedLayers))
        {
            const auto missing = layers & ~KansFileSystem::RenderLayers().Known() & ~ReportedLayers;
            if (missing && Log::GetCoreLogger())
            {
                for (unsigned bit = 0; bit < 32; ++bit)
                    if (missing & (1u << bit))
                        CORE_WARN("Unknown render layer {} on object {}, drawing it", bit, uint64_t(entity.GetUUID()));
                ReportedLayers |= missing;
            }
        }
        if (!m_Scene->IsEntityActive(entity))
            return record;
        const auto id   = entity.GetUUID();
        const auto root = m_Scene->GetPrefabInstanceRoot(entity);
        record.Sort     = MeshSubmissionKey::From(entity, root);
        const auto world = m_Scene->GetSpringBoneRenderTransform(entity);
        if ((entity.HasComponent<MeshComponent>() && entity.GetComponent<MeshComponent>().Visible) ||
            (entity.HasComponent<EditableMeshComponent>() && entity.GetComponent<EditableMeshComponent>().Visible))
        {
            CORE_ASSERT(!(entity.HasComponent<MeshComponent>() && entity.HasComponent<EditableMeshComponent>()),
                        "Mesh components are mutually exclusive");
            MeshComponent component;
            if (entity.HasComponent<EditableMeshComponent>())
            {
                const auto& editable        = entity.GetComponent<EditableMeshComponent>();
                component.Materials         = editable.Materials;
                component.CastShadows       = editable.CastShadows;
                component.RenderCustomDepth = editable.RenderCustomDepth;
                component.CustomStencil     = editable.CustomStencil;
                component.ReceiveShadows    = editable.ReceiveShadows;
                record.Key                  = MeshKey(m_Scene->ResolveEditableMesh(entity));
            }
            else
            {
                component  = entity.GetComponent<MeshComponent>();
                record.Key = MeshKey(component.Mesh);
            }
            record.Mesh             = ViewMeshSubmission {component, world, id, record.Sort.Root};
            record.OutlineTransform = world * glm::scale(glm::mat4(1), glm::vec3(1.007f));
            if (root && entity.HasComponent<PrefabOwnedComponent>())
            {
                std::function<glm::mat4(Entity)> relative = [&](Entity part) {
                    auto parent = m_Scene->GetParent(part);
                    auto local  = m_Scene->SpringBoneRenderLocal(part);
                    return parent && parent != root ? relative(parent) * local : local;
                };
                record.OutlineTransform = m_Scene->GetSpringBoneRenderTransform(root) *
                                          glm::scale(glm::mat4(1), glm::vec3(1.007f)) * relative(entity);
            }
            record.MeshSource = m_Scene->ResolveMesh(entity);
            if (record.MeshSource)
            {
                if (record.Key.Asset.IsValid() && record.MeshSource->assetID == record.Key.Asset)
                    record.Key.Asset = record.MeshSource->GetGeometryID();
                const auto&             data  = record.MeshSource->GetGeometry();
                const auto&             slots = record.MeshSource->GetMaterialSlots();
                Ref<const SkinningPose> skin;
                auto                    geometryWorld = world;
                Bounds                  animatedBounds;
                auto                    poseRoot = m_Scene->GetDeformationRoot(entity);
                if ((!data.Skin.empty() || !data.MorphTargets.empty()) && poseRoot)
                {
                    skin = m_Scene->GetSkinningPose(entity);
                    if (skin && !data.Skin.empty())
                    {
                        geometryWorld           = m_Scene->GetSpringBoneRenderTransform(poseRoot);
                        animatedBounds          = DeformedBounds(data, skin.get());
                        record.Mesh->Transform  = geometryWorld;
                        record.OutlineTransform = geometryWorld * glm::scale(glm::mat4(1), glm::vec3(1.007f));
                    }
                }
                if (!data.MorphTargets.empty())
                    animatedBounds = DeformedBounds(data, skin.get());
                for (size_t i = 0; i < data.Sections.size(); ++i)
                {
                    if (component.Section && *component.Section != i)
                        continue;
                    const auto& section     = data.Sections[i];
                    const auto  slot        = section.MaterialSlot;
                    const auto  material    = slot < component.Materials.size() && component.Materials[slot].IsValid() ?
                                                  component.Materials[slot] :
                                                  slots.at(slot).DefaultMaterial;
                    const auto  bindBounds  = !skin || data.Skin.empty() ?
                                                  section.LocalBounds :
                                                  section.LocalBounds.Transformed(data.SkinBindTransform);
                    const auto  localBounds = animatedBounds.IsValid() ? animatedBounds : bindBounds;
                    record.Draws.push_back({record.Key,
                                            material,
                                            uint32_t(i),
                                            geometryWorld,
                                            localBounds,
                                            localBounds.Transformed(geometryWorld),
                                            id,
                                            record.Sort.Root,
                                            component.CastShadows,
                                            component.ReceiveShadows,
                                            skin,
                                            {},
                                            component.RenderCustomDepth,
                                            component.CustomStencil,
                                            entity.GetComponent<TransformComponent>().RenderMobility,
                                            1,
                                            component.CullScreenSize});
                }
            }
        }
        if (entity.HasComponent<ClothComponent>())
        {
            const auto& c = entity.GetComponent<ClothComponent>();
            const auto  r = c.Runtime;
            if (c.Enabled && r && r->Active && r->BindingValid && r->Stream)
                for (auto& draw : record.Draws)
                    if (draw.Section == c.Section)
                    {
                        draw.Mesh = MeshKey(Ref<const DynamicVertexStream>(r->Stream));
                        draw.SkinPose.reset();
                        draw.Transform   = r->Root;
                        draw.LocalBounds = r->Stream->Data.LocalBounds;
                        draw.WorldBounds = draw.LocalBounds.Transformed(draw.Transform);
                    }
        }
        if (entity.HasComponent<GeometryCacheComponent>())
        {
            const auto& runtime = entity.GetComponent<GeometryCacheComponent>().Runtime;
            if (runtime && runtime->Stream && runtime->Mesh == record.MeshSource)
                for (auto& draw : record.Draws)
                    if (draw.Section == 0)
                    {
                        draw.Mesh = MeshKey(Ref<const DynamicVertexStream>(runtime->Stream));
                        draw.SkinPose.reset();
                        draw.LocalBounds = runtime->Stream->Data.LocalBounds;
                        draw.WorldBounds = draw.LocalBounds.Transformed(draw.Transform);
                    }
        }
        if (record.MeshSource && entity.HasComponent<MeshComponent>())
        {
            const auto&              component = entity.GetComponent<MeshComponent>();
            const auto&              settings  = component.Deformation;
            const auto&              data      = record.MeshSource->GetGeometry();
            const auto               old       = m_Records.find(entt::entity(entity));
            Ref<DynamicVertexStream> shared;
            for (auto& draw : record.Draws)
            {
                if ((draw.Mesh.Stream || data.Skin.empty() || settings.Mode == SkinningMode::Linear) &&
                    component.PreviewMask < 0 &&
                    std::none_of(
                        settings.Stack.begin(),
                        settings.Stack.end(),
                        [](const auto& d) { return d.Enabled && d.Weight > 0; }))
                    continue;
                auto stream = draw.Mesh.Stream ? Ref<DynamicVertexStream>() : shared;
                if (!stream)
                {
                    if (old != m_Records.end() && old->second.MeshSource == record.MeshSource)
                        for (const auto& previous : old->second.Draws)
                            if (previous.Section == draw.Section && previous.Mesh.Stream &&
                                previous.Mesh.Stream->Post && previous.Mesh.Stream->Post->Source == draw.Mesh)
                                stream = std::const_pointer_cast<DynamicVertexStream>(previous.Mesh.Stream);
                    if (!stream)
                    {
                        stream               = CreateRef<DynamicVertexStream>();
                        stream->Post         = CreateRef<PostSkinInput>();
                        stream->Post->Source = draw.Mesh;
                        const auto& rest =
                            draw.Mesh.Stream && draw.Mesh.Stream->Data.Vertices.size() != data.Vertices.size() ?
                                draw.Mesh.Stream->Data :
                                data;
                        stream->Data.Vertices = rest.Vertices;
                        stream->Data.Indices  = rest.Indices;
                        stream->Data.Sections = rest.Sections;
                        stream->Section       = draw.Section;
                    }
                    auto& input    = *stream->Post;
                    input.Pose     = draw.SkinPose;
                    input.Settings = settings;
                    input.Preview  = component.PreviewMask;
                    input.Entities.clear();
                    for (auto& d : input.Settings.Stack)
                    {
                        if (!d.Driver.empty())
                        {
                            auto rootEntity = m_Scene->GetDeformationRoot(entity);
                            if (!rootEntity)
                                rootEntity = entity;
                            float factor = 0;
                            if (!d.PoseDriver && rootEntity.HasComponent<AnimatorComponent>())
                            {
                                const auto& animator = rootEntity.GetComponent<AnimatorComponent>();
                                const auto& values   = animator.Parameters;
                                if (auto it = values.find(d.Driver); it != values.end())
                                    factor = float(it->second);
                                if (animator.Player)
                                    if (auto live = animator.Player->GetParameter(d.Driver))
                                        factor = float(*live);
                            }
                            if (d.PoseDriver && rootEntity.HasComponent<PoseDriverComponent>())
                            {
                                const auto& pose = rootEntity.GetComponent<PoseDriverComponent>();
                                for (size_t i = 0; i < pose.Drivers.size() && i < pose.Live.size(); ++i)
                                    for (size_t k = 0;
                                         k < pose.Drivers[i].Outputs.size() && k < pose.Live[i].Outputs.size();
                                         ++k)
                                        if (pose.Drivers[i].Outputs[k].Name == d.Driver)
                                            factor = pose.Live[i].Outputs[k];
                            }
                            d.Weight *= std::clamp(factor, 0.f, 1.f);
                        }
                        auto target = d.Entity ? m_Scene->GetEntityByUUID(UUID(d.Entity)) : Entity {};
                        input.Entities.push_back(
                            target ? glm::inverse(draw.Transform) * m_Scene->GetWorldTransform(target) : glm::mat4(1));
                    }
                    ++stream->Version;
                    if (!draw.Mesh.Stream)
                        shared = stream;
                }
                glm::vec3 extent(0);
                for (const auto& d : settings.Stack)
                    if (d.Enabled && d.Weight > 0)
                        extent += glm::vec3(std::abs(d.Amount) + d.Radius + d.Falloff) + glm::abs(d.Offset);
                draw.LocalBounds.Min -= extent;
                draw.LocalBounds.Max += extent;
                draw.WorldBounds         = draw.LocalBounds.Transformed(draw.Transform);
                stream->Data.LocalBounds = draw.LocalBounds;
                draw.Mesh                = MeshKey(Ref<const DynamicVertexStream>(stream));
                draw.SkinPose.reset();
            }
        }
        if (entity.HasComponent<DirLightComponent>())
        {
            DirLight light;
            static_cast<DirLightComponent&>(light) = entity.GetComponent<DirLightComponent>();
            light.Dirction                         = light.Direction;
            light.EntityID                         = id;
            record.Directional                     = light;
        }
        if (entity.HasComponent<PointLightComponent>())
        {
            PointLight light;
            static_cast<PointLightComponent&>(light) = entity.GetComponent<PointLightComponent>();
            light.Position                           = glm::vec3(world[3]);
            light.EntityID                           = id;
            record.Point                             = light;
        }
        if (entity.HasComponent<SpotLightComponent>())
        {
            SpotLight light;
            static_cast<SpotLightComponent&>(light) = entity.GetComponent<SpotLightComponent>();
            RefreshSpotTransform(light, world);
            light.EntityID = id;
            record.Spot    = light;
        }
        if (entity.HasComponent<AreaLightComponent>())
        {
            AreaLight light;
            static_cast<AreaLightComponent&>(light) = entity.GetComponent<AreaLightComponent>();
            RefreshAreaTransform(light, world);
            light.EntityID = id;
            record.Area    = light;
        }
        if (entity.HasComponent<SpriteRendererComponent>())
        {
            const auto& sprite = entity.GetComponent<SpriteRendererComponent>();
            record.Sprite      = {world,
                                  {},
                                  sprite.Color,
                                  sprite.TilingFactor,
                                  sprite.UVRect,
                                  sprite.FlipX,
                                  sprite.FlipY,
                                  sprite.SortingOrder,
                                  sprite.Texture,
                                  id,
                                  record.Sort.Root};
        }
        for (auto parent = m_Scene->GetParent(entity); parent; parent = m_Scene->GetParent(parent))
            record.Ancestors.push_back(parent.GetUUID());
        return record;
    }
    uint64_t RenderWorld::TemporalIdentity(UUID entity, UUID instanceRoot) const
    {
        if (!m_Scene)
            return 0;
        const auto     live             = m_Scene->GetEntityByUUID(entity);
        const auto     root             = instanceRoot != UUID(0) ? m_Scene->GetEntityByUUID(instanceRoot) : Entity {};
        const uint64_t entityGeneration = live ? uint64_t(uint32_t(live)) + 1 : 0;
        const uint64_t rootGeneration   = root ? uint64_t(uint32_t(root)) + 1 : 0;
        return entityGeneration | (rootGeneration << 32);
    }
    const std::vector<RenderWorld::DrawProxy>& RenderWorld::GetEntityDraws(entt::entity entity) const
    {
        static const std::vector<DrawProxy> empty;
        const auto                          found = m_Records.find(entity);
        return found == m_Records.end() ? empty : found->second.Draws;
    }
    bool RenderWorld::MatchesSubtree(UUID entity, UUID instanceRoot, UUID subtree) const
    {
        if (!subtree)
            return false;
        if (entity == subtree || instanceRoot == subtree)
            return true;
        if (m_Scene)
            for (auto parent = m_Scene->GetEntityByUUID(entity); parent; parent = m_Scene->GetParent(parent))
                if (parent.GetUUID() == subtree)
                    return true;
        return false;
    }
    bool RenderWorld::IsIsolated(const ViewHighlights& highlights, UUID entity, UUID instanceRoot, uint32_t slot) const
    {
        if (highlights.Isolate.empty())
            return true;
        for (const auto& [subtree, isolated] : highlights.Isolate)
            if (isolated == slot && MatchesSubtree(entity, instanceRoot, subtree))
                return true;
        return false;
    }
    static size_t
    ResolveSortingLayer(const SortingSettings& settings, uint32_t id, std::unordered_set<uint32_t>& reported)
    {
        const auto rank = settings.Rank(id);
        if (settings.Layers[rank].ID != id && !settings.Removed.count(id) && Log::GetCoreLogger() &&
            reported.insert(id).second)
            CORE_WARN("Unknown sorting layer {}, using Default", id);
        return rank;
    }

    ViewSorting RenderWorld::CollectSorting(const RenderView& view) const
    {
        const auto& settings = KansFileSystem::Sorting();
        ViewSorting result;
        result.Default.Layer = settings.Rank(0);
        result.Mode          = settings.Mode;
        result.Axis          = settings.Axis;
        if (!m_Scene)
            return result;
        const auto& camera = view.Scene.sceneCamera;
        if (auto source = m_Scene->GetEntityByUUID(camera.SourceEntity))
        {
            const auto& transform = source.GetComponent<TransformComponent>();
            if (transform.SortingOverride >= 1 && transform.SortingOverride <= 3)
            {
                result.Mode = SortingMode(transform.SortingOverride - 1);
                result.Axis = transform.SortingAxis;
            }
        }
        if (result.Mode == SortingMode::ViewDepth)
            result.Axis = -glm::vec3(glm::transpose(camera.viewMatrix)[2]);
        if (!(glm::dot(result.Axis, result.Axis) > 0))
            result.Axis = {0, 1, 0};
        const auto sortingRank = [&](uint32_t id) { return ResolveSortingLayer(settings, id, ReportedSortingLayers); };
        bool       grouped     = false;
        auto&      registry    = m_Scene->m_Registry;
        const auto objects     = registry.view<TransformComponent, IDComponent>();
        // Resolve the pools once. Most views have only one or two renderer kinds.
        const auto& groups   = registry.storage<SortingGroupComponent>();
        const auto& tiles    = registry.storage<TilemapComponent>();
        const auto& sprites  = registry.storage<SpriteRendererComponent>();
        const auto& meshes   = registry.storage<MeshComponent>();
        const auto& editable = registry.storage<EditableMeshComponent>();
        const auto& texts    = registry.storage<TextComponent>();
        const auto& panels   = registry.storage<UIWorldComponent>();
        const auto& effects  = registry.storage<ParticleSystemComponent>();
        const auto& lines    = registry.storage<LineComponent>();
        const auto& trails   = registry.storage<TrailComponent>();
        for (auto handle : objects)
        {
            const auto& t         = objects.get<TransformComponent>(handle);
            const bool  groupRoot = t.SortingGroup || groups.contains(handle);
            grouped |= groupRoot;
            Entity        entity {handle, m_Scene};
            const auto    id = uint64_t(objects.get<IDComponent>(handle).ID);
            ObjectSorting common;
            common.Order       = t.SortingGroup ? 0 : t.SortingOrder;
            common.Layer       = t.SortingGroup || !t.SortingLayer ? result.Default.Layer : sortingRank(t.SortingLayer);
            common.Interaction = t.MaskInteraction;
            common.Centre      = t.SortByCentre;
            if (groupRoot)
                common.Pivot = glm::vec3(m_Scene->GetWorldTransform(entity)[3]);
            ObjectSorting first       = common;
            unsigned      count       = 0;
            bool          explicitKey = false;
            SortPart      firstPart   = SortPart::Entity;
            const auto    recordPart  = [&](SortPart kind, const ObjectSorting& value) {
                explicitKey |= kind == SortPart::Line || kind == SortPart::Trail ||
                               value.Layer != result.Default.Layer || value.Order || value.Centre || value.Interaction;
                result.Masked |= value.Interaction != 0;
                if (!count++)
                {
                    firstPart = kind;
                    first     = value;
                }
                else
                {
                    auto& parts              = result.Components[id];
                    parts[size_t(firstPart)] = first;
                    parts[size_t(kind)]      = value;
                }
            };
            const auto part = [&](SortPart kind, const auto& pool) {
                if (pool.empty() || !pool.contains(handle))
                    return;
                const auto* renderer = &pool.get(handle);
                auto        value    = common;
                if (renderer->SortingLayer)
                    value.Layer = sortingRank(renderer->SortingLayer);
                if (renderer->SortingOrder)
                    value.Order = renderer->SortingOrder;
                using T = std::decay_t<decltype(*renderer)>;
                if constexpr (std::is_same_v<T, SpriteRendererComponent> || std::is_same_v<T, TilemapComponent> ||
                              std::is_same_v<T, TextComponent> || std::is_same_v<T, ParticleSystemComponent> ||
                              std::is_base_of_v<RibbonStyle, T>)
                    if (renderer->MaskInteraction)
                        value.Interaction = renderer->MaskInteraction;
                if constexpr (std::is_same_v<T, SpriteRendererComponent>)
                    value.Centre |= renderer->SortByCentre;
                recordPart(kind, value);
            };
            part(SortPart::Sprite, sprites);
            part(SortPart::Tile, tiles);
            part(SortPart::Mesh, meshes);
            part(SortPart::Mesh, editable);
            part(SortPart::Text, texts);
            part(SortPart::UI, panels);
            part(SortPart::Particle, effects);
            part(SortPart::Line, lines);
            part(SortPart::Trail, trails);
            if (explicitKey || first.Layer != result.Default.Layer || first.Order || groupRoot || first.Centre ||
                first.Interaction || t.SortingLayer)
            {
                if (result.Objects.empty())
                    result.Objects.reserve(objects.size_hint());
                result.Objects[id] = first;
            }
        }
        if (grouped)
            for (auto handle : objects)
            {
                Entity entity {handle, m_Scene};
                for (auto parent = entity; parent; parent = m_Scene->GetParent(parent))
                {
                    if (!parent.GetComponent<TransformComponent>().SortingGroup &&
                        !groups.contains(entt::entity(parent)))
                        continue;
                    const uint64_t id                                                                = parent.GetUUID();
                    result.Objects.try_emplace(entity.GetUUID(), result.Default).first->second.Group = id;
                    if (auto found = result.Components.find(entity.GetUUID()); found != result.Components.end())
                        for (auto& part : found->second)
                            part.Group = id;
                    auto [entry, inserted] = result.Paths.try_emplace(id);
                    if (inserted)
                    {
                        auto& path = entry->second;
                        for (auto root = parent; root; root = m_Scene->GetParent(root))
                        {
                            if (!root.GetComponent<TransformComponent>().SortingGroup &&
                                !groups.contains(entt::entity(root)))
                                continue;
                            const auto& group = result.Get(root.GetUUID());
                            const auto* external =
                                m_Scene->m_Registry.try_get<SortingGroupComponent>(entt::entity(root));
                            const auto& legacy = root.GetComponent<TransformComponent>();
                            path.push_back({sortingRank(external ? external->SortingLayer : legacy.SortingLayer),
                                            external ? external->SortingOrder : legacy.SortingOrder,
                                            result.Distance(group.Pivot - camera.Position),
                                            uint64_t(root.GetUUID())});
                        }
                        std::reverse(path.begin(), path.end());
                    }
                    break;
                }
            }
        return result;
    }

    uint32_t RenderWorld::LayersOf(UUID id) const
    {
        return m_Scene ? m_Scene->EffectiveRenderLayers(m_Scene->GetEntityByUUID(id)) : 1u;
    }

    std::vector<CameraPass> RenderWorld::Cameras() const
    {
        std::vector<CameraPass> passes;
        if (!m_Scene)
            return passes;
        auto primary = m_Scene->GetCameraEntity();
        for (auto handle : m_Scene->m_Registry.view<CameraComponent>())
        {
            Entity      entity {handle, m_Scene};
            const auto& settings = entity.GetComponent<CameraComponent>();
            if (!settings.Draw.value_or(entity == primary || settings.Output.IsValid()) ||
                !m_Scene->IsEntityActive(entity))
                continue;
            passes.push_back({entity.GetUUID(),
                              entity.GetComponent<TagComponent>().Tag,
                              settings,
                              m_Scene->GetWorldTransform(entity)});
        }
        std::sort(passes.begin(), passes.end(), [](const CameraPass& a, const CameraPass& b) {
            return a.Settings.Order == b.Settings.Order ? uint64_t(a.EntityID) < uint64_t(b.EntityID) :
                                                          a.Settings.Order < b.Settings.Order;
        });
        return passes;
    }

    std::unordered_set<UUID> RenderWorld::ResolveVisibility(RenderView& view) const
    {
        auto hidden = ResolveHiddenEntities(view.HiddenEntities);
        view.ShadowOnly.clear();
        if (!m_Scene)
            return hidden;
        auto camera = m_Scene->GetEntityByUUID(view.Scene.sceneCamera.SourceEntity);
        if (!view.OverrideCameraLayers && camera && camera.HasComponent<CameraComponent>())
            view.RenderLayers &= camera.GetComponent<CameraComponent>().RenderLayers;
        if (view.RenderLayers == UINT32_MAX && !view.ShowOnly)
            return hidden;

        const auto known = KansFileSystem::RenderLayers().Known();
        for (auto handle : m_Scene->m_Registry.view<TransformComponent, IDComponent>())
        {
            Entity     entity {handle, m_Scene};
            const auto id = entity.GetUUID();
            if (hidden.count(id))
                continue;
            if (view.ShowOnly && !view.ShowOnly->count(id))
            {
                hidden.insert(id);
                continue;
            }
            const auto mask = m_Scene->EffectiveRenderLayers(entity);
            if (const auto missing = mask & ~known)
            {
                if (Log::GetCoreLogger())
                    for (unsigned bit = 0; bit < 32; ++bit)
                        if (missing & ~ReportedLayers & (1u << bit))
                            CORE_WARN("Unknown render layer {} on object {}, drawing it", bit, uint64_t(id));
                ReportedLayers |= missing;
                continue;
            }
            if (!(mask & view.RenderLayers))
            {
                hidden.insert(id);
                if (entity.GetComponent<TransformComponent>().CastWhenHidden)
                    view.ShadowOnly.insert(id);
            }
        }
        return hidden;
    }

    std::unordered_set<UUID> RenderWorld::ResolveHiddenEntities(const std::unordered_set<UUID>& hidden) const
    {
        auto result = hidden;
        if (!m_Scene || hidden.empty())
            return result;
        std::vector<Entity> pending;
        for (UUID id : hidden)
            if (auto entity = m_Scene->GetEntityByUUID(id))
                pending.push_back(entity);
        std::unordered_set<UUID> visited;
        while (!pending.empty())
        {
            auto entity = pending.back();
            pending.pop_back();
            if (!visited.insert(entity.GetUUID()).second)
                continue;
            result.insert(entity.GetUUID());
            for (auto child : m_Scene->GetChildren(entity))
                pending.push_back(child);
        }
        return result;
    }
    std::vector<RenderWorld::DrawProxy> RenderWorld::CollectDraws(UUID                            subtree,
                                                                  const std::unordered_set<UUID>& hidden) const
    {
        std::vector<DrawProxy> result;
        for (const auto& draw : m_ProceduralDraws)
            if (!hidden.count(draw.EntityID) && !hidden.count(draw.InstanceRoot) &&
                (!subtree || MatchesSubtree(draw.EntityID, draw.InstanceRoot, subtree)))
                result.push_back(draw);
        if (!m_Scene)
            return result;
        for (const auto& [order, handle] : m_Order)
        {
            const auto& record = m_Records.at(handle);
            if (hidden.count(order.EntityID))
                continue;
            if (!subtree || order.EntityID == subtree ||
                std::find(record.Ancestors.begin(), record.Ancestors.end(), subtree) != record.Ancestors.end())
            {
                const auto first = result.size();
                result.insert(result.end(), record.Draws.begin(), record.Draws.end());
                auto root = m_Scene->GetEntityByUUID(order.Root ? order.Root : order.EntityID);
                if (root && root.HasComponent<MaterialParameterDriversComponent>())
                    for (size_t i = first; i < result.size(); ++i)
                    {
                        const auto& drivers = root.GetComponent<MaterialParameterDriversComponent>();
                        uint32_t    slot =
                            record.MeshSource ?
                                record.MeshSource->GetGeometry().Sections.at(result[i].Section).MaterialSlot :
                                0;
                        auto     found = drivers.SlotValues.find(slot);
                        result[i].Parameters = found == drivers.SlotValues.end() ? drivers.Values : found->second;
                    }
            }
        }
        return result;
    }
    void RenderWorld::AssetChanged(AssetID asset)
    {
        const auto found = m_MeshUsers.find(asset);
        if (found != m_MeshUsers.end())
            for (auto handle : found->second)
                if (m_Scene->m_Registry.valid(handle))
                    m_Scene->OnRenderComponentChanged(m_Scene->m_Registry, handle);
    }
    std::shared_ptr<TextLayoutCache> RenderWorld::GetTextLayout(Entity entity) const
    {
        auto& record = m_TextRecords[entt::entity(entity)];
        // Bounds updates can also ask for inactive text. Keep its last bounds without pinning glyphs.
        if (!m_Scene->IsEntityActive(entity))
            return record.Layout;
        const auto&          c      = entity.GetComponent<TextComponent>();
        Ref<const FontAsset> font;
        bool                 missing = c.Font.IsValid();
        if (missing && GetAssetManager())
        {
            auto status = GetAssetManager()->Request<FontAsset>(c.Font);
            if (status.IsReady())
            {
                font    = status.Asset;
                missing = false;
            }
            else if (status.State == AssetLoadState::Loading)
                missing = false;
        }
        // Saving can compute text bounds before logging starts. Keep the warning pending.
        if (missing && !record.WarnedMissing && Log::GetCoreLogger())
        {
            CORE_WARN("Text entity {}: missing font {}; using engine defaults",
                      uint64_t(entity.GetUUID()),
                      c.Font.ToString());
            record.WarnedMissing = true;
        }
        auto& fonts = FontSystem::Default();
        if (auto* assets = GetAssetManager())
            fonts.SetResolver([assets](AssetID id) -> Ref<const FontAsset> {
                auto status = assets->Request<FontAsset>(id);
                return status.IsReady() ? status.Asset : Ref<const FontAsset>();
            });
        struct ResetFontResolver
        {
            FontSystem& Fonts;
            ~ResetFontResolver() { Fonts.SetResolver({}); }
        } resetResolver {fonts};
        record.Layout->Update(c, font);
        return record.Layout;
    }
    std::vector<ViewTextDraw> RenderWorld::CollectTexts(const std::unordered_set<UUID>& hidden,
                                                        const RenderView*               view) const
    {
        std::vector<ViewTextDraw> result;
        if (!m_Scene)
            return result;
        for (auto handle : m_Scene->m_Registry.view<TextComponent, TransformComponent, IDComponent>())
        {
            Entity entity {handle, m_Scene};
            if (hidden.count(entity.GetUUID()) || !m_Scene->IsEntityActive(entity) ||
                (view && view->HidesPart(entity.GetUUID(), SortPart::Text)))
                continue;
            const auto& c      = entity.GetComponent<TextComponent>();
            auto        layout = GetTextLayout(entity);
            auto        world  = m_Scene->GetSpringBoneRenderTransform(entity);
            auto        root   = m_Scene->GetPrefabInstanceRoot(entity);
            result.push_back({c,
                              world,
                              entity.GetUUID(),
                              root ? root.GetUUID() : UUID(0),
                              layout,
                              TextWorldBounds(c, layout->LocalBounds(), world)});
        }
        std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) { return a.EntityID < b.EntityID; });
        return result;
    }
    std::shared_ptr<UIInstance> RenderWorld::GetUIInstance(Entity entity, bool world) const
    {
        auto assets = GetAssetManager();
        if (!assets || !entity ||
            (world ? !entity.HasComponent<UIWorldComponent>() : !entity.HasComponent<UIScreenComponent>()))
            return {};
        auto loadRequests = m_Scene->TrackLoadRequests();
        auto id = world ? entity.GetComponent<UIWorldComponent>().UI : entity.GetComponent<UIScreenComponent>().UI;
        if (!id.IsValid())
            return {};
        auto& r = m_UIRecords[{entt::entity(entity), world}];
        if (!r.Instance || r.ID != id)
        {
            r.ID       = id;
            r.Instance = std::make_shared<UIInstance>(id, [assets](AssetID id) -> Ref<const UIAsset> {
                auto s = assets->Request<UIAsset>(id);
                return s.IsReady() ? s.Asset : Ref<const UIAsset>();
            });
            if (!(world ? entity.GetComponent<UIWorldComponent>().Visible :
                          entity.GetComponent<UIScreenComponent>().Visible))
                r.Instance->SetSurfaceVisible(false);
            r.Instance->SetStyles([assets](AssetID id) -> Ref<const UIStyle> {
                auto s = assets->Request<UIStyle>(id);
                return s.IsReady() ? s.Asset : Ref<const UIStyle>();
            });
        }
        auto refreshed = r.Instance->Refresh();
        if (!r.Instance->Data() && std::holds_alternative<AssetError>(refreshed))
        {
            auto& missing = r.Instance->m_Unavailable;
            if (!missing.IsValid() || assets->Request<UIAsset>(missing).State == AssetLoadState::Failed)
            {
                missing = {};
                r.Instance->m_OpenWait.reset();
            }
        }
        return r.Instance;
    }
    std::vector<ViewUI> RenderWorld::CollectUIs(const RenderCamera&             camera,
                                                const std::unordered_set<UUID>& hidden) const
    {
        std::vector<ViewUI> result;
        if (!m_Scene)
            return result;
        for (auto it = m_UIRecords.begin(); it != m_UIRecords.end();)
            if (!m_Scene->m_Registry.valid(it->first.first) ||
                (it->first.second ? !m_Scene->m_Registry.all_of<UIWorldComponent>(it->first.first) :
                                    !m_Scene->m_Registry.all_of<UIScreenComponent>(it->first.first)))
                it = m_UIRecords.erase(it);
            else
                ++it;
        m_Scene->SyncScreens();
        auto surface = [&](Entity entity, bool world, AssetID id, bool visible) -> std::shared_ptr<UIInstance> {
            const auto key = std::make_pair(entt::entity(entity), world);
            if (!id.IsValid())
            {
                m_UIRecords.erase(key);
                return {};
            }
            // A camera mask affects only that view. A surface hidden for the
            // scene as a whole must suspend its input and opening animation.
            const bool excluded = hidden.count(entity.GetUUID()) != 0;
            if (excluded && camera.SourceEntity)
                return {};
            const bool inactive = excluded || !m_Scene->IsEntityActive(entity);
            if (inactive || !visible)
            {
                auto found = m_UIRecords.find(key);
                if (found == m_UIRecords.end())
                    return {};
                if (found->second.ID != id)
                {
                    m_UIRecords.erase(found);
                    return {};
                }
                if (inactive)
                {
                    found->second.Instance->SuspendSurface();
                    return {};
                }
            }
            auto instance = GetUIInstance(entity, world);
            if (!instance || !instance->SetSurfaceVisible(visible))
                return {};
            return instance;
        };
        for (auto handle : m_Scene->m_Registry.view<UIScreenComponent, IDComponent>())
        {
            Entity e {handle, m_Scene};
            auto&  c = e.GetComponent<UIScreenComponent>();
            auto   instance = surface(e, false, c.UI, c.Visible);
            if (instance)
                instance->SetSafeInsets(c.UseSafeArea ?
                                            PictureCanvas(m_Scene->GetUIViewport(), m_Scene->GetPicture()).SafeInsets :
                                            glm::vec4(0));
            int    rank     = m_Scene->UI().Rank(e.GetUUID());
            // SyncScreens has already returned input to the screen below the departing dialog.
            if (instance && instance->Closing() && c.Mode != UIScreenMode::Overlay)
                rank = int(m_Scene->UI().Stack().size()) + 1;
            if (instance && rank >= 0)
                result.push_back({instance, glm::mat4(1), true, true, true, c.SortOrder, e.GetUUID(), {}, rank});
        }
        for (auto handle : m_Scene->m_Registry.view<UIWorldComponent, TransformComponent, IDComponent>())
        {
            Entity e {handle, m_Scene};
            auto&  c = e.GetComponent<UIWorldComponent>();
            if (auto instance = surface(e, true, c.UI, c.Visible))
            {
                auto          ref = instance->Data() ? instance->Data()->ReferenceResolution : glm::vec2(1920, 1080);
                TextComponent style;
                style.Billboard = c.Billboard;
                auto transform =
                    TextWorldTransform(
                        style, m_Scene->GetSpringBoneRenderTransform(e), camera.Position, camera.viewMatrix) *
                    glm::translate(glm::mat4(1), glm::vec3(-c.WorldSize.x * .5f, c.WorldSize.y * .5f, 0)) *
                    glm::scale(glm::mat4(1), glm::vec3(c.WorldSize.x / ref.x, -c.WorldSize.y / ref.y, 1));
                Bounds bounds;
                bounds.Expand({0, 0, -.001f});
                bounds.Expand({ref.x, ref.y, .001f});
                result.push_back({instance,
                                  transform,
                                  false,
                                  c.AlwaysOnTop,
                                  c.DoubleSided,
                                  c.SortOrder,
                                  e.GetUUID(),
                                  bounds.Transformed(transform)});
            }
        }
        std::stable_sort(result.begin(), result.end(), [](auto& a, auto& b) {
            if (a.StackRank != b.StackRank)
                return a.StackRank < b.StackRank;
            return a.SortOrder != b.SortOrder ? a.SortOrder < b.SortOrder : a.EntityID < b.EntityID;
        });
        return result;
    }
    void RenderWorld::Synchronize(bool updatePrefabs)
    {
        KANS_PROFILE_SCOPE("Render world synchronization");
        if (!m_Scene)
            return;
        auto loadRequests = m_Scene->TrackLoadRequests();
        if (updatePrefabs)
            m_Scene->UpdatePrefabs();
        for (auto it = m_TextRecords.begin(); it != m_TextRecords.end();)
            if (!m_Scene->m_Registry.valid(it->first) || !m_Scene->m_Registry.all_of<TextComponent>(it->first))
                it = m_TextRecords.erase(it);
            else
                ++it;
        for (auto handle : m_Scene->m_Registry.view<TextComponent>())
        {
            auto previous = m_TextRecords.find(handle);
            auto revision = previous == m_TextRecords.end() ? 0 : previous->second.Layout->Revision();
            auto layout   = GetTextLayout({handle, m_Scene});
            if (layout->Revision() != revision)
                m_Scene->DirtyBounds({handle, m_Scene});
        }
        m_Scene->UpdateBounds();
        m_Scene->UpdateMaterialParameterDrivers();
        m_Stats           = m_PendingStats;
        m_PendingStats    = {};
        using SpriteGroup = decltype(m_Scene->m_Registry.group<TransformComponent>(entt::get<SpriteRendererComponent>));
        // Create the legacy owning group lazily at the first sprite extraction.
        const auto sprites = [&] {
            if (!m_Dirty.empty() &&
                (!m_SpriteOrder.empty() || !m_Scene->m_Registry.view<SpriteRendererComponent>().empty()))
                return m_Scene->m_Registry.group<TransformComponent>(entt::get<SpriteRendererComponent>);
            return SpriteGroup {};
        }();
        m_SpritePositions.clear();
        // Restored prefab parts can have new handles and the same sort keys. Remove all
        // dirty mesh entries before inserting any replacements with those keys.
        for (auto handle : m_Dirty)
            if (auto old = m_Records.find(handle); old != m_Records.end() && old->second.Mesh)
                m_Order.erase(old->second.Sort);
        for (auto handle : m_Dirty)
        {
            ++m_Stats.EntitiesVisited;
            auto         old      = m_Records.find(handle);
            const size_t oldCount = old == m_Records.end() ? 0 : old->second.Draws.size();
            const bool   valid    = m_Scene->m_Registry.valid(handle) &&
                                    m_Scene->m_Registry.all_of<TransformComponent, IDComponent>(handle);
            Record       next;
            if (valid)
                next = ExtractEntity({handle, m_Scene});
            const bool renderable =
                next.Mesh || next.Point || next.Spot || next.Area || next.Directional || next.Sprite;
            const size_t nextCount  = next.Draws.size();
            auto         countProxy = [&](bool before, bool after) {
                m_Stats.Created += !before && after;
                m_Stats.Updated += before && after;
                m_Stats.Removed += before && !after;
            };
            countProxy(old != m_Records.end() && old->second.Point.has_value(), next.Point.has_value());
            countProxy(old != m_Records.end() && old->second.Spot.has_value(), next.Spot.has_value());
            countProxy(old != m_Records.end() && old->second.Area.has_value(), next.Area.has_value());
            countProxy(old != m_Records.end() && old->second.Directional.has_value(), next.Directional.has_value());
            countProxy(old != m_Records.end() && old->second.Sprite.has_value(), next.Sprite.has_value());
            // Section identity survives material/transform/mesh-data changes.
            size_t before = 0, after = 0;
            while (before < oldCount || after < nextCount)
            {
                if (before < oldCount && after < nextCount &&
                    old->second.Draws[before].Section == next.Draws[after].Section)
                {
                    ++m_Stats.Updated;
                    ++before;
                    ++after;
                }
                else if (after == nextCount ||
                         (before < oldCount && old->second.Draws[before].Section < next.Draws[after].Section))
                {
                    ++m_Stats.Removed;
                    ++before;
                }
                else
                {
                    ++m_Stats.Created;
                    ++after;
                }
            }
            const auto oldSpriteIndex = old != m_Records.end() ? old->second.SpriteIndex : SIZE_MAX;
            if (next.Sprite || (valid && m_Scene->m_Registry.all_of<SpriteRendererComponent>(handle)))
                next.SpriteIndex = sprites.storage<TransformComponent>().index(handle);
            if (next.Sprite && old != m_Records.end())
            {
                next.DisplayedSprite = old->second.DisplayedSprite;
                next.ShadowFits      = std::move(old->second.ShadowFits);
            }
            if (oldSpriteIndex != next.SpriteIndex ||
                (old != m_Records.end() && bool(old->second.Sprite) != bool(next.Sprite)))
            {
                if (oldSpriteIndex != SIZE_MAX)
                    m_SpritePositions.push_back(oldSpriteIndex);
                if (next.SpriteIndex != SIZE_MAX)
                    m_SpritePositions.push_back(next.SpriteIndex);
            }
            if (old != m_Records.end())
            {
                if (old->second.Mesh)
                {
                    auto users = m_MeshUsers.find(old->second.Mesh->Mesh.Mesh);
                    if (users != m_MeshUsers.end())
                    {
                        users->second.erase(handle);
                        if (users->second.empty())
                            m_MeshUsers.erase(users);
                    }
                }
                m_Records.erase(old);
                m_Lights.erase(handle);
            }
            if (renderable)
            {
                if (next.Mesh)
                {
                    m_Order.emplace(next.Sort, handle);
                    m_MeshUsers[next.Mesh->Mesh.Mesh].insert(handle);
                }
                if (next.Point || next.Spot || next.Area || next.Directional)
                    m_Lights.insert(handle);
                const auto& inserted = m_Records.emplace(handle, std::move(next)).first->second;
                // Rehash preserves record addresses. Refresh replacements even when the group index stayed put.
                if (inserted.Sprite && inserted.SpriteIndex == oldSpriteIndex)
                    m_SpriteOrder[inserted.SpriteIndex] = {handle, &inserted};
            }
        }
        // Only retain meshes with external inputs. No scene-wide scan on clean frames.
        for (auto it = m_Dirty.begin(); it != m_Dirty.end();)
        {
            auto found = m_Records.find(*it);
            if (found != m_Records.end() && found->second.Mesh)
            {
                const auto& stack = found->second.Mesh->Mesh.Deformation.Stack;
                if (found->second.Mesh->Mesh.Deformation.BlendTexture ||
                    std::any_of(stack.begin(), stack.end(), [](const auto& d) {
                        return d.Enabled && d.Weight > 0 &&
                               (d.Entity || d.MaskTexture || !d.Driver.empty() || d.Type == DeformerType::Custom);
                    }))
                {
                    ++it;
                    ++m_ChangeCount;
                    continue;
                }
            }
            it = m_Dirty.erase(it);
        }
        // A group insertion/removal swaps only the affected packed positions.
        // Preserve its reverse-packed execution order without scanning all sprites.
        std::sort(m_SpritePositions.begin(), m_SpritePositions.end());
        m_SpritePositions.erase(std::unique(m_SpritePositions.begin(), m_SpritePositions.end()),
                                m_SpritePositions.end());
        m_SpriteReplacements.clear();
        for (auto index : m_SpritePositions)
        {
            if (index < sprites.size())
            {
                const auto handle = sprites.rbegin()[index];
                auto       found  = m_Records.find(handle);
                if (found != m_Records.end() && found->second.Sprite)
                {
                    auto& record = found->second;
                    m_SpriteOrder.erase(record.SpriteIndex);
                    record.SpriteIndex = index;
                    m_SpriteReplacements.emplace_back(index, handle);
                    ++m_Stats.SpriteOrderVisits;
                }
            }
            m_SpriteOrder.erase(index);
        }
        for (auto [index, handle] : m_SpriteReplacements)
            m_SpriteOrder[index] = {handle, &m_Records.at(handle)};
        if (m_Validate)
            Validate();
    }
    bool RenderWorld::HasAuthoredSpotBeams() const
    {
        // Include inactive entities that a timeline can enable after loading.
        if (m_Scene)
            for (auto handle : m_Scene->m_Registry.view<SpotLightComponent>())
                if (m_Scene->m_Registry.get<SpotLightComponent>(handle).Beam.Enabled)
                    return true;
        return false;
    }

    void RenderWorld::CollectLights(SceneInfo& info, const std::unordered_set<UUID>& hidden) const
    {
        if (!m_Scene)
        {
            info.dirLight            = m_ProceduralDirectional.value_or(DirLight {});
            info.HasDirectionalLight = m_ProceduralDirectional.has_value();
            info.pointLights         = m_ProceduralPointLights;
            info.spotLights          = m_ProceduralSpotLights;
            info.areaLights          = m_ProceduralAreaLights;
            std::stable_sort(info.areaLights.begin(), info.areaLights.end(), [&](const auto& a, const auto& b) {
                auto distance = [&](const auto& light) {
                    auto  d  = light.Position - info.sceneCamera.Position;
                    float d2 = glm::dot(d, d);
                    return std::isfinite(d2) ? d2 : std::numeric_limits<float>::max();
                };
                float da = distance(a), db = distance(b);
                return da != db ? da < db : uint64_t(a.EntityID) < uint64_t(b.EntityID);
            });
            if (info.areaLights.size() > EngineAreaLightLimit)
                info.areaLights.resize(EngineAreaLightLimit);
            info.pointLight          = info.pointLights.empty() ? PointLight {} : info.pointLights.front();
            return;
        }
        info.dirLight   = {};
        info.pointLight = {};
        info.pointLights.clear();
        info.spotLights.clear();
        info.areaLights.clear();
        info.HasDirectionalLight = false;
        uint64_t directionalID   = UINT64_MAX;
        struct Candidate
        {
            PointLight Light;
            float      Distance;
            uint64_t   ID;
        };
        std::vector<Candidate> candidates;
        struct SpotCandidate
        {
            SpotLight Light;
            float     Distance;
            uint64_t  ID;
        };
        std::vector<SpotCandidate> spots;
        struct AreaCandidate
        {
            AreaLight Light;
            float     Distance;
            uint64_t  ID;
        };
        std::vector<AreaCandidate> areas;
        for (auto handle : m_Lights)
        {
            const auto& record = m_Records.at(handle);
            if (hidden.count(record.Sort.EntityID))
                continue;
            const auto  id     = uint64_t(record.Sort.EntityID);
            if (record.Directional && (!info.HasDirectionalLight || id < directionalID))
            {
                info.dirLight            = *record.Directional;
                info.HasDirectionalLight = true;
                directionalID            = id;
            }
            if (record.Area)
            {
                auto  delta = record.Area->Position - info.sceneCamera.Position;
                float d     = glm::dot(delta, delta);
                areas.push_back({*record.Area, std::isfinite(d) ? d : std::numeric_limits<float>::max(), id});
            }
            if (record.Spot)
            {
                auto  delta = record.Spot->Position - info.sceneCamera.Position;
                float d     = glm::dot(delta, delta);
                spots.push_back({*record.Spot, std::isfinite(d) ? d : std::numeric_limits<float>::max(), id});
            }
            if (record.Point)
            {
                const auto  delta    = record.Point->Position - info.sceneCamera.Position;
                const float distance = glm::dot(delta, delta);
                candidates.push_back(
                    {*record.Point, std::isfinite(distance) ? distance : std::numeric_limits<float>::max(), id});
            }
        }
        std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
            return a.Distance != b.Distance ? a.Distance < b.Distance : a.ID < b.ID;
        });
        for (size_t i = 0; i < std::min(candidates.size(), size_t(EnginePointLightLimit)); ++i)
            info.pointLights.push_back(candidates[i].Light);
        std::sort(spots.begin(), spots.end(), [](const auto& a, const auto& b) {
            return a.Distance != b.Distance ? a.Distance < b.Distance : a.ID < b.ID;
        });
        for (size_t i = 0; i < std::min(spots.size(), size_t(EngineSpotLightLimit)); ++i)
            info.spotLights.push_back(spots[i].Light);
        std::sort(areas.begin(), areas.end(), [](const auto& a, const auto& b) {
            return a.Distance != b.Distance ? a.Distance < b.Distance : a.ID < b.ID;
        });
        for (size_t i = 0; i < std::min(areas.size(), size_t(EngineAreaLightLimit)); ++i)
            info.areaLights.push_back(areas[i].Light);
        if (!info.pointLights.empty())
            info.pointLight = info.pointLights.front();
        // The editor can supply a preview sun without creating a scene entity.
        // A directional light authored in the scene always takes precedence.
        if (!info.HasDirectionalLight && m_ProceduralDirectional)
        {
            info.dirLight = *m_ProceduralDirectional;
            info.HasDirectionalLight = true;
        }
        // Simulation may precede light collection, in which case it uses the previous frame's light.
        // Reuse this renderer selection; VFX ticks never query the scene for lights.
        CacheVfxLight(info);
    }
    void RenderWorld::CacheVfxLight(const SceneInfo& info) const
    {
        if (!m_Scene)
            return;
        const float length = glm::length(info.dirLight.Dirction);
        m_Scene->GetVfxWorld().MainLightDirection =
            info.HasDirectionalLight && length > 1e-6f ? glm::vec4(-info.dirLight.Dirction / length, 1) : glm::vec4(0);
    }
    void RenderWorld::Extract(RenderView& output, const RenderResource& settings) const
    {
        Extract(output, settings, ResolveVisibility(output));
    }
    void RenderWorld::Extract(RenderView&                     output,
                              const RenderResource&           settings,
                              const std::unordered_set<UUID>& hidden) const
    {
        if (m_Scene)
            output.Scene.PostProcess = m_Scene->GetPostProcessSettings();
        output.MaterialParameters = m_Scene ? m_Scene->CaptureMaterialParameters() : nullptr;
        output.ResolvedFocusDistance.reset();
        if (m_Scene)
            output.ResolvedFocusDistance = output.GetPostProcessSettings().DepthOfField.ResolveFocusDistance(
                *m_Scene, output.Scene.sceneCamera.viewMatrix);
        output.HiddenHierarchy = hidden;
        CollectLights(output.Scene, hidden);
        auto restricted    = [](const auto& light) { return light.RenderLayers != UINT32_MAX; };
        auto any           = [&](const auto& lights) { return std::any_of(lights.begin(), lights.end(), restricted); };
        output.LayerLights = restricted(output.Scene.dirLight) || any(output.Scene.pointLights) ||
                             any(output.Scene.spotLights) || any(output.Scene.areaLights);
        if (output.LayerLights)
            output.CacheStaticShadows = false;
        if (output.LayerLights || output.LayerColours || !output.ShadowOnly.empty())
            output.BatchStaticMeshes = false;
        if (m_Scene)
        {
            output.ParticleReceivers.clear();
            for (auto handle : m_Scene->m_Registry.view<ParticleSystemComponent, IDComponent>())
            {
                Entity entity {handle, m_Scene};
                auto   mode = entity.GetComponent<ParticleSystemComponent>().Lighting;
                if (mode != SpriteLighting::Material && !hidden.count(entity.GetUUID()) &&
                    m_Scene->IsEntityActive(entity))
                    output.ParticleReceivers[entity.GetUUID()] = {mode};
            }
            output.Lights2D.clear();
            output.Casters2D.clear();
            auto collectPlane = [&](auto* type, auto& items) {
                using T = std::remove_pointer_t<decltype(type)>;
                for (auto handle : m_Scene->m_Registry.view<T, TransformComponent, IDComponent>())
                {
                    Entity entity {handle, m_Scene};
                    if (m_Scene->IsEntityActive(entity) && !hidden.count(entity.GetUUID()))
                        items.push_back(
                            {entity.GetUUID(), m_Scene->GetWorldTransform(entity), entity.GetComponent<T>()});
                }
            };
            collectPlane(static_cast<Light2DComponent*>(nullptr), output.Lights2D);
            if (!output.Lights2D.empty())
            {
                collectPlane(static_cast<ShadowCaster2DComponent*>(nullptr), output.Casters2D);
                for (auto& source : output.Lights2D)
                {
                    auto rank = [&](uint32_t id) {
                        return uint32_t(ResolveSortingLayer(KansFileSystem::Sorting(), id, ReportedSortingLayers));
                    };
                    for (auto& layer : source.Light.Layers)
                        layer = rank(layer);
                    for (auto& layer : source.Light.ShadowLayers)
                        layer = rank(layer);
                    source.Light.GlowLayer = rank(source.Light.GlowLayer);
                }
            }
            std::vector<ViewFogVolume> volumes;
            for (auto handle : m_Scene->m_Registry.view<FogVolumeComponent, TransformComponent, IDComponent>())
            {
                Entity entity {handle, m_Scene};
                if (m_Scene->IsEntityActive(entity) && !hidden.count(entity.GetUUID()))
                    volumes.push_back({entity.GetUUID(),
                                       m_Scene->GetWorldTransform(entity),
                                       entity.GetComponent<FogVolumeComponent>()});
            }
            output.FogVolumes = SelectFogVolumes(std::move(volumes), output.Scene.sceneCamera.Position);
            output.FogWind.clear();
            // Existing scenes do not gather/copy physics fields until a fog setting opts into wind.
            const auto fog =
                output.UseWorldEnvironment ? (Environment ? Environment->Fog : FogSettings {}) : output.Environment.Fog;
            if (fog.Enabled &&
                (fog.FollowWind || std::any_of(output.FogVolumes.begin(), output.FogVolumes.end(), [](const auto& v) {
                     return v.Medium.FollowWind;
                 })))
            {
                ForceFieldSet fields;
                m_Scene->GatherForceFields(fields);
                output.FogWind = fields.GetRecords();
            }
        }
        else
            output.FogVolumes = SelectFogVolumes(std::move(output.FogVolumes), output.Scene.sceneCamera.Position);
        output.Texts = CollectTexts(hidden, &output);
        output.Draws.clear();
        output.Meshes.clear();
        output.UnresolvedMeshes.clear();
        output.Geometry.clear();
        output.Sprites.clear();
        output.SpriteMasks.clear();
        output.Grids.clear();
        output.ImmediateOrder.clear();
        const auto showMask = [](auto& preview) {
            static const auto maskParameters =
                CreateRef<const InstanceMaterialParameters>(InstanceMaterialParameters {
                    {"VertexColorStrength", {1, 0, 0, 0}, true, true}, {"BaseColor", {1, 1, 1, 1}, true, true}});
            preview.ViewMode   = SceneViewMode::BaseColor;
            preview.Material   = {};
            preview.Parameters = maskParameters;
        };
        for (const auto& proxy : m_ProceduralDraws)
            if (!hidden.count(proxy.EntityID) && !hidden.count(proxy.InstanceRoot) &&
                !output.HidesPart(proxy.EntityID, SortPart::Mesh))
            {
                output.Draws.push_back({proxy.Mesh,
                                        proxy.Transform,
                                        proxy.Material,
                                        output.DebugMode,
                                        ModelStencilMode::Disabled,
                                        proxy.LocalBounds,
                                        {},
                                        false,
                                        proxy.Section,
                                        proxy.EntityID,
                                        proxy.InstanceRoot,
                                        proxy.WorldBounds,
                                        true,
                                        proxy.CastShadows,
                                        proxy.ReceiveShadows,
                                        proxy.SkinPose,
                                        proxy.Parameters,
                                        proxy.RenderCustomDepth,
                                        proxy.CustomStencil,
                                        proxy.RenderMobility});
                output.Draws.back().CullScreenSize = proxy.CullScreenSize;
                if (proxy.Mesh.Stream && proxy.Mesh.Stream->Post && proxy.Mesh.Stream->Post->Preview >= 0)
                    showMask(output.Draws.back());
            }
        const auto& state = settings.Piplinestate;
        for (const auto& [order, handle] : m_Order)
        {
            if (hidden.count(order.EntityID) || output.HidesPart(order.EntityID, SortPart::Mesh))
                continue;
            const auto& record     = m_Records.at(handle);
            auto        submission = *record.Mesh;
            submission.Stencil = state.EnableStencil ? ModelStencilMode::WriteReference : ModelStencilMode::Disabled;
            output.Meshes.push_back(submission);
            if (!record.MeshSource && record.Key.Asset.IsValid())
                output.UnresolvedMeshes.insert(record.Key.Asset);
            const auto root =
                submission.InstanceRoot ? m_Scene->GetEntityByUUID(submission.InstanceRoot) : Entity {handle, m_Scene};
            const uint64_t identity = (uint64_t(uint32_t(handle)) + 1) |
                                      ((submission.InstanceRoot && root ? uint64_t(uint32_t(root)) + 1 : 0) << 32);
            for (const auto& proxy : record.Draws)
            {
                output.Draws.push_back({proxy.Mesh,
                                        proxy.Transform,
                                        proxy.Material,
                                        output.DebugMode,
                                        submission.Stencil,
                                        proxy.LocalBounds,
                                        {},
                                        false,
                                        proxy.Section,
                                        proxy.EntityID,
                                        proxy.InstanceRoot,
                                        proxy.WorldBounds,
                                        true,
                                        proxy.CastShadows,
                                        proxy.ReceiveShadows,
                                        proxy.SkinPose,
                                        proxy.Parameters,
                                        proxy.RenderCustomDepth,
                                        proxy.CustomStencil,
                                        proxy.RenderMobility});
                output.Draws.back().HistoryIdentity = identity;
                output.Draws.back().CullScreenSize  = proxy.CullScreenSize;
            }
            if (root && root.HasComponent<MaterialParameterDriversComponent>())
                for (size_t i = output.Draws.size() - record.Draws.size(); i < output.Draws.size(); ++i)
                {
                    const auto& drivers = root.GetComponent<MaterialParameterDriversComponent>();
                    uint32_t    slot =
                        record.MeshSource ?
                            record.MeshSource->GetGeometry().Sections.at(output.Draws[i].Section).MaterialSlot :
                            0;
                    auto     found             = drivers.SlotValues.find(slot);
                    output.Draws[i].Parameters = found == drivers.SlotValues.end() ? drivers.Values : found->second;
                }
            if (submission.Mesh.PreviewMask >= 0)
                for (size_t i = output.Draws.size() - record.Draws.size(); i < output.Draws.size(); ++i)
                    showMask(output.Draws[i]);
            const auto& mesh = submission.Mesh;
            if (std::any_of(
                    record.Draws.begin(), record.Draws.end(), [](const auto& draw) { return bool(draw.Mesh.Stream); }))
            {
                for (const auto& proxy : record.Draws)
                {
                    if (state.EnableStencil)
                        output.Geometry.push_back({proxy.Transform * glm::scale(glm::mat4(1), glm::vec3(1.007f)),
                                                   "StencilShader",
                                                   ModelGeometryMode::StencilOutline,
                                                   proxy.Mesh,
                                                   proxy.Section,
                                                   submission.EntityID,
                                                   proxy.SkinPose});
                    if (state.EnableOutline)
                        output.Geometry.push_back({proxy.Transform,
                                                   "OutLineShader",
                                                   ModelGeometryMode::BackFaces,
                                                   proxy.Mesh,
                                                   proxy.Section,
                                                   submission.EntityID,
                                                   proxy.SkinPose});
                    if (state.EnableDebugNormal)
                        output.Geometry.push_back({proxy.Transform,
                                                   "DebugNormalShader",
                                                   ModelGeometryMode::Default,
                                                   proxy.Mesh,
                                                   proxy.Section,
                                                   submission.EntityID,
                                                   proxy.SkinPose});
                }
            }
            else
            {
                if (state.EnableStencil)
                    output.Geometry.push_back(
                        {record.OutlineTransform,
                         "StencilShader",
                         ModelGeometryMode::StencilOutline,
                         record.Key,
                         mesh.Section,
                         submission.EntityID,
                         record.Draws.empty() ? Ref<const SkinningPose>() : record.Draws.front().SkinPose});
                if (state.EnableOutline)
                    output.Geometry.push_back(
                        {submission.Transform,
                         "OutLineShader",
                         ModelGeometryMode::BackFaces,
                         record.Key,
                         mesh.Section,
                         submission.EntityID,
                         record.Draws.empty() ? Ref<const SkinningPose>() : record.Draws.front().SkinPose});
                if (state.EnableDebugNormal)
                    output.Geometry.push_back(
                        {submission.Transform,
                         "DebugNormalShader",
                         ModelGeometryMode::Default,
                         record.Key,
                         mesh.Section,
                         submission.EntityID,
                         record.Draws.empty() ? Ref<const SkinningPose>() : record.Draws.front().SkinPose});
            }
        }
        // Phase 3 groups shell kinds across parts sharing the same submission order.
        std::unordered_map<UUID, uint64_t> submissions;
        for (const auto& [order, handle] : m_Order)
            submissions[order.EntityID] = order.Submission;
        std::stable_sort(output.Geometry.begin(), output.Geometry.end(), [&](const auto& a, const auto& b) {
            const auto ao = submissions.at(a.EntityID), bo = submissions.at(b.EntityID);
            if (ao != bo)
                return ao > bo;
            auto rank = [](const auto& d) {
                return d.Mode == ModelGeometryMode::StencilOutline ? 0 : d.Mode == ModelGeometryMode::BackFaces ? 1 : 2;
            };
            return rank(a) < rank(b);
        });
        CollectRibbons(output, hidden);
        for (auto& ribbon : output.Ribbons)
            if (!ribbon.Particle)
                output.Draws.push_back(std::move(ribbon.Draw));
        CollectSprites(
            output.Sprites, hidden, output.Assets.get(), false, &output.ShadowOnly, &output.SpriteMasks, &output);
        // Sprite collection decides whether an animation can switch to its next picture this frame.
        if (m_Scene)
            for (auto& caster : output.Casters2D)
                if (caster.Caster.Shape == ShadowShape2D::Colliders)
                {
                    auto              entity = m_Scene->GetEntityByUUID(caster.Owner);
                    auto              record = m_Records.find(entt::entity(entity));
                    Ref<SpriteFits2D> transient;
                    auto&             fits = record == m_Records.end() ? transient : record->second.ShadowFits;
                    auto* displayed        = record == m_Records.end() ? nullptr : record->second.DisplayedSprite.get();
                    CollectColliderEdges(*m_Scene, output, caster, entity, GetAssetManager(), displayed, fits);
                }
        if (!output.Sprites.empty())
            output.ImmediateOrder.push_back({ViewImmediateKind::Sprites, 0});
        if (state.EnableGridShader)
        {
            output.Grids.push_back({});
        }
    }
    Ref<const SpriteAsset> RenderWorld::DisplayedSprite(entt::entity entity) const
    {
        auto found = m_Records.find(entity);
        return found == m_Records.end() ? nullptr : found->second.DisplayedSprite;
    }

#include "Kans3D/Tiles/TileDrawing.inl"
    void RenderWorld::CollectSprites(std::vector<ViewSprite>&        output,
                                     const std::unordered_set<UUID>& hidden,
                                     RenderAssetCache*               cache,
                                     bool                            materialDrop,
                                     const std::unordered_set<UUID>* shadowOnly,
                                     std::vector<ViewSpriteMask>*    masks,
                                     const RenderView*               view) const
    {
        if (!m_Scene)
            return;
        auto* assets = GetAssetManager();
        ++m_SpriteCollections;
        output.reserve(output.size() + m_SpriteOrder.size());
        if (assets)
            for (auto handle : m_Scene->m_Registry.view<TilemapComponent>())
            {
                Entity entity {handle, m_Scene};
                if (m_Scene->IsEntityActive(entity) && !hidden.count(entity.GetUUID()) &&
                    (!view || !view->HidesPart(entity.GetUUID(), SortPart::Tile)))
                    CollectTiles(*m_Scene, entity, *assets, view, output);
            }
        // Parts of different figures often use the same sprite and atlas.
        // Hold these requests only for this collection. Display and fallback
        // state still belong to the individual animator.
        std::unordered_map<AssetID, AssetLoadStatus<SpriteAsset>>  pictures;
        std::unordered_map<AssetID, AssetLoadStatus<TextureAsset>> textures;
        const auto collect = [&](const Record& record, entt::entity handle, const SpriteRendererComponent& component) {
            if (view && view->HidesPart(record.Sort.EntityID, SortPart::Sprite))
                return;
            const bool  excluded  = hidden.count(record.Sort.EntityID);
            if (excluded && (!shadowOnly || !shadowOnly->count(record.Sort.EntityID) ||
                             !component.Material.IsValid() || !component.CastShadows))
                return;
            if (component.SpriteMask && (!masks || excluded))
                return;
            auto& draw = component.SpriteMask ? masks->emplace_back().Sprite : output.emplace_back();
            draw       = *record.Sprite;
            if (component.SpriteMask)
            {
                auto& mask     = masks->back();
                mask.Threshold = component.MaskThreshold;
                if (component.LimitMask)
                {
                    const auto& settings = KansFileSystem::Sorting();
                    mask.First           = ResolveSortingLayer(settings, component.MaskFrom, ReportedSortingLayers);
                    mask.Last            = ResolveSortingLayer(settings, component.MaskTo, ReportedSortingLayers);
                    if (mask.First > mask.Last)
                        std::swap(mask.First, mask.Last);
                }
            }
            draw.LayerOwner = record.Sort.EntityID;
            if (component.PivotOffset != glm::vec3(0))
            {
                draw.EntityTransform = draw.Transform;
                draw.Transform       = component.PictureTransform(draw.Transform);
            }
            draw.Lighting          = component.Lighting;
            draw.PixelSnap         = component.PixelSnap;
            draw.RenderCustomDepth = component.RenderCustomDepth;
            draw.CustomStencil     = component.CustomStencil;
            const auto* animator =
                component.SpriteMask ? nullptr : m_Scene->m_Registry.try_get<SpriteAnimatorComponent>(handle);
            const auto  id        = animator ? animator->Current(component.Sprite) : component.Sprite;
            draw.Material         = component.Material;
            draw.Facing           = component.Facing;
            draw.Facing.ShadowOnly |= excluded;
            // Match mesh submission: an active instance-root table owns the slot.
            // An empty table after clearing falls back to the child's own drivers.
            auto parameters = [&](entt::entity handle) -> Ref<const InstanceMaterialParameters> {
                if (const auto* drivers = m_Scene->m_Registry.try_get<MaterialParameterDriversComponent>(handle))
                {
                    const auto slot   = drivers->SlotValues.find(0);
                    auto       values = slot == drivers->SlotValues.end() ? drivers->Values : slot->second;
                    if (values && !values->empty())
                        return values;
                }
                return {};
            };
            if (draw.InstanceRoot)
                if (auto root = m_Scene->GetEntityByUUID(draw.InstanceRoot))
                    draw.Parameters = parameters(entt::entity(root));
            if (!draw.Parameters)
                draw.Parameters = parameters(handle);
            draw.CastShadows      = component.CastShadows;
            draw.ReceiveShadows   = component.ReceiveShadows;
            auto&      displayed = record.DisplayedSprite;
            if (!id.IsValid())
            {
                displayed.reset();
                if (!component.Material.IsValid() && !(materialDrop && component.Texture.IsValid()))
                    draw.EntityID = UUID::None; // Texture-only renderers keep their original picking behaviour.
            }
            else if (assets)
            {
                auto failed = [&] {
                    if (id.IsRuntime() || (displayed && displayed->Texture.IsRuntime()))
                    {
                        displayed.reset();
                        if (auto status = assets->Preload(id);
                            status.Error && Log::GetCoreLogger() && (!animator || animator->WarnedSprite != id))
                            CORE_WARN("{}", status.Error->Message);
                    }
                    if (!animator ||
                        (!animator->TimelineSprite.IsValid() && !(animator->Player && animator->Player->Clip)))
                    {
                        displayed.reset();
                        return;
                    }
                    if (animator->WarnedSprite != id && Log::GetCoreLogger())
                    {
                        bool timeline = animator->TimelineSprite.IsValid();
                        CORE_WARN("Missing sprite or texture {} in {} frame {}",
                                  id.ToString(),
                                  timeline ? animator->TimelineMovement : animator->Player->Clip->Name,
                                  1 + (timeline ? animator->TimelineFrame : animator->Player->Frame));
                        animator->WarnedSprite = id;
                    }
                };
                auto [picture, fresh] = pictures.try_emplace(id);
                if (fresh)
                    picture->second = assets->Request<SpriteAsset>(id);
                const auto& sprite = picture->second;
                if (sprite.IsReady())
                {
                    auto [sheet, added] = textures.try_emplace(sprite.Asset->Texture);
                    if (added)
                        sheet->second = assets->Request<TextureAsset>(sprite.Asset->Texture);
                    const auto& texture = sheet->second;
                    if (texture.IsReady())
                    {
                        // A CPU preload can finish several frames before the first sampleable mip.
                        if (cache && displayed != sprite.Asset && !cache->GetTexture(sprite.Asset->Texture))
                            draw.Pending = true;
                        else
                            displayed = sprite.Asset;
                    }
                    else if (texture.State == AssetLoadState::Loading)
                        draw.Pending = true;
                    else
                        failed();
                }
                else if (sprite.State == AssetLoadState::Loading)
                    draw.Pending = true;
                else
                    failed();
                if (displayed)
                {
                    auto size = displayed->Size();
                    if (component.DrawMode != SpriteDrawMode::Simple)
                    {
                        const bool tiled  = component.DrawMode == SpriteDrawMode::Tiled;
                        const auto border = tiled ? glm::vec4(0) : displayed->Region.Border / displayed->PixelsPerUnit;
                        draw.Layout       = std::make_shared<SpriteLayout>(
                            SpriteLayout {component.Size, size, border, tiled || component.Repeat});
                        size = component.Size;
                    }
                    draw.EntityTransform = record.Sprite->Transform;
                    if (displayed->Geometry && !draw.Layout)
                        draw.Deformation = BindSprite(*m_Scene, Entity(handle, m_Scene), *displayed);
                    if (draw.Deformation)
                    {
                        draw.Transform = SpriteRigTransform(draw.Transform, draw.FlipX, draw.FlipY);
                        draw.FlipX = draw.FlipY = false;
                    }
                    else
                        draw.Transform = displayed->Transform(draw.Transform, draw.FlipX, draw.FlipY, size);
                    draw.TextureAsset = displayed->Texture;
                    draw.Maps            = displayed->Maps;
                    draw.UVRect       = displayed->UV();
                    draw.TilingFactor = 1;
                }
                else if (!draw.Pending || !draw.TextureAsset.IsValid())
                    draw.Color.a = 0;
            }
            else
                draw.Color.a = 0;

            // An unavailable picture is distinct from a deliberate white quad or zero
            // tint. Omit it before any colour, shadow or picking lists are built.
            const bool unavailable = id.IsValid() && (!assets || !displayed);
            if (unavailable && component.SpriteMask)
                masks->pop_back();
            else if (unavailable && (component.Material.IsValid() || (id.IsRuntime() && !draw.Pending)))
                output.pop_back();
        };
        const auto& sprites = m_Scene->m_Registry.storage<SpriteRendererComponent>();
        for (auto it = m_SpriteOrder.rbegin(); it != m_SpriteOrder.rend(); ++it)
            collect(*it->second.Proxy, it->second.Handle, sprites.get(it->second.Handle));

        if (masks)
            for (auto handle : m_Scene->m_Registry.view<SpriteMaskComponent>())
            {
                Entity entity {handle, m_Scene};
                if (!m_Scene->IsEntityActive(entity))
                    continue;
                const auto& mask = entity.GetComponent<SpriteMaskComponent>();
                Record      record {};
                record.Sort.EntityID = entity.GetUUID();
                auto& sprite         = record.Sprite.emplace();
                sprite.EntityID      = record.Sort.EntityID;
                sprite.Transform     = m_Scene->GetWorldTransform(entity);
                sprite.Color         = mask.Color;
                sprite.TilingFactor  = mask.TilingFactor;
                sprite.TextureAsset  = mask.Texture;
                sprite.UVRect        = mask.UVRect;
                sprite.FlipX         = mask.FlipX;
                sprite.FlipY         = mask.FlipY;
                collect(record, handle, mask);
            }
    }

    void RenderWorld::CollectRibbons(RenderView& output, const std::unordered_set<UUID>& hidden) const
    {
        if (!m_Scene)
            return;
#include "Kans3D/Renderer/Drawing/RibbonDraws.inl"
    }

    void RenderWorld::Validate() const
    {
        if (!m_Scene)
            return;
        auto stale = [&](UUID id) {
            throw std::logic_error("RenderWorld stale entity " + std::to_string(uint64_t(id)));
        };
        size_t count = 0, meshCount = 0;
        for (auto handle : m_Scene->m_Registry.view<TransformComponent, IDComponent>())
        {
            const auto expected = ExtractEntity({handle, m_Scene});
            if (!expected.Mesh && !expected.Point && !expected.Spot && !expected.Area && !expected.Directional &&
                !expected.Sprite)
                continue;
            ++count;
            const auto found = m_Records.find(handle);
            if (found == m_Records.end())
                stale(expected.Sort.EntityID);
            const auto& actual = found->second;
            if (expected.Mesh)
            {
                ++meshCount;
                auto entry = m_Order.find(expected.Sort);
                if (entry == m_Order.end() || entry->second != handle)
                    stale(expected.Sort.EntityID);
            }
            if (expected.Mesh.has_value() != actual.Mesh.has_value() ||
                expected.Sprite.has_value() != actual.Sprite.has_value() ||
                expected.Point.has_value() != actual.Point.has_value() ||
                expected.Spot.has_value() != actual.Spot.has_value() ||
                expected.Area.has_value() != actual.Area.has_value() ||
                expected.Directional.has_value() != actual.Directional.has_value() || expected.Sort < actual.Sort ||
                actual.Sort < expected.Sort || expected.Ancestors != actual.Ancestors ||
                expected.Draws.size() != actual.Draws.size())
                stale(expected.Sort.EntityID);
            if (expected.Key != actual.Key)
                stale(expected.Sort.EntityID);
            if (m_Scene->m_Registry.all_of<EditableMeshComponent>(handle))
            {
                const auto snapshot = m_Scene->m_EditableSources.find(handle);
                if (snapshot == m_Scene->m_EditableSources.end() ||
                    !(*snapshot->second == m_Scene->m_Registry.get<EditableMeshComponent>(handle).Mesh))
                    stale(expected.Sort.EntityID);
            }
            if (expected.Mesh)
            {
                const auto& a = *actual.Mesh;
                const auto& e = *expected.Mesh;
                if (a.Transform != e.Transform || a.Mesh.Mesh != e.Mesh.Mesh || a.Mesh.Materials != e.Mesh.Materials ||
                    a.Mesh.Section != e.Mesh.Section || actual.OutlineTransform != expected.OutlineTransform)
                    stale(e.EntityID);
                for (size_t i = 0; i < expected.Draws.size(); ++i)
                {
                    const auto& x = expected.Draws[i];
                    const auto& y = actual.Draws[i];
                    if (x.Mesh != y.Mesh || x.Material != y.Material || x.Section != y.Section ||
                        x.LocalBounds.Min != y.LocalBounds.Min || x.LocalBounds.Max != y.LocalBounds.Max ||
                        x.WorldBounds.Min != y.WorldBounds.Min || x.WorldBounds.Max != y.WorldBounds.Max ||
                        x.RenderCustomDepth != y.RenderCustomDepth || x.CustomStencil != y.CustomStencil ||
                        x.CastShadows != y.CastShadows || x.ReceiveShadows != y.ReceiveShadows ||
                        x.RenderMobility != y.RenderMobility || x.CullScreenSize != y.CullScreenSize)
                        stale(e.EntityID);
                }
            }
            if (expected.Sprite &&
                (actual.Sprite->Transform != expected.Sprite->Transform ||
                 actual.Sprite->TextureAsset != expected.Sprite->TextureAsset ||
                 actual.Sprite->Color != expected.Sprite->Color ||
                 actual.Sprite->TilingFactor != expected.Sprite->TilingFactor ||
                 actual.Sprite->UVRect != expected.Sprite->UVRect || actual.Sprite->FlipX != expected.Sprite->FlipX ||
                 actual.Sprite->FlipY != expected.Sprite->FlipY ||
                 actual.Sprite->SortingOrder != expected.Sprite->SortingOrder))
                stale(expected.Sort.EntityID);
            if (expected.Point && (actual.Point->Position != expected.Point->Position ||
                                   !(static_cast<const PointLightComponent&>(*actual.Point) == *expected.Point)))
                stale(expected.Sort.EntityID);
            if (expected.Spot &&
                (actual.Spot->Position != expected.Spot->Position ||
                 actual.Spot->Direction != expected.Spot->Direction || actual.Spot->Up != expected.Spot->Up ||
                 !(static_cast<const SpotLightComponent&>(*actual.Spot) == *expected.Spot)))
                stale(expected.Sort.EntityID);
            if (expected.Area && (actual.Area->Position != expected.Area->Position ||
                                  actual.Area->Right != expected.Area->Right || actual.Area->Up != expected.Area->Up ||
                                  !(static_cast<const AreaLightComponent&>(*actual.Area) == *expected.Area)))
                stale(expected.Sort.EntityID);
            if (expected.Directional &&
                (actual.Directional->Dirction != expected.Directional->Dirction ||
                 !(static_cast<const DirLightComponent&>(*actual.Directional) == *expected.Directional)))
                stale(expected.Sort.EntityID);
        }
        using SpriteGroup = decltype(m_Scene->m_Registry.group<TransformComponent>(entt::get<SpriteRendererComponent>));
        const auto sprites = [&] {
            if (!m_SpriteOrder.empty() || !m_Scene->m_Registry.view<SpriteRendererComponent>().empty())
                return m_Scene->m_Registry.group<TransformComponent>(entt::get<SpriteRendererComponent>);
            return SpriteGroup {};
        }();
        auto actualSprite = m_SpriteOrder.rbegin();
        for (auto handle : sprites)
        {
            if (!m_Scene->IsEntityActive(Entity {handle, m_Scene}))
                continue;
            if (actualSprite == m_SpriteOrder.rend() || actualSprite->second.Handle != handle ||
                actualSprite->second.Proxy != &m_Records.at(handle))
                stale(m_Scene->m_Registry.get<IDComponent>(handle).ID);
            ++actualSprite;
        }
        if (actualSprite != m_SpriteOrder.rend())
            stale(m_Records.at(actualSprite->second.Handle).Sort.EntityID);
        if (count != m_Records.size())
            for (const auto& [handle, record] : m_Records)
                if (!m_Scene->m_Registry.valid(handle) ||
                    !m_Scene->m_Registry.all_of<TransformComponent, IDComponent>(handle) ||
                    !m_Scene->m_Registry.any_of<MeshComponent,
                                                EditableMeshComponent,
                                                PointLightComponent,
                                                SpotLightComponent,
                                                AreaLightComponent,
                                                DirLightComponent,
                                                SpriteRendererComponent>(handle))
                    stale(record.Sort.EntityID);
        if (meshCount != m_Order.size())
            throw std::logic_error("RenderWorld stale mesh order");
    }
} // namespace Kans
