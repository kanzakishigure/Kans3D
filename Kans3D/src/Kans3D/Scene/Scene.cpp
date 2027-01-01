#include "kspch.h"
#include "Kans3D/Scene/Prefab/AuthoredPrefab.h"
#include "Kans3D/Renderer/Camera/Picture.h"
#include "Kans3D/Tiles/Tilemap.h"
#include <thread>
#include "Kans3D/Animation/SpriteRig.h"
#include "Kans3D/Core/Debug/ErrorBoundary.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Physics/Cloth/ClothSolver.h"
#include "Kans3D/Physics/Motion/GeometryCache.h"
#include "Kans3D/Script/Scene/ScriptReferences.h"

#include <set>
#include <glm/glm.hpp>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Core/Math/Math.h"
#include "Kans3D/Physics/PhysicsWorld.h"
#include "Kans3D/Physics/TwoD/PhysicsWorld2D.h"
#include "Kans3D/RHI/Backend.h"
#include "Kans3D/Renderer/Drawing/DebugDraw.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Renderer/RayTracing/RayTracingScene.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/VFX/VfxWorld.h"
#include "Components/ComponentRegistry.h"
#include "Prefab/PrefabReferences.h"
#include "Serialization/SceneSnapshot.h"
#include "Components/Components.h"
#include "Entity.h"
#include "Scene.h"
#include "Serialization/SceneAssetReferences.h"

#include "Kans3D/Scene/Runtime/ScriptableEntity.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "Kans3D/Script/Bindings/ScriptInput.h"

namespace Kans
{

    NativeScriptComponent::NativeScriptComponent(const NativeScriptComponent& other) :
        InstantiateFunction(other.InstantiateFunction)
    {}
    NativeScriptComponent::NativeScriptComponent(NativeScriptComponent&& other) noexcept :
        Instance(std::exchange(other.Instance, nullptr)), InstantiateFunction(other.InstantiateFunction)
    {}
    NativeScriptComponent& NativeScriptComponent::operator=(const NativeScriptComponent& other)
    {
        if (this != &other)
            Rebind(other.InstantiateFunction);
        return *this;
    }
    NativeScriptComponent& NativeScriptComponent::operator=(NativeScriptComponent&& other) noexcept
    {
        if (this != &other)
        {
            NativeScriptComponent detached(std::move(*this));
            Instance            = std::exchange(other.Instance, nullptr);
            InstantiateFunction = other.InstantiateFunction;
        }
        return *this;
    }
    NativeScriptComponent::~NativeScriptComponent() { DestroyInstance(); }

    void NativeScriptComponent::Rebind(Factory factory)
    {
        NativeScriptComponent detached(std::move(*this));
        InstantiateFunction = factory;
    }

    void NativeScriptComponent::DestroyInstance() noexcept
    {
        auto* instance = std::exchange(Instance, nullptr);
        if (!instance)
            return;
        // Unlink now, but let the outermost callback on this instance finish before teardown.
        if (instance->m_CallbackDepth != 0)
            instance->m_DestroyPending = true;
        else
            ScriptableEntity::Destroy(instance);
    }

    void ScriptableEntity::Destroy(ScriptableEntity* instance) noexcept
    {
        std::unique_ptr<ScriptableEntity> detached(instance);
        ErrorBoundary                     cleanup;
        cleanup.Try("Play script OnDestroy", [&] { detached->OnDestory(); });
    }

    template<>
    KANS_API void Scene::OnComponentAdd<VideoPlayerComponent>(Entity, VideoPlayerComponent&)
    {}

    static void StopRemovedTimeline(bool& clearing, entt::registry& registry, entt::entity handle)
    {
        // Bulk scene replacement clears storage in arbitrary component order.
        if (!clearing)
            if (auto player = registry.get<TimelinePlayerComponent>(handle).Player)
                player->Stop();
    }

    Scene::Scene() : Scene("UntitledScene") {}

    Scene::Scene(const std::string& name) : m_Name(name)
    {
        for (const auto& entry : ComponentRegistry::Runtime().Entries())
            if (entry.Library)
                m_ComponentLibraries.push_back(entry.Library);
        m_RenderWorld = std::make_unique<RenderWorld>(*this);
        m_VfxWorld    = std::make_unique<Vfx::VfxWorld>(*this);
        auto physics  = [&](auto* type) {
            using T = std::remove_pointer_t<decltype(type)>;
            if constexpr (std::is_same_v<T, BoxColliderComponent> || std::is_same_v<T, SphereColliderComponent> ||
                          std::is_same_v<T, CapsuleColliderComponent> || std::is_same_v<T, MeshColliderComponent> ||
                          std::is_same_v<T, JointComponent>)
            {
                m_Registry.on_construct<T>().template connect<&Scene::OnPhysicsComponentChanged>(this);
                m_Registry.on_update<T>().template connect<&Scene::OnPhysicsComponentChanged>(this);
                m_Registry.on_destroy<T>().template connect<&Scene::OnPhysicsComponentChanged>(this);
            }
            else if constexpr (std::is_same_v<T, RigidBodyComponent> || std::is_same_v<T, CharacterControllerComponent>)
            {
                m_Registry.on_construct<T>().template connect<&Scene::OnPhysicsBodyOwnershipChanged>(this);
                m_Registry.on_update<T>().template connect<&Scene::OnPhysicsComponentChanged>(this);
                m_Registry.on_destroy<T>().template connect<&Scene::OnPhysicsBodyOwnershipChanged>(this);
            }
            else if constexpr (std::is_same_v<T, ActiveComponent> || std::is_same_v<T, RelationshipComponent>)
            {
                m_Registry.on_construct<T>().template connect<&Scene::OnPhysicsHierarchyChanged>(this);
                m_Registry.on_update<T>().template connect<&Scene::OnPhysicsHierarchyChanged>(this);
                m_Registry.on_destroy<T>().template connect<&Scene::OnPhysicsHierarchyChanged>(this);
            }
            else if constexpr (std::is_same_v<T, MeshComponent> || std::is_same_v<T, EditableMeshComponent>)
            {
                m_Registry.on_construct<T>().template connect<&Scene::OnPhysicsMeshChanged>(this);
                m_Registry.on_update<T>().template connect<&Scene::OnPhysicsMeshChanged>(this);
                m_Registry.on_destroy<T>().template connect<&Scene::OnPhysicsMeshChanged>(this);
            }
            else
            {
                m_Registry.on_construct<T>().template connect<&Scene::OnPhysicsPrefabChanged>(this);
                m_Registry.on_update<T>().template connect<&Scene::OnPhysicsPrefabChanged>(this);
                m_Registry.on_destroy<T>().template connect<&Scene::OnPhysicsPrefabChanged>(this);
            }
        };
        physics(static_cast<RigidBodyComponent*>(nullptr));
        physics(static_cast<ActiveComponent*>(nullptr));
        physics(static_cast<RelationshipComponent*>(nullptr));
        physics(static_cast<BoxColliderComponent*>(nullptr));
        physics(static_cast<SphereColliderComponent*>(nullptr));
        physics(static_cast<CapsuleColliderComponent*>(nullptr));
        physics(static_cast<MeshColliderComponent*>(nullptr));
        physics(static_cast<MeshComponent*>(nullptr));
        physics(static_cast<EditableMeshComponent*>(nullptr));
        physics(static_cast<CharacterControllerComponent*>(nullptr));
        physics(static_cast<JointComponent*>(nullptr));
        m_Registry.on_destroy<JointComponent>().connect<&Scene::OnPhysicsJointRemoved>(this);
        physics(static_cast<WindZoneComponent*>(nullptr));
        physics(static_cast<ForceFieldComponent*>(nullptr));
        physics(static_cast<RagdollComponent*>(nullptr));
        physics(static_cast<VehicleComponent*>(nullptr));
        m_Registry.on_destroy<SpringBoneComponent>().connect<&Scene::OnSpringBoneRemoved>(this);
        m_Registry.on_update<SpringBoneComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_construct<SpringBoneComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_destroy<SpringBoneComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_destroy<ClothComponent>().connect<&Scene::OnClothRemoved>(this);
        m_Registry.on_update<GeometryCacheComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_destroy<GeometryCacheComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_update<GeometryCacheComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_update<ClothComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_construct<GeometryCacheComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_construct<ClothComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_destroy<GeometryCacheComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_destroy<ClothComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_update<MotionColliderComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_construct<MotionColliderComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_destroy<MotionColliderComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        // This callback marks prefab-owned nodes for override capture.
        m_Registry.on_construct<AudioSourceComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_update<AudioSourceComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_destroy<AudioSourceComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_construct<ScriptComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_update<ScriptComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_destroy<ScriptComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_construct<MusicSetPlayerComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_update<MusicSetPlayerComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_destroy<MusicSetPlayerComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_construct<AudioReverbZoneComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_update<AudioReverbZoneComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_destroy<AudioReverbZoneComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        m_Registry.on_update<TransformComponent>().connect<&Scene::OnPhysicsTransformChanged>(this);
        m_Registry.on_update<RelationshipComponent>().connect<&Scene::OnPhysicsTransformChanged>(this);

        auto connect = [&](auto* type) {
            using T = std::remove_pointer_t<decltype(type)>;
            m_Registry.on_construct<T>().template connect<&Scene::OnRenderComponentChanged>(this);
            m_Registry.on_update<T>().template connect<&Scene::OnRenderComponentChanged>(this);
            m_Registry.on_destroy<T>().template connect<&Scene::OnRenderComponentChanged>(this);
        };
        m_Registry.on_construct<ModelPoseComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_update<ModelPoseComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_destroy<ModelPoseComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_update<AnimatorComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_construct<ActiveComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_update<ActiveComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_destroy<ActiveComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_construct<AimConstraintComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_update<AimConstraintComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_destroy<AimConstraintComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_construct<MultiParentConstraintComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_update<MultiParentConstraintComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_destroy<MultiParentConstraintComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_construct<SurfaceAnchorComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_update<SurfaceAnchorComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_destroy<SurfaceAnchorComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_construct<IKComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_update<IKComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_destroy<IKComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_construct<PoseDriverComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_update<PoseDriverComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_destroy<PoseDriverComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_construct<ShapeKeysComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_update<ShapeKeysComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_destroy<ShapeKeysComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_destroy<TimelinePlayerComponent>().connect<&StopRemovedTimeline>(m_SuppressNotifications);
        m_Registry.on_destroy<VideoPlayerComponent>().connect<&Scene::OnVideoPlayerRemoved>(this);
        connect(static_cast<MeshComponent*>(nullptr));
        connect(static_cast<TextComponent*>(nullptr));
        connect(static_cast<UIScreenComponent*>(nullptr));
        connect(static_cast<UIWorldComponent*>(nullptr));
        m_Registry.on_construct<EditableMeshComponent>().connect<&Scene::OnEditableMeshChanged>(this);
        m_Registry.on_update<EditableMeshComponent>().connect<&Scene::OnEditableMeshChanged>(this);
        m_Registry.on_destroy<EditableMeshComponent>().connect<&Scene::OnEditableMeshRemoved>(this);
        connect(static_cast<SpriteRendererComponent*>(nullptr));
        connect(static_cast<ParticleSystemComponent*>(nullptr));
        connect(static_cast<DirLightComponent*>(nullptr));
        connect(static_cast<PointLightComponent*>(nullptr));
        connect(static_cast<ReflectionProbeComponent*>(nullptr));
        connect(static_cast<VolumeComponent*>(nullptr));
        connect(static_cast<IrradianceVolumeComponent*>(nullptr));
        connect(static_cast<SpotLightComponent*>(nullptr));
        connect(static_cast<AreaLightComponent*>(nullptr));
        connect(static_cast<FogVolumeComponent*>(nullptr));
        connect(static_cast<PrefabOwnedComponent*>(nullptr));
        m_Registry.on_construct<TransformComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_update<TransformComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_destroy<TransformComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_update<RelationshipComponent>().connect<&Scene::OnTransformChanged>(this);
        m_Registry.on_construct<PrefabInstanceComponent>().connect<&Scene::OnPrefabChanged>(this);
        m_Registry.on_update<PrefabInstanceComponent>().connect<&Scene::OnPrefabChanged>(this);
        m_Registry.on_destroy<PrefabInstanceComponent>().connect<&Scene::OnPrefabRemoved>(this);
        m_Registry.on_update<TagComponent>().connect<&Scene::OnPhysicsPrefabChanged>(this);
        VisitPrefabComponents([&](const char*, auto member) {
            using Slot = std::decay_t<decltype(std::declval<EntitySnapshot>().*member)>;
            using T = typename Slot::value_type;
            m_Registry.on_construct<T>().template connect<&Scene::OnPhysicsPrefabChanged>(this);
            m_Registry.on_update<T>().template connect<&Scene::OnPhysicsPrefabChanged>(this);
            m_Registry.on_destroy<T>().template connect<&Scene::OnPhysicsPrefabChanged>(this);
        });
    }

    Scene::~Scene()
    {
        m_IKPreviewPhysics.reset();
        m_PhysicsWorld2D.reset();
        m_PhysicsWorld.reset();
        if (ScriptEngine::GetSceneContext() == this)
            ScriptEngine::OnRuntimeEnd();
        StopAudio();
        DestroyNativeScriptInstances();
        m_SuppressNotifications = true;
        m_Registry.clear();
    }

    void Scene::SetEnvironmentSettings(EnvironmentSettings settings)
    {
        settings.Validate();
        m_EnvironmentSettings      = std::move(settings);
        m_HasEnvironmentSettings   = true;
        m_RenderWorld->Environment = m_EnvironmentSettings;
    }

    void Scene::ClearEnvironmentSettings()
    {
        m_EnvironmentSettings    = {};
        m_HasEnvironmentSettings = false;
        m_RenderWorld->Environment.reset();
    }

    void Scene::DirtyBounds(Entity entity)
    {
        for (auto current = entity; current; current = GetParent(current))
            m_DirtyBounds.insert(current);
    }
    void Scene::DirtySubtree(Entity entity)
    {
        m_RenderWorld->Dirty(entity);
        if (!entity.HasComponent<RelationshipComponent>())
            return;
        // A leaf without geometry has no world bounds to propagate when it moves.
        const auto& children = entity.GetComponent<RelationshipComponent>().Children;
        if (children.empty() && !entity.HasComponent<MeshComponent>() && !entity.HasComponent<EditableMeshComponent>() &&
            !entity.HasComponent<TextComponent>() && entity.HasComponent<BoundsComponent>() &&
            !entity.GetComponent<BoundsComponent>().World.IsValid())
            return;
        DirtyBounds(entity);
        for (UUID id : children)
            if (auto child = GetEntityByUUID(id))
                DirtySubtree(child);
    }
    void Scene::OnTransformChanged(entt::registry&, entt::entity handle)
    {
        if (m_SuppressNotifications || m_BatchingPrefabNodes)
            return;
        Entity entity {handle, this};
        DirtySubtree(entity);
        OnPhysicsPrefabChanged(m_Registry, handle);
    }
    void Scene::OnRenderComponentChanged(entt::registry&, entt::entity handle)
    {
        if (m_SuppressNotifications || m_BatchingPrefabNodes)
            return;
        m_RenderWorld->Dirty(handle);
        Entity entity {handle, this};
        if (entity.HasComponent<RelationshipComponent>())
            DirtyBounds(entity);
        OnPhysicsPrefabChanged(m_Registry, handle);
    }
    static std::optional<size_t> ShapeKey(const std::optional<ShapeDesc>& shape)
    {
        if (!shape)
            return {};
        const auto& d   = *shape;
        size_t      key = size_t(d.Type);
        auto        add = [&](auto value) {
            key ^= std::hash<decltype(value)> {}(value) + 0x9e3779b9u + (key << 6) + (key >> 2);
        };
        for (int i = 0; i < 3; ++i)
        {
            add(d.Size[i]);
            add(d.Subdivisions[i]);
        }
        for (float value :
             {d.Width, d.Depth, d.Height, d.Radius, d.MajorRadius, d.MinorRadius, d.OuterRadius, d.Thickness, d.Angle})
            add(value);
        for (int value : {d.Segments, d.Rings, d.Sides, d.HeightSegments, d.Rows, d.Columns, d.Steps})
            add(value);
        add(d.SideWalls);
        return key;
    }

    void Scene::ForgetEditableMesh(entt::entity handle)
    {
        auto entry = m_EditableMeshes.find(handle);
        if (entry == m_EditableMeshes.end())
            return;
        SetEditableShapeKey(handle, {});
        m_EditableMeshes.erase(entry);
        m_EditableSources.erase(handle);
    }

    void Scene::SetEditableShapeKey(entt::entity handle, std::optional<size_t> key)
    {
        auto& current = m_EditableMeshes.at(handle).ShapeKey;
        if (current == key)
            return;
        if (current)
        {
            auto bucket = m_Shapes.find(*current);
            bucket->second.erase(handle);
            if (bucket->second.empty())
                m_Shapes.erase(bucket);
        }
        current = key;
        if (key)
            m_Shapes[*key].insert(handle);
    }

    void Scene::OnEditableMeshChanged(entt::registry& registry, entt::entity handle)
    {
        const auto  source    = m_EditableSources.find(handle);
        const auto* component = registry.try_get<EditableMeshComponent>(handle);
        if (!component || source == m_EditableSources.end() || !(component->Mesh == *source->second))
            ForgetEditableMesh(handle);
        else
            SetEditableShapeKey(handle, ShapeKey(component->Shape));
        OnRenderComponentChanged(registry, handle);
    }

    void Scene::OnEditableMeshRemoved(entt::registry& registry, entt::entity handle)
    {
        ForgetEditableMesh(handle);
        OnRenderComponentChanged(registry, handle);
    }

    Ref<const RuntimeMesh> Scene::ResolveEditableMesh(Entity entity) const
    {
        if (!entity.HasComponent<EditableMeshComponent>())
            return {};
        const auto handle = entt::entity(entity);
        if (auto cached = m_EditableMeshes.find(handle); cached != m_EditableMeshes.end())
            return cached->second.Mesh;
        const auto&                         component = entity.GetComponent<EditableMeshComponent>();
        const auto                          key       = ShapeKey(component.Shape);
        Ref<const RuntimeMesh>              built;
        std::shared_ptr<const EditableMesh> source;
        if (key)
        {
            // A descriptor can also accompany hand-edited geometry in legacy files.
            for (auto candidate : m_Shapes[*key])
            {
                ++m_ShapeComparisonCount;
                const auto& other = m_Registry.get<EditableMeshComponent>(candidate);
                if (other.Shape == component.Shape && *m_EditableSources.at(candidate) == component.Mesh)
                {
                    built  = m_EditableMeshes.at(candidate).Mesh;
                    source = m_EditableSources.at(candidate);
                    break;
                }
            }
        }
        if (!built)
        {
            built  = CreateRef<RuntimeMesh>(Build(component.Mesh));
            source = std::make_shared<EditableMesh>(component.Mesh);
            ++m_EditableMeshBuildCount;
        }
        m_EditableSources.emplace(handle, std::move(source));
        m_EditableMeshes.emplace(handle, EditableEntry {built, key});
        if (key)
            m_Shapes[*key].insert(handle);
        return built;
    }
    PrefabAttachmentComponent Scene::PrefabAttachment(Entity parent) const
    {
        const auto& owned = parent.GetComponent<PrefabOwnedComponent>();
        PrefabAttachmentComponent attachment {owned.Instance, owned.NodeKey};
        auto root = GetEntityByUUID(owned.Instance);
        while (root && root.HasComponent<PrefabOwnedComponent>())
        {
            const auto owner = root.GetComponent<PrefabOwnedComponent>().Instance;
            attachment.Ancestors.push_back(owner);
            root = GetEntityByUUID(owner);
        }
        std::reverse(attachment.Ancestors.begin(), attachment.Ancestors.end());
        return attachment;
    }

    Entity Scene::PendingPrefabParent(const PrefabAttachmentComponent& attachment) const
    {
        if (auto instance = GetEntityByUUID(attachment.Instance))
            return instance;
        for (auto it = attachment.Ancestors.rbegin(); it != attachment.Ancestors.rend(); ++it)
            if (auto ancestor = GetEntityByUUID(*it))
                return ancestor;
        return {};
    }

    void Scene::OnPrefabRemoved(entt::registry& registry, entt::entity handle)
    {
        if (m_SuppressNotifications || m_ReconcilingPrefab || m_DestroyingEntities.count(handle))
            return;
        const auto id = registry.get<IDComponent>(handle).ID;
        for (auto part : registry.view<PrefabOwnedComponent>())
            if (registry.get<PrefabOwnedComponent>(part).Instance == id)
            {
                registry.remove<PrefabOwnedComponent>(part);
                if (auto* nested = registry.try_get<PrefabInstanceComponent>(part))
                    nested->GeneratedInstance = false;
            }
        for (auto child : registry.view<PrefabAttachmentComponent>())
        {
            auto& attachment = registry.get<PrefabAttachmentComponent>(child);
            if (attachment.Instance == id)
                registry.remove<PrefabAttachmentComponent>(child);
            else if (!attachment.Ancestors.empty() && attachment.Ancestors.front() == id)
            {
                attachment.Ancestors.erase(attachment.Ancestors.begin());
                // Unpacking keeps the ordinary branch where it was parked.
                if (!PendingPrefabParent(attachment))
                    registry.remove<PrefabAttachmentComponent>(child);
            }
        }
        if (auto found = m_PrefabDependencies.find(handle); found != m_PrefabDependencies.end())
        {
            for (auto asset : found->second)
                m_PrefabAssetUsers[asset].erase(handle);
            m_PrefabDependencies.erase(found);
        }
        OnPrefabChanged(registry, handle);
    }

    void Scene::OnPrefabChanged(entt::registry&, entt::entity handle)
    {
        if (m_SuppressNotifications)
            return;
        m_DirtyPrefabs.insert(handle);
        m_PendingPrefabs.insert(handle);
        if (!m_BatchingPrefabNodes && m_Registry.all_of<IDComponent, RelationshipComponent>(handle))
            DirtySubtree({handle, this});
    }
    void Scene::SetPrefabAssetManager(AssetManager* assets)
    {
        if (m_PrefabAssets == assets)
            return;
        m_RenderWorld->m_UIRecords.clear();
        m_VfxWorld->SetPrewarmDevice({});
        m_RenderWorld->RayMaterials.reset();
        m_QueueRayMaterials.reset();
        m_PrefabAssets = assets;
        m_LoadRequests.Items.clear();
        m_QueuedPrefabProducts.clear();
        m_ActiveMaterialParameters.clear();
        m_MaterialParameterSnapshot.reset();
        m_MaterialParametersNeedRefresh = !m_MaterialCollectionIDs.empty();
        m_AssetChanges = assets ? assets->ObserveChanges() : nullptr;
        m_MusicSetChanges               = assets ? assets->ObserveChanges(false) : nullptr;
        if (m_PhysicsWorld)
            m_PhysicsWorld->NotifyAssetProviderChanged();
        if (m_IKPreviewPhysics)
            m_IKPreviewPhysics->NotifyAssetProviderChanged();
        for (auto handle : m_Registry.view<PrefabInstanceComponent>())
        {
            m_DirtyPrefabs.insert(handle);
            m_PendingPrefabs.insert(handle);
        }
        for (auto handle : m_Registry.view<MeshComponent>())
            OnRenderComponentChanged(m_Registry, handle);
    }
    size_t SceneLoadState::PendingCount() const
    {
        return Prefabs.size() + PendingVfx + PreparingRayMaterials + PendingRayMaterials +
               std::count_if(Assets.Items.begin(), Assets.Items.end(), [](const auto& item) { return !item.second; });
    }

    bool SceneLoadState::HasFailures() const
    {
        return VfxError.has_value() || std::any_of(Assets.Items.begin(), Assets.Items.end(), [](const auto& item) {
                   return item.second.has_value();
               });
    }

    std::string SceneLoadState::Describe() const
    {
        std::string message;
        for (const auto& [entity, id] : Prefabs)
            message += fmt::format("\nPrefab {} (instance {}) awaiting expansion", id.ToString(), uint64_t(entity));
        for (const auto& [key, error] : Assets.Items)
            message += fmt::format("\nAsset {} ({})", key.first.ToString(), error ? error->Message : "loading");
        if (PendingRayMaterials)
            message += fmt::format("\n{} ray materials compiling", PendingRayMaterials);
        if (VfxError)
            message += "\n" + VfxError->Message;
        else if (PendingVfx)
            message += fmt::format("\n{} VFX systems awaiting pipeline preparation", PendingVfx);
        return message;
    }

    struct Scene::RayPreparation
    {
        std::vector<AssetID> IDs;
        std::set<AssetID> Seen;
        std::shared_ptr<RayMaterialPrewarm> Snapshot = std::make_shared<RayMaterialPrewarm>();
    };

    SceneLoadState Scene::GetLoadState() const
    {
        SceneLoadState state;
        if (m_PrefabAssets)
            m_PrefabAssets->RefreshLoadRequests(m_LoadRequests);
        state.Assets = m_LoadRequests;
        state.PreparingRayMaterials = bool(m_QueueRayMaterials);
        state.PendingRayMaterials = m_RenderWorld->RayMaterials ? m_RenderWorld->RayMaterials->Pending.load() : 0;
        if (m_QueueRayMaterials)
            state.PendingRayMaterials += m_QueueRayMaterials->Snapshot->Pending.load();
        state.PendingVfx = m_VfxWorld->PendingPrewarm();
        state.VfxError   = m_VfxWorld->PrewarmError();
        for (const auto handle : m_PendingPrefabs)
        {
            if (!m_Registry.valid(handle))
                continue;
            if (const auto* instance = m_Registry.try_get<PrefabInstanceComponent>(handle);
                instance && (instance->Prefab.IsValid() || instance->Source))
            {
                if (const auto failure = m_PrefabLoadErrors.find(handle); failure != m_PrefabLoadErrors.end())
                    state.Assets.Items.insert_or_assign(std::pair(instance->Prefab, instance->Authored ? AssetType::Prefab : AssetType::Model),
                                                        failure->second);
                else
                    state.Prefabs.emplace_back(m_Registry.get<IDComponent>(handle).ID, instance->Prefab);
            }
        }
        return state;
    }


    void Scene::QueueReferencedProducts(const std::vector<AssetID>* prepared)
    {
        if (!m_PrefabAssets)
            return;
        auto scope            = TrackLoadRequests();
        m_PrefabLoadExpansion = m_PrefabExpansion;
        const auto roots      = prepared ? *prepared : GetReferencedAssets();
        m_PrefabAssets->RequestProducts(roots);
        m_VfxWorld->QueuePrewarm(roots);
        m_QueueRayMaterials.reset();
        if (m_RenderWorld->RayMaterials && !roots.empty())
        {
            m_QueueRayMaterials = std::make_shared<RayPreparation>();
            m_QueueRayMaterials->IDs = roots;
        }
    }

    void Scene::BeginLoad(std::shared_ptr<RenderHardware::Device> device,
                          bool                                    prewarmVfx,
                          const std::vector<AssetID>*             prepared)
    {
        auto& warm = m_RenderWorld->RayMaterials;
        if (!device && warm)
            device = warm->Device.lock();
        if (!device)
            device = RenderHardware::FindSharedDevice();
        if (m_PrefabAssets && device && RayTracingScene::Available(*device, *m_RenderWorld))
        {
            if (!warm || warm->Device.lock() != device)
                warm = std::make_shared<RayMaterialPrewarm>();
            warm->Device = device;
        }
        if (prewarmVfx)
            m_VfxWorld->SetPrewarmDevice(device ? std::move(device) : RenderHardware::FindSharedDevice());
        QueueReferencedProducts(prepared);
    }

    void Scene::PumpLoad(std::chrono::steady_clock::time_point deadline)
    {
        UpdatePrefabs(deadline);
        if (!m_DirtyPrefabs.empty())
            return;
        if (m_PrefabExpansion != m_PrefabLoadExpansion)
            QueueReferencedProducts();
        if (m_QueueRayMaterials && std::chrono::steady_clock::now() < deadline)
        {
            auto state = GetLoadState();
            if (state.Prefabs.empty() && !m_RenderWorld->RayMaterials->Pending.load() &&
                std::none_of(state.Assets.Items.begin(), state.Assets.Items.end(), [](const auto& item) { return !item.second; }))
            {
                if (auto device = m_RenderWorld->RayMaterials->Device.lock())
                {
                    auto prepared = m_QueueRayMaterials->Snapshot;
                    prepared->Device = device;
                    auto registry = m_PrefabAssets->GetRegistry();
                    auto& ids = m_QueueRayMaterials->IDs;
                    auto& seen = m_QueueRayMaterials->Seen;
                    while (!ids.empty())
                    {
                        if (std::chrono::steady_clock::now() >= deadline)
                            return;
                        auto id = ids.back();
                        ids.pop_back();
                        if (!seen.insert(id).second) continue;
                        auto product = registry->Find(id, "vulkan12");
                        if (!product)
                            product = registry->Find(id);
                        if (product)
                        {
                            const auto& deps = product->Metadata.Dependencies;
                            ids.insert(ids.end(), deps.begin(), deps.end());
                        }
                        auto material = m_PrefabAssets->GetLoaded<MaterialDataAsset>(id);
                        if (!material) continue;
                        const auto& data = material->GetData();
                        const bool standard = IsStandardShader(data.Shader);
                        auto program = standard ? nullptr : m_PrefabAssets->GetLoaded<ShaderDataAsset>(data.Shader);
                        if (!standard && !program) continue;
                        RayTracingScene::MaterialHit row {};
                        row.Standard = standard;
                        if (program) row.Program = std::shared_ptr<const ShaderData>(program, &program->GetData());
                        prepared->Programs.emplace(id, row.Program);
                        if (!standard && row.Program->RaySurfaceSource.empty()) continue;
                        row.Dither = data.Render.AlphaMode == MaterialAlphaMode::Dithered;
                        RayTracingScene::Prewarm(*device, {row}, prepared);
                    }
                    if (prepared->Groups.empty())
                        RayTracingScene::Prewarm(*device, {}, prepared);
                    m_RenderWorld->RayMaterials = std::move(prepared);
                }
                m_QueueRayMaterials.reset();
            }
        }
        if (m_VfxWorld->PendingPrewarm())
        {
            const auto state = GetLoadState();
            if (!state.HasFailures() && state.Assets.Items.empty() && state.Prefabs.empty())
                m_VfxWorld->PumpPrewarm();
        }
    }

    std::optional<AssetError> Scene::LoadAll(std::chrono::steady_clock::duration timeout)
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        BeginLoad();
        for (;;)
        {
            PumpLoad();
            const auto state = GetLoadState();
            if (state.HasFailures())
                return AssetError {AssetErrorCode::InvalidData, "Scene load failed:" + state.Describe()};
            if (state.IsReady())
                return std::nullopt;
            if (!m_PrefabAssets)
                return AssetError {AssetErrorCode::InvalidArgument, "Scene has no asset manager:" + state.Describe()};
            if (std::chrono::steady_clock::now() >= deadline)
                return AssetError {AssetErrorCode::IoError, "Scene load timed out:" + state.Describe()};
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    std::vector<AssetID> Scene::GetReferencedAssets() const
    {
        const auto ids = CollectSceneAssetReferences(*this);
        return {ids.begin(), ids.end()};
    }
    void Scene::TrackPrefabAssets(Entity root)
    {
        auto& previous = m_PrefabDependencies[entt::entity(root)];
        for (auto id : previous)
        {
            auto found = m_PrefabAssetUsers.find(id);
            if (found != m_PrefabAssetUsers.end())
            {
                found->second.erase(root);
                if (found->second.empty())
                    m_PrefabAssetUsers.erase(found);
            }
        }
        previous.clear();
        const auto& instance = root.GetComponent<PrefabInstanceComponent>();
        if (instance.Prefab.IsValid())
            previous.push_back(instance.Prefab);
        if (instance.Source)
        {
            std::unordered_set<AssetID> meshes;
            for (const auto& node : instance.Source->GetEntities())
                if (node.Mesh.IsValid() && meshes.insert(node.Mesh).second)
                    previous.push_back(node.Mesh);
        }
        for (auto id : previous)
            m_PrefabAssetUsers[id].insert(root);
    }
    void Scene::PollAssetChanges()
    {
        KANS_PROFILE_SCOPE("Scene asset change notifications");
        if (!m_AssetChanges)
            return;
        auto changes = m_AssetChanges->Drain();
        if (changes.empty())
            return;
        if (!m_Registry.view<AnimatorComponent>().empty())
        {
            const std::unordered_set<AssetID> changed(changes.begin(), changes.end());
            for (auto handle : m_Registry.view<AnimatorComponent>())
            {
                auto&      animator = m_Registry.get<AnimatorComponent>(handle);
                const auto id       = animator.Controller;
                // Model prefabs replace their generated animator when the new model arrives.
                if (animator.SkeletonSource && changed.count(animator.SkeletonSource->assetID) &&
                    IsSpriteSkeleton(animator.SkeletonSource->GetData()) &&
                    animator.SkeletonSource !=
                        m_PrefabAssets->GetLoaded<SkeletonAsset>(animator.SkeletonSource->assetID))
                {
                    ResetAnimator(Entity {handle, this});
                    animator.SkeletonSource.reset();
                    animator.SkinPose.reset();
                    continue;
                }
                if (animator.InlineController || !animator.ControllerSource || !id.IsValid())
                    continue;
                // Successful loads also notify observers. Keep the player if its asset is still current.
                const bool replaced = changed.count(id) && m_PrefabAssets->GetLoaded<AnimationControllerAsset>(id) !=
                                                               animator.ControllerSource;
                // A clip-only rebuild can leave the controller product byte-for-byte identical.
                const auto& motions = animator.ControllerSource->GetData().Motions;
                if (!replaced && std::none_of(motions.begin(), motions.end(), [&](const auto& motion) {
                        if (motion.InlineClip || !changed.count(motion.Clip))
                            return false;
                        auto cached = animator.ClipSources.find(motion.Clip);
                        return cached != animator.ClipSources.end() &&
                               cached->second != m_PrefabAssets->GetLoaded<AnimationClipAsset>(motion.Clip);
                    }))
                    continue;
                Entity root {handle, this};
                ResetAnimator(root);
            }
        }
        for (auto id : changes)
        {
            m_RenderWorld->AssetChanged(id);
            if (std::find(m_MaterialCollectionIDs.begin(), m_MaterialCollectionIDs.end(), id) !=
                m_MaterialCollectionIDs.end())
                m_MaterialParametersNeedRefresh = true;
            m_VfxWorld->NotifyAssetChanged(id);
            if (m_PhysicsWorld)
                m_PhysicsWorld->NotifyAssetChanged(id);
            if (m_IKPreviewPhysics)
                m_IKPreviewPhysics->NotifyAssetChanged(id);
            const auto found = m_PrefabAssetUsers.find(id);
            if (found != m_PrefabAssetUsers.end())
                for (auto handle : found->second)
                {
                    const auto* link = m_Registry.try_get<PrefabInstanceComponent>(handle);
                    if (m_PhysicsWorld && link && link->Authored && link->Expanded)
                        continue;
                    m_DirtyPrefabs.insert(handle);
                    m_PendingPrefabs.insert(handle);
                }
        }
        m_AssetChanges->Recycle(std::move(changes));
    }
    Ref<const MeshAsset> Scene::ResolveMesh(Entity entity) const
    {
        if (entity.HasComponent<EditableMeshComponent>())
            return ResolveEditableMesh(entity)->Source;
        if (!entity.HasComponent<MeshComponent>())
            return {};
        const auto id = entity.GetComponent<MeshComponent>().Mesh;
        if (auto root = GetPrefabInstanceRoot(entity))
        {
            const auto& sources = root.GetComponent<PrefabInstanceComponent>().MeshSources;
            if (auto found = sources.find(id); found != sources.end())
                return found->second;
        }
        if (m_PrefabAssets)
        {
            auto status = m_PrefabAssets->Request<MeshAsset>(id);
            if (status.IsReady())
                return status.Asset;
        }
        if (id.IsRuntime())
            return {};
        // Explicit code binding retains ready CPU metadata too (procedural tools need no asset-manager round trip).
        if (const auto* cloth = GetClothState(entity);
            cloth && cloth->Mesh && cloth->Source && cloth->Source->GetData().Mesh == id)
            return cloth->Mesh;
        const auto previous = m_RenderWorld->m_Records.find(entt::entity(entity));
        if (previous != m_RenderWorld->m_Records.end() && previous->second.Mesh &&
            previous->second.Mesh->Mesh.Mesh == id)
            return previous->second.MeshSource;
        return {};
    }

    bool Scene::PrepareSpriteAnimator(Entity entity)
    {
        auto& a = entity.GetComponent<SpriteAnimatorComponent>();
        if (a.Player)
            return true;
        if (a.Missing.IsValid() || !GetAssetManager() || !a.Asset.IsValid())
            return false;
        auto library = GetAssetManager()->Request<SpriteAnimation>(a.Asset);
        if (!library.IsReady())
            return false;
        a.Player          = CreateRef<SpriteClock>();
        a.Player->Library = library.Asset;
        if (a.PlayOnStart && a.Player->Play(a.Start, true, a.Speed < 0) && a.RandomStart && !a.Manual)
            a.Player->Seek(uint64_t(UUID()) % a.Player->Clip->Frames.size());
        return true;
    }
    bool Scene::SpriteAnimationReady(Entity entity)
    {
        const auto& a = entity.GetComponent<SpriteAnimatorComponent>();
        return GetAssetManager() && a.Asset.IsValid() && GetAssetManager()->Preload(a.Asset).IsReady();
    }
    void Scene::StepSpriteAnimator(Entity entity, double seconds)
    {
        const auto& a = entity.GetComponent<SpriteAnimatorComponent>();
        auto        p = a.Player;
        if (!p || !p->Playing || PendingDestroy(entity.GetUUID()))
            return;
        auto notify = [this, handle = entt::entity(entity), raw = p.get()](const SpriteCue* cue) {
            if (ScriptEngine::GetSceneContext() == this)
            {
                ScriptEngine::SpriteEvent(Entity(handle, this).GetUUID(), *raw, cue);
                if (ScriptEngine::GetSceneContext() != this)
                    return false;
            }
            return m_Registry.valid(handle) && !PendingDestroy(Entity(handle, this).GetUUID()) &&
                   m_Registry.all_of<SpriteAnimatorComponent>(handle) &&
                   m_Registry.get<SpriteAnimatorComponent>(handle).Player.get() == raw;
        };
        // Step calls synchronously. Borrow the callback so std::function needn't allocate for its captures.
        p->Step(seconds * a.Speed, std::ref(notify));
    }
    void Scene::OnUpdate(TimeStep ts)
    {
        KANS_PROFILE_SCOPE("Scene update");
        if (ScriptEngine::GetSceneContext() == this)
            ScriptInput::BeginUpdate(*this,ts.GetSeconds());
        auto         loadRequests = TrackLoadRequests();
        const double realSeconds = ts.GetSeconds();
        if (m_PhysicsWorld && !m_PhysicsSingleStep)
            ts = TimeStep(ts.GetSeconds() * m_TimeScale);
        m_FrameTimeDelta = ts;
        // Explicit paused updates still run legacy callbacks. Only a step advances waits.
        if (!m_PhysicsPaused || m_PhysicsSingleStep)
        {
            Clock.Delta = float(ts);
            Clock.RealDelta = float(realSeconds);
            Clock.Seconds += Clock.Delta;
            Clock.Unscaled += realSeconds;
            ++Clock.Frame;
        }


        BeginTransformConstraintFrame();
        RestoreSpringBoneTransforms();
        UpdatePrefabs();
        const double animationDelta = m_PhysicsPaused && !m_PhysicsSingleStep ? 0 : double(ts);
        m_DeferIK                   = true;
        m_IKHasSpringPose           = false;
        UpdateAnimations(animationDelta, false);
        UpdateMusicSets();
        if (m_PhysicsWorld && (!m_PhysicsPaused || m_PhysicsSingleStep))
        {
            for (auto handle : m_Registry.view<TilemapComponent>())
                if (IsEntityActive(Entity(handle, this)))
                    m_Registry.get<TilemapComponent>(handle).Time += animationDelta;
            auto animators = m_Registry.view<SpriteAnimatorComponent>();
            m_SpriteUpdates.assign(animators.begin(), animators.end());
            for (auto handle : m_SpriteUpdates)
            {
                if (!m_Registry.valid(handle) || !m_Registry.all_of<SpriteAnimatorComponent>(handle))
                    continue;
                Entity entity(handle, this);
                auto&  a = entity.GetComponent<SpriteAnimatorComponent>();
                if (IsEntityActive(entity) && !a.Manual && !a.TimelineSprite.IsValid() && PrepareSpriteAnimator(entity))
                    StepSpriteAnimator(entity, a.Unscaled ? realSeconds : animationDelta);
            }
        }
        UpdateTimelines(animationDelta);
        UpdateAnimations(animationDelta, true);
        if (m_PhysicsWorld)
            UpdateVideoPlayers(animationDelta);
        if (m_PhysicsWorld)
            m_PhysicsWorld->CaptureRagdollTargets(animationDelta);
        UpdatePhysics(double(ts));
        ApplyDeferredIK(animationDelta);
        UpdateSpringBones(double(ts));
        m_DeferIK = false;
        ApplyDeferredIK(animationDelta);
        UpdateCloth(double(ts));
        for (auto h : m_Registry.view<GeometryCacheComponent>())
        {
            auto& c = m_Registry.get<GeometryCacheComponent>(h);
            if (c.Timeline)
                continue;
            GeometrySettings settings = c;
            if (c.Asset.IsValid() && GetAssetManager())
                settings.Product = GetAssetManager()->Request<GeometryCache>(c.Asset).Asset;
            if (!settings.Product)
                continue;
            Entity e {h, this};
            if (!c.Runtime)
                c.Runtime = CreateRef<GeometryPlayback>();
            c.Runtime->Clock += double(ts);
            c.Runtime->Update(settings, ResolveMesh(e), c.Runtime->Clock);
            DirtySubtree(e);
        }
        // Animator events can target other actors. Resolve them after both animation clocks and final IK.
        for (auto handle : m_Registry.view<AnimatorComponent>())
            for (const auto& occurrence : m_Registry.get<AnimatorComponent>(handle).Events)
                if (occurrence.Event && occurrence.Event->Name == "SwitchSpace")
                    HandleSpaceEvent(Entity {handle, this}, *occurrence.Event);

        {
            KANS_PROFILE_SCOPE("Native scripts on-update");

            if (m_RuntimeOptions.RunScripts)
            {
                const auto                      view = m_Registry.view<NativeScriptComponent>();
                const std::vector<entt::entity> scripts(view.begin(), view.end());
                for (const auto handle : scripts)
                {
                    if (!m_Registry.valid(handle) || !IsEntityActive(Entity {handle, this}))
                        continue;
                    auto* script = m_Registry.try_get<NativeScriptComponent>(handle);
                    if (!script || !script->InstantiateFunction)
                        continue;
                    if (!script->Instance)
                    {
                        auto* instance     = script->InstantiateFunction();
                        script->Instance   = instance;
                        instance->m_Entity = Entity {handle, this};
                        if (!instance->RunCallback([&] { instance->OnCreate(); }))
                            continue;
                        script = m_Registry.valid(handle) ? m_Registry.try_get<NativeScriptComponent>(handle) : nullptr;
                        if (!script || script->Instance != instance)
                            continue;
                    }
                    auto* instance = script->Instance;
                    instance->RunCallback([&] { instance->OnUpdate(ts); });
                }
            }
        }
        if (ScriptEngine::GetSceneContext() == this)
            ScriptEngine::OnUpdate(ts);
        UpdateTransformConstraints(animationDelta);
        if ((!m_PhysicsPaused || m_PhysicsSingleStep) && float(ts) > 0)
            for (auto handle : m_Registry.view<TrailComponent, TransformComponent>())
            {
                Entity entity {handle, this};
                auto&  trail    = entity.GetComponent<TrailComponent>();
                auto   position = glm::vec3(GetWorldTransform(entity)[3]);
                if (!trail.WorldSpace)
                    if (auto parent = GetParent(entity))
                        position = glm::vec3(glm::inverse(GetWorldTransform(parent)) * glm::vec4(position, 1));
                trail.Advance(position, Clock.Seconds, IsEntityActive(entity));
            }
        auto vfxCamera = GetCameraEntity();
        m_VfxWorld->Tick(float(ts), false, vfxCamera ? glm::vec3(GetWorldTransform(vfxCamera)[3]) : glm::vec3(0));
        UpdateAudio(realSeconds);
        for (const auto& line : ScriptLines)
            GetDebugDraw().Line(line.Start, line.End, line.Color, DebugDepth::Overlay);
        ScriptLines.erase(std::remove_if(ScriptLines.begin(), ScriptLines.end(),
                                         [&](auto& line) { return (line.Duration -= Clock.Delta) <= 0; }),
                          ScriptLines.end());
        for (size_t i = 0; i < m_PendingDestroy.size(); ++i)
            if (auto dying = GetEntityByUUID(m_PendingDestroy[i]))
                DestroyEntity(dying);
        m_PendingDestroy.clear();
    }

    void Scene::OnViewportResize(uint32_t width, uint32_t height)
    {

        m_ViewportWidth  = width;
        m_ViewportHeight = height;

        auto view = m_Registry.view<CameraComponent>();
        for (auto entity : view)
        {
            auto& cameraCMP = view.get<CameraComponent>(entity);
            if (!cameraCMP.FixedAspectRatio)
            {
                cameraCMP.SceneCamera.SetViewportSize(width, height);
            }
        }
    }

    Entity Scene::CreateEntity(const std::string name)
    {
        UUID id = UUID();
        return CreateEntityWithID(id, name, false);
    }
    Kans::Entity Scene::CreateEntityWithID(UUID uuid, const std::string& name, bool runtimeMap)
    {
        return CreateEntityInHierarchy(uuid, name, {});
    }

    Entity Scene::CreateEntityInHierarchy(UUID uuid, const std::string& name, Entity parent)
    {
        Entity entity = {m_Registry.create(), this};
        entity.AddComponent<TransformComponent>();
        entity.AddComponent<IDComponent>(uuid);
        entity.AddComponent<RelationshipComponent>().Parent = parent ? parent.GetUUID() : UUID(0);
        entity.AddComponent<BoundsComponent>();
        auto& tag = entity.AddComponent<TagComponent>();
        tag.Tag   = name.empty() ? "Entity" : name;

        CORE_ASSERT(m_EntityMap.find(uuid) == m_EntityMap.end(), nullptr);
        m_EntityMap[uuid] = entity;
        auto& siblings    = parent ? parent.GetComponent<RelationshipComponent>().Children : m_RootOrder;
        siblings.push_back(uuid);
        return entity;
    }
    bool Scene::IsPersistent(Entity entity) const
    {
        if (!entity || m_Persistent.empty())
            return false;
        while (auto parent = GetParent(entity))
            entity = parent;
        return m_Persistent.count(entity.GetUUID()) != 0;
    }

    void Scene::SetPersistent(Entity entity, bool value)
    {
        if (!entity)
            return;
        while (auto parent = GetParent(entity))
            entity = parent;
        if (value)
            m_Persistent.insert(entity.GetUUID());
        else
            m_Persistent.erase(entity.GetUUID());
    }

    void Scene::DestroyEntity(Entity entity)
    {
        const auto handle = entt::entity(entity);
        if (!entity || entity.m_Scene != this || !m_Registry.valid(handle) || m_DestroyingEntities.count(handle))
            return;
        m_VfxWorld->Remove(entity.GetUUID());
        if (m_PhysicsWorld && m_PhysicsWorld->DeferMutation([this, id = entity.GetUUID()] {
                if (auto e = GetEntityByUUID(id))
                    DestroyEntity(e);
            }))
            return;
        m_DestroyingEntities.insert(handle);
        struct DestructionGuard
        {
            std::unordered_set<entt::entity>& Entities;
            entt::entity                      Handle;
            ~DestructionGuard() { Entities.erase(Handle); }
        } guard {m_DestroyingEntities, handle};
        if (entity.HasComponent<TimelinePlayerComponent>())
        {
            auto player = entity.GetComponent<TimelinePlayerComponent>().Player;
            if (player)
                player->Stop();
        }
        if (!m_ReconcilingPrefab && entity.HasComponent<PrefabOwnedComponent>())
        {
            const auto owned = entity.GetComponent<PrefabOwnedComponent>();
            Entity     root  = GetEntityByUUID(owned.Instance);
            if (root && root.HasComponent<PrefabInstanceComponent>())
            {
                // Reconciliation destroys the prefab node through this same entry point.
                m_DestroyingEntities.erase(handle);
                SetPrefabNodeRemoved(root, owned.NodeKey, true);
                UpdateBounds();
                return;
            }
        }
        const bool reconciling = m_ReconcilingPrefab;
        if (entity.HasComponent<PrefabInstanceComponent>())
            m_ReconcilingPrefab = true;
        if (ScriptEngine::GetSceneContext() == this)
            ScriptEngine::OnDestroyEntity(entity);
        // Children go with their parent.
        const auto children = entity.GetComponent<RelationshipComponent>().Children;
        for (UUID child : children)
            if (Entity value = GetEntityByUUID(child))
                DestroyEntity(value);
        if (auto* script = m_Registry.try_get<NativeScriptComponent>(handle))
            script->DestroyInstance();
        if (!m_EntityAudioEvents.empty())
        {
            const auto removed = std::remove_if(
                m_EntityAudioEvents.begin(), m_EntityAudioEvents.end(), [&](const EntityAudioEvent& instance) {
                    if (instance.Emitter != handle)
                        return false;
                    m_AudioEngine->ReleaseEmitter(instance.Voice);
                    return true;
                });
            m_EntityAudioEvents.erase(removed, m_EntityAudioEvents.end());
        }
        DirtyBounds(entity);
        m_RenderWorld->Dirty(entity);
        m_DirtyPrefabs.erase(entity);
        m_PendingPrefabs.erase(entity);
        m_PrefabLoadErrors.erase(entity);
        m_CapturePrefabNodes.erase(entity);
        m_DeferredPrefabNodes.erase(entity);
        if (auto dependencies = m_PrefabDependencies.find(entt::entity(entity));
            dependencies != m_PrefabDependencies.end())
        {
            for (auto asset : dependencies->second)
                m_PrefabAssetUsers[asset].erase(entity);
            m_PrefabDependencies.erase(dependencies);
        }
        Detach(entity);
        auto& id = entity.GetComponent<IDComponent>().ID;
        if (m_IKPreviewPhysics && !m_SuppressNotifications)
        {
            if (entity.HasComponent<JointComponent>())
                m_IKPreviewPhysics->NotifyJointRemoved(id);
            m_IKPreviewPhysics->NotifyTopologyChanged(entity);
        }
        if (m_PhysicsWorld && !m_SuppressNotifications)
        {
            if (entity.HasComponent<JointComponent>())
                m_PhysicsWorld->NotifyJointRemoved(id);
            m_PhysicsWorld->NotifyTopologyChanged(entity);
        }
        m_Persistent.erase(id);
        m_EntityMap.erase(id);
        m_ChildBounds.erase(entt::entity(entity));
        m_Registry.destroy(entity);
        m_ReconcilingPrefab = reconciling;
    }

    void Scene::Detach(Entity entity)
    {
        auto&      relationship = entity.GetComponent<RelationshipComponent>();
        const UUID id           = entity.GetUUID();
        Entity     parent       = relationship.Parent ? GetEntityByUUID(relationship.Parent) : Entity {};
        auto&      siblings     = parent ? parent.GetComponent<RelationshipComponent>().Children : m_RootOrder;
        siblings.erase(std::remove(siblings.begin(), siblings.end(), id), siblings.end());
        if (parent)
            m_ChildBounds[entt::entity(parent)].Set(entity, {});
        relationship.Parent = 0;
    }

    std::vector<Entity> Scene::GetRootEntities() const
    {
        std::vector<Entity> result;
        for (UUID id : m_RootOrder)
            if (Entity entity = GetEntityByUUID(id))
                result.push_back(entity);
        return result;
    }

    std::vector<Entity> Scene::GetChildren(Entity entity) const
    {
        std::vector<Entity> result;
        for (UUID id : entity.GetComponent<RelationshipComponent>().Children)
            if (Entity child = GetEntityByUUID(id))
                result.push_back(child);
        return result;
    }

    Entity Scene::GetParent(Entity entity) const
    {
        const UUID parent = entity.GetComponent<RelationshipComponent>().Parent;
        return parent ? GetEntityByUUID(parent) : Entity {};
    }

    bool Scene::IsDescendantOf(Entity entity, Entity ancestor) const
    {
        for (Entity parent = GetParent(entity); parent; parent = GetParent(parent))
            if (parent == ancestor)
                return true;
        return false;
    }

    bool Scene::SetParent(Entity entity, Entity parent, Entity before, bool keepWorld)
    {
        if (!m_ReconcilingPrefab && entity.HasComponent<PrefabOwnedComponent>())
            return false;
        if (parent && (parent == entity || IsDescendantOf(parent, entity)))
            return false;
        const glm::mat4 world = keepWorld ? GetWorldTransform(entity) : glm::mat4(1);
        DirtyBounds(entity);
        Detach(entity);
        const UUID id       = entity.GetUUID();
        auto&      siblings = parent ? parent.GetComponent<RelationshipComponent>().Children : m_RootOrder;
        auto       at       = before ? std::find(siblings.begin(), siblings.end(), before.GetUUID()) : siblings.end();
        siblings.insert(at, id);
        entity.GetComponent<RelationshipComponent>().Parent = parent ? parent.GetUUID() : UUID(0);
        if (!m_ReconcilingPrefab && !entity.HasComponent<PrefabOwnedComponent>())
        {
            if (parent && parent.HasComponent<PrefabOwnedComponent>())
            {
                if (!entity.HasComponent<PrefabAttachmentComponent>())
                    entity.AddComponent<PrefabAttachmentComponent>();
                entity.GetComponent<PrefabAttachmentComponent>() = PrefabAttachment(parent);
            }
            else if (entity.HasComponent<PrefabAttachmentComponent>())
                entity.RemoveComponent<PrefabAttachmentComponent>();
        }
        if (keepWorld)
            SetWorldTransform(entity, world);
        m_Registry.patch<RelationshipComponent>(entity);
        if (!m_ReconcilingPrefab && ScriptEngine::GetSceneContext() == this)
            ScriptEngine::HierarchyChanged(*this, entity.GetUUID());
        return true;
    }

    bool Scene::SetParent(Entity entity, Entity parent) { return SetParent(entity, parent, {}, true); }

    glm::mat4 Scene::GetWorldTransform(Entity entity) const
    {
        const glm::mat4 local = ConstraintLocalTransform(entity);
        if (entity.HasComponent<PrefabOwnedComponent>())
        {
            const auto root     = GetPrefabInstanceRoot(entity);
            auto       relative = [&](auto&& self, Entity part) -> glm::mat4 {
                const auto parent = GetParent(part);
                const auto matrix = ConstraintLocalTransform(part);
                return parent && parent != root ? self(self, parent) * matrix : matrix;
            };
            // Preserve phase-2 multiplication grouping: rootWorld * modelSpace.
            return root ? GetWorldTransform(root) * relative(relative, entity) : local;
        }
        const Entity parent = GetParent(entity);
        return parent ? GetWorldTransform(parent) * local : local;
    }

    void Scene::UpdateMaterialParameterDrivers()
    {
        for (auto handle : m_Registry.view<MaterialParameterDriversComponent>())
            UpdateMaterialParameterDrivers(Entity {handle, this});
    }

    void Scene::UpdateMaterialParameterDrivers(Entity entity)
    {
        if (!entity || !entity.HasComponent<MaterialParameterDriversComponent>())
            return;
        auto& drivers = entity.GetComponent<MaterialParameterDriversComponent>();
        if (!drivers.Values)
            drivers.Values = CreateRef<InstanceMaterialParameters>();
        auto&  values = *drivers.Values;
        size_t count  = drivers.Bindings.size();
        for (const auto& entry : drivers.Overrides)
            if (std::none_of(drivers.Bindings.begin(), drivers.Bindings.end(), [&](const auto& binding) {
                    return binding.Parameter == entry.first;
                }))
                ++count;
        if (values.size() < count)
            values.resize(count);
        for (size_t i = 0; i < drivers.Bindings.size(); ++i)
        {
            const auto& binding = drivers.Bindings[i];
            auto&       value   = values[i];
            if (value.Parameter != binding.Parameter)
                value.Parameter = binding.Parameter;
            const auto source     = GetEntityByUUID(binding.SourceEntity);
            value.RuntimeOverride = false;
            value.Resolved        = bool(source);
            if (!source)
                continue;
            const auto world = GetWorldTransform(source);
            if (binding.Quantity == MaterialParameterQuantity::WorldPosition)
                value.Value = {world[3].x, world[3].y, world[3].z, 1};
            else
            {
                const int   axis = binding.Quantity == MaterialParameterQuantity::WorldForward ? 2 :
                                   binding.Quantity == MaterialParameterQuantity::WorldUp      ? 1 :
                                                                                                 0;
                glm::vec3   direction(world[axis]);
                const float length = glm::length(direction);
                direction          = length > 1e-20f ? direction / length : glm::vec3(0);
                value.Value        = {direction.x, direction.y, direction.z, 0};
            }
        }
        size_t next = drivers.Bindings.size();
        for (const auto& [name, overrideValue] : drivers.Overrides)
        {
            bool found = false;
            for (size_t i = 0; i < drivers.Bindings.size(); ++i)
                if (auto& value = values[i]; value.Parameter == name)
                {
                    value.Value           = overrideValue;
                    value.Resolved        = true;
                    value.RuntimeOverride = true;
                    found                 = true;
                }
            if (!found)
            {
                auto& value = values[next++];
                if (value.Parameter != name)
                    value.Parameter = name;
                value.Value           = overrideValue;
                value.Resolved        = true;
                value.RuntimeOverride = true;
            }
        }
        if (entity.HasComponent<PoseDriverComponent>())
            for (auto& [name, entry] : drivers.PoseOverrides)
            {
                auto end   = values.begin() + next;
                auto found = std::find_if(values.begin(), end, [&name = name](auto& p) { return p.Parameter == name; });
                if (found == end)
                {
                    if (values.size() == next)
                        values.emplace_back();
                    found            = values.begin() + next++;
                    found->Parameter = name;
                    found->Value     = {};
                    found->Resolved  = false;
                }
                found->Value[0] = entry.first + (entry.second || !found->Resolved ? 0 : found->Value[0]);
                found->Resolved = found->RuntimeOverride = true;
            }
        values.resize(next);
        for (auto it = drivers.SlotValues.begin(); it != drivers.SlotValues.end();)
        {
            if (!drivers.SlotOverrides.count(it->first))
                it = drivers.SlotValues.erase(it);
            else
                ++it;
        }
        for (const auto& [slot, overrides] : drivers.SlotOverrides)
        {
            auto& output = drivers.SlotValues[slot];
            if (!output)
                output = CreateRef<InstanceMaterialParameters>();
            *output = values;
            for (const auto& [name, v] : overrides)
            {
                auto found =
                    std::find_if(output->begin(), output->end(), [&name = name](const auto& p) {
                        return p.Parameter == name;
                    });
                InstanceMaterialParameter parameter {name, v, true, true};
                if (found == output->end())
                    output->push_back(parameter);
                else
                    *found = parameter;
            }
        }
    }

    void Scene::SetWorldTransform(Entity entity, const glm::mat4& world)
    {
        const Entity    parent = GetParent(entity);
        const glm::mat4 local  = parent ? glm::inverse(GetWorldTransform(parent)) * world : world;
        entity.PatchComponent<TransformComponent>([&](auto& transform) {
            // The TRS fields must still describe the reflection after a position edit
            // invalidates the exact matrix. Keep it on the authored axes when possible.
            glm::vec3 signs(1);
            if (glm::determinant(glm::mat3(local)) < 0)
            {
                signs = glm::sign(transform.Scale);
                if (signs.x * signs.y * signs.z != -1)
                    signs = {-1, 1, 1};
            }
            Math::DecomposeTransform(glm::scale(local, signs), transform.Position, transform.Rotation, transform.Scale);
            transform.Scale *= signs;
            // The existing matrix override is general local-transform storage despite
            // its historical Imported* names. It also preserves shear from inverse-parent
            // multiplication. Editing a TRS field invalidates the override in GetTransform().
            transform.ImportedMatrix   = local;
            transform.ImportedPosition = transform.Position;
            transform.ImportedRotation = transform.Rotation;
            transform.ImportedScale    = transform.Scale;
        });
    }

    namespace
    {
        template<typename T>
        void CopyComponent(Entity source, Entity target)
        {
            if (source.HasComponent<T>())
            {
                if (target.HasComponent<T>())
                    target.SetComponent<T>(source.GetComponent<T>());
                else
                    target.AddComponent<T>(source.GetComponent<T>());
            }
        }

        // The same reference fields live on expanded entities and in sparse overrides.
        template<class Owner, class T, class Edit>
        void RemapComponent(Entity entity, std::optional<T> Owner::*, Edit edit)
        {
            if (entity.HasComponent<T>())
                entity.PatchComponent<T>(edit);
        }

        template<class Owner, class T, class Edit>
        void RemapComponent(Owner& owner, std::optional<T> Owner::*member, Edit edit)
        {
            if (auto& value = owner.*member)
                edit(*value);
        }
    } // namespace

    void RemapEntityReferences(Entity clone, const std::function<uint64_t(uint64_t)>& reference,
                               const ScriptSlotMap& slots, bool plugins = true)
    {
        auto components = [&](auto& object) {
            RemapComponent(object, &EntitySnapshot::MaterialDrivers, [&](auto& drivers) {
                for (auto& binding : drivers.Bindings)
                    binding.SourceEntity = reference(binding.SourceEntity);
            });
            RemapComponent(object, &EntitySnapshot::Timeline, [&](auto& timeline) {
                for (auto& [binding, id] : timeline.Bindings)
                    id = reference(id);
            });
            RemapComponent(object, &EntitySnapshot::Video, [&](auto& video) {
                video.ClockEntity = reference(video.ClockEntity);
            });
            RemapComponent(object, &EntitySnapshot::Animator, [&](auto& animator) {
                animator.ClockEntity = reference(animator.ClockEntity);
                for (auto& joint : animator.JointEntities)
                    joint = reference(joint);
                if (auto& controller = animator.InlineController)
                {
                    for (auto& ik : controller->TwoBoneConstraints)
                    {
                        ik.Target.Entity = reference(ik.Target.Entity);
                        ik.PoleEntity = reference(ik.PoleEntity);
                    }
                    for (auto& ik : controller->LookAtConstraints)
                        ik.Target.Entity = reference(ik.Target.Entity);
                }
            });
            RemapComponent(object, &EntitySnapshot::Camera, [&](auto& component) {
                auto& camera = component.SceneCamera;
                if (auto post = camera.GetPostProcessOverride())
                {
                    post->DepthOfField.FocusTarget = reference(post->DepthOfField.FocusTarget);
                    camera.SetPostProcessOverride(post);
                }
            });
        };
        auto deformation = [&](MeshDeformation& stack) {
            for (auto& deformer : stack.Stack)
                deformer.Entity = reference(deformer.Entity);
        };
        auto fields = [&](auto& object) {
            auto update = [&](auto& value) { value.RemapEntities(reference); };
            RemapComponent(object, &PrefabNodeOverride::IK, update);
            RemapComponent(object, &PrefabNodeOverride::PoseDrivers, update);
            RemapComponent(object, &PrefabNodeOverride::AimConstraint, update);
            RemapComponent(object, &PrefabNodeOverride::MultiParentConstraint, update);
            RemapComponent(object, &PrefabNodeOverride::SurfaceAnchor, update);
            RemapComponent(object, &PrefabNodeOverride::Vehicle, update);
            RemapComponent(object, &PrefabNodeOverride::Cloth, update);
            RemapComponent(object, &PrefabNodeOverride::SpringBone, update);
            RemapComponent(object, &PrefabNodeOverride::Joint, [&](auto& joint) {
                joint.BodyA = reference(joint.BodyA);
                joint.BodyB = reference(joint.BodyB);
            });
            RemapComponent(object, &PrefabNodeOverride::Scripts, [&](auto& scripts) {
                scripts.RemapEntities(reference);
                RemapScriptSlots(scripts, slots);
            });
        };
        auto overrides = [&](auto&& self, auto& changes) -> void {
            for (auto& [key, change] : changes)
            {
                fields(change);
                if (change.Deformation)
                    deformation(*change.Deformation);
                if (change.Components)
                {
                    auto values = std::make_shared<EntitySnapshot>(*change.Components);
                    components(*values);
                    change.Components = std::move(values);
                }
                self(self, change.Nested);
            }
        };
        components(clone);
        fields(clone);
        if (clone.HasComponent<MeshComponent>())
            clone.PatchComponent<MeshComponent>([&](auto& mesh) { deformation(mesh.Deformation); });
        if (clone.HasComponent<PrefabInstanceComponent>())
        {
            auto& instance = clone.GetComponent<PrefabInstanceComponent>();
            overrides(overrides, instance.Overrides);
            if (instance.Expanded)
                instance.AppliedOverrides = instance.Overrides;
        }
        if (!plugins)
            return;
        for (const auto& entry : ComponentRegistry::Runtime().Entries())
            if (entry.RemapEntities && entry.Has(clone))
                entry.RemapEntities(clone, reference);
    }

    void VisitEntityReferences(Entity entity, const std::function<uint64_t(uint64_t)>& reference,
                               bool plugins, bool attachments)
    {
        if (attachments && entity.HasComponent<PrefabAttachmentComponent>())
        {
            auto& link = entity.GetComponent<PrefabAttachmentComponent>();
            link.Instance = reference(link.Instance);
            for (auto& id : link.Ancestors)
                id = reference(id);
        }
        RemapEntityReferences(entity, reference, {}, plugins);
    }

    Entity Scene::CopyEntity(Entity source, Entity parent, Entity before)
    {
        Entity copy = CreateEntity(source.GetComponent<TagComponent>().Tag);
        copy.GetComponent<TagComponent>().Tag = source.GetComponent<TagComponent>().Tag;
        CopyComponent<TransformComponent>(source, copy);
        CopyComponent<CameraComponent>(source, copy);
        CopyComponent<TextComponent>(source, copy);
        CopyComponent<UIScreenComponent>(source, copy);
        CopyComponent<UIWorldComponent>(source, copy);
        CopyComponent<LineComponent>(source, copy);
        CopyComponent<TrailComponent>(source, copy);
        CopyComponent<SortingGroupComponent>(source, copy);
        CopyComponent<SpriteMaskComponent>(source, copy);
        CopyComponent<SpriteRendererComponent>(source, copy);
        CopyComponent<SpriteAnimatorComponent>(source, copy);
        if (copy.HasComponent<SpriteAnimatorComponent>())
        {
            auto& animator = copy.GetComponent<SpriteAnimatorComponent>();
            animator.Player.reset();
            animator.TimelineSprite = {};
        }
        CopyComponent<MeshComponent>(source, copy);
        CopyComponent<EditableMeshComponent>(source, copy);
        CopyComponent<AnimatorComponent>(source, copy);
        CopyComponent<IKComponent>(source, copy);
        CopyComponent<PoseDriverComponent>(source, copy);
        CopyComponent<AimConstraintComponent>(source, copy);
        CopyComponent<MultiParentConstraintComponent>(source, copy);
        CopyComponent<SurfaceAnchorComponent>(source, copy);
        CopyComponent<ShapeKeysComponent>(source, copy);
        CopyComponent<MaterialParameterDriversComponent>(source, copy);
        CopyComponent<TimelinePlayerComponent>(source, copy);
        CopyComponent<VideoPlayerComponent>(source, copy);
        CopyComponent<ActiveComponent>(source, copy);
        CopyComponent<RigidBodyComponent>(source, copy);
        CopyComponent<BoxColliderComponent>(source, copy);
        CopyComponent<SphereColliderComponent>(source, copy);
        CopyComponent<CapsuleColliderComponent>(source, copy);
        CopyComponent<MeshColliderComponent>(source, copy);
        CopyComponent<CharacterControllerComponent>(source, copy);
        CopyComponent<JointComponent>(source, copy);
        CopyComponent<SpringBoneComponent>(source, copy);
        CopyComponent<GeometryCacheComponent>(source, copy);
        CopyComponent<ClothComponent>(source, copy);
        CopyComponent<MotionColliderComponent>(source, copy);
        CopyComponent<WindZoneComponent>(source, copy);
        CopyComponent<ForceFieldComponent>(source, copy);
        CopyComponent<RagdollComponent>(source, copy);
        CopyComponent<ParticleSystemComponent>(source, copy);
        CopyComponent<VehicleComponent>(source, copy);

        CopyComponent<AudioSourceComponent>(source, copy);
        CopyComponent<MusicSetPlayerComponent>(source, copy);
        CopyComponent<AudioListenerComponent>(source, copy);
        CopyComponent<AudioReverbZoneComponent>(source, copy);
        if (source.HasComponent<PrefabInstanceComponent>())
        {
            auto instance     = source.GetComponent<PrefabInstanceComponent>();
            auto newSlots = [&](auto&& self, auto& overrides) -> void {
                for (auto& [key, change] : overrides)
                {
                    if (change.Scripts)
                        for (auto& entry : change.Scripts->Entries)
                            if (!entry.Patch)
                                entry.InstanceID = UUID();
                    self(self, change.Nested);
                }
            };
            newSlots(newSlots, instance.Overrides);
            instance.Expanded = false;
            instance.GeneratedInstance = false;
            instance.Nodes.clear();
            instance.SubmissionOrder = 0;
            copy.AddComponent<PrefabInstanceComponent>(std::move(instance));
        }
        CopyComponent<DirLightComponent>(source, copy);
        CopyComponent<PointLightComponent>(source, copy);
        CopyComponent<ReflectionProbeComponent>(source, copy);
        CopyComponent<VolumeComponent>(source, copy);
        CopyComponent<IrradianceVolumeComponent>(source, copy);
        CopyComponent<SpotLightComponent>(source, copy);
        CopyComponent<AreaLightComponent>(source, copy);
        CopyComponent<Light2DComponent>(source, copy);
        CopyComponent<ShadowCaster2DComponent>(source, copy);
        CopyComponent<FogVolumeComponent>(source, copy);
        CopyComponent<ScriptComponent>(source, copy);
        CopyComponent<MissingPluginComponents>(source, copy);
        if (copy.HasComponent<ScriptComponent>())
            for (auto& entry : copy.GetComponent<ScriptComponent>().Entries)
                entry.InstanceID = UUID();
        for (const auto& entry : ComponentRegistry::Runtime().Entries())
            if (entry.Serialize && entry.Has(source))
                entry.Deserialize(copy, entry.Serialize(source));
        SetParent(copy, parent, before, false);
        if (copy.HasComponent<PrefabInstanceComponent>())
            ExpandPrefab(copy);
        for (Entity child : GetChildren(source))
            if (!child.HasComponent<PrefabOwnedComponent>())
                CopyEntity(child, copy, {});
        // Each nested instance owns its own generated subtree. Expand from the
        // same ready products before pairing children and remapping references.
        auto additions = [&](auto&& self, Entity original, Entity target) -> void {
            const auto& instance = original.GetComponent<PrefabInstanceComponent>();
            for (const auto& [key, state] : instance.Nodes)
            {
                auto part = GetEntityByUUID(PrefabEntityUUID(original.GetUUID(), key));
                auto clone = GetEntityByUUID(PrefabEntityUUID(target.GetUUID(), key));
                if (!part || !clone)
                    continue;
                if (part.HasComponent<PrefabInstanceComponent>() && clone.HasComponent<PrefabInstanceComponent>())
                {
                    const auto& nested = part.GetComponent<PrefabInstanceComponent>();
                    auto& copied = clone.GetComponent<PrefabInstanceComponent>();
                    copied.Source = nested.Source;
                    copied.Definition = nested.Definition;
                    copied.MeshSources = nested.MeshSources;
                    if (nested.Expanded && ExpandPrefab(clone))
                        self(self, part, clone);
                }
                for (auto child : GetChildren(part))
                    if (!child.HasComponent<PrefabOwnedComponent>())
                        CopyEntity(child, clone, {});
            }
        };
        if (source.HasComponent<PrefabInstanceComponent>())
            additions(additions, source, copy);
        return copy;
    }

    Entity Scene::DuplicateEntity(Entity entity)
    {
        const auto copies = DuplicateEntities({entity});
        return copies.empty() ? Entity {} : copies.front();
    }

    std::vector<Entity> Scene::DuplicateEntities(const std::vector<Entity>& entities)
    {
        CapturePrefabOverrides();
        std::vector<Entity> copies;
        std::unordered_map<UUID, UUID> remap;
        auto                           pair = [&](auto&& self, Entity source, Entity target) -> void {
            remap.emplace(source.GetUUID(), target.GetUUID());
            const auto children = GetChildren(target);
            size_t     ordinary = 0;
            for (auto child : GetChildren(source))
            {
                Entity copied;
                if (child.HasComponent<PrefabOwnedComponent>())
                {
                    const auto& owner = child.GetComponent<PrefabOwnedComponent>();
                    auto        root  = remap.find(owner.Instance);
                    if (root != remap.end())
                        copied = GetEntityByUUID(PrefabEntityUUID(root->second, owner.NodeKey));
                }
                else
                {
                    while (ordinary < children.size() && children[ordinary].HasComponent<PrefabOwnedComponent>())
                        ++ordinary;
                    if (ordinary < children.size())
                        copied = children[ordinary++];
                }
                if (copied)
                    self(self, child, copied);
            }
        };
        for (Entity entity : entities)
        {
            const Entity parent = GetParent(entity);
            const auto& siblings = parent ? parent.GetComponent<RelationshipComponent>().Children : m_RootOrder;
            const auto at = std::find(siblings.begin(), siblings.end(), entity.GetUUID());
            const Entity next = at != siblings.end() && at + 1 != siblings.end() ? GetEntityByUUID(*(at + 1)) : Entity {};
            copies.push_back(CopyEntity(entity, parent, next));
            pair(pair, entity, copies.back());
        }
        // Keep the set of objects we can edit separate from the IDs that can be
        // referenced. A removed part acquires its deterministic ID only on restore.
        const auto live = remap;
        ScriptSlotMap slots;
        auto indexScripts = [&](UUID target, const ScriptComponent& original, const ScriptComponent& copy) {
            for (size_t i = 0; i < original.Entries.size() && i < copy.Entries.size(); ++i)
                slots[{target, original.Entries[i].InstanceID}] = copy.Entries[i].InstanceID;
        };
        auto indexOverrides = [&](auto&& self, UUID from, UUID to, const auto& original, const auto& copied) -> void {
            for (const auto& [key, change] : original)
            {
                const auto source = PrefabEntityUUID(from, key);
                const auto target = PrefabEntityUUID(to, key);
                remap.emplace(source, target);
                if (auto found = copied.find(key); found != copied.end())
                {
                    const auto& clone = found->second;
                    if (change.Scripts && clone.Scripts)
                        indexScripts(target, *change.Scripts, *clone.Scripts);
                    self(self, source, target, change.Nested, clone.Nested);
                }
            }
        };
        for (const auto& [source, target] : live)
        {
            auto original = GetEntityByUUID(source);
            auto clone = GetEntityByUUID(target);
            if (original.HasComponent<ScriptComponent>() && clone.HasComponent<ScriptComponent>())
                indexScripts(target, original.GetComponent<ScriptComponent>(), clone.GetComponent<ScriptComponent>());
            if (clone.HasComponent<PrefabInstanceComponent>() && !clone.HasComponent<PrefabOwnedComponent>())
            {
                const auto& prefab = original.GetComponent<PrefabInstanceComponent>();
                VisitPrefabPartKeys(*this, original, [&](UUID owner, const std::string& key) {
                    remap.emplace(PrefabEntityUUID(owner, key), PrefabEntityUUID(remap.at(owner), key));
                });
                indexOverrides(indexOverrides, source, target, prefab.Overrides,
                               clone.GetComponent<PrefabInstanceComponent>().Overrides);
            }
        }
        auto reference = [&](uint64_t id) {
            const auto found = remap.find(UUID(id));
            return found == remap.end() ? id : uint64_t(found->second);
        };
        for (const auto& [source, target] : live)
        {
            auto original = GetEntityByUUID(source);
            auto clone = GetEntityByUUID(target);
            if (original.HasComponent<PrefabAttachmentComponent>())
            {
                auto link = original.GetComponent<PrefabAttachmentComponent>();
                if (remap.count(link.Instance))
                {
                    auto& ancestors = link.Ancestors;
                    ancestors.erase(ancestors.begin(),
                                    std::find_if(ancestors.begin(), ancestors.end(), [&](UUID id) { return remap.count(id); }));
                    link.Instance = reference(link.Instance);
                    for (auto& ancestor : link.Ancestors)
                        ancestor = reference(ancestor);
                }
                else if (GetParent(clone) != GetParent(original))
                    link.Instance = 0; // The selected part became an ordinary entity.
                if (link.Instance)
                {
                    if (clone.HasComponent<PrefabAttachmentComponent>())
                        clone.SetComponent(link);
                    else
                        clone.AddComponent<PrefabAttachmentComponent>(link);
                }
            }
            RemapEntityReferences(clone, reference, slots);
            clone.QueuePrefabEdit();
        }
        // Expansion already copied the authored defaults. Only persisted edits
        // need to be read back after the entire forest has been remapped.
        for (const auto& [source, target] : live)
        {
            auto clone = GetEntityByUUID(target);
            m_DeferredPrefabNodes.erase(clone);
            if (clone.HasComponent<PrefabInstanceComponent>())
            {
                auto& link = clone.GetComponent<PrefabInstanceComponent>();
                RefreshPrefabFieldValues(*this, target, link.Overrides);
                link.AppliedOverrides = link.Overrides;
            }
        }
        CapturePrefabOverrides();
        return copies;
    }

    Entity Scene::GetEntityByUUID(UUID uuid) const
    {
        if (m_EntityMap.find(uuid) != m_EntityMap.end())
        {
            return m_EntityMap.at(uuid);
        }
        return {};
    }

    void Scene::OnRuntimeStart(const SceneRuntimeOptions& options)
    {
        if (m_PhysicsWorld)
            return;
        if (auto error = LoadAll())
            throw std::runtime_error(error->Message);
        BeginRuntime(options);
    }

    void Scene::BeginRuntime(const SceneRuntimeOptions& options)
    {
        auto loadRequests = TrackLoadRequests();
        if (m_PhysicsWorld)
            return;
        Clock = {};
        m_PendingDestroy.clear();
        ScriptLines.clear();
        RestoreSpringBoneTransforms();
        ResetSecondaryMotion();
        m_RuntimeOptions = options;
        UpdatePrefabs();
        m_PhysicsAccumulator = 0;
        m_PhysicsPaused = m_PhysicsSingleStep = false;
        m_IKPreviewPhysics.reset();
        m_PhysicsWorld                        = std::make_unique<PhysicsWorld>(*this, GetPhysicsSettings());
        SynchronizePhysics2D();
        m_VideoPlayers.clear();
        StartRuntimeEntities(false);
    }

    void Scene::StartRuntimeEntities(bool switching)
    {
        auto requests = TrackLoadRequests();
        StartAudio();
        if (switching)
            m_VfxWorld->Tick(0);
        else
            m_VfxWorld->Start();
        if (m_RuntimeOptions.RunScripts && ScriptEngine::IsInitialized())
        {
            if (switching)
                ScriptEngine::BindScene(this);
            else
                ScriptEngine::OnRuntimeStart(this);
        }
        const bool springBones = !m_Registry.view<SpringBoneComponent>().empty() ||
                                 !m_Registry.view<ClothComponent>().empty() ||
                                 !m_Registry.view<RagdollComponent>().empty();
        if (springBones)
            UpdateAnimations(0);
        m_PhysicsWorld->CaptureRagdollTargets(0);
        std::vector<UUID> timelines;
        for (auto h : m_Registry.view<TimelinePlayerComponent>())
            if (!m_Continuing.count(h))
                timelines.push_back(m_Registry.get<IDComponent>(h).ID);
        for (auto id : timelines)
            if (auto e = GetEntityByUUID(id);
                e && e.GetComponent<TimelinePlayerComponent>().PlayOnStart && PrepareTimeline(e))
            {
                auto player = e.GetComponent<TimelinePlayerComponent>().Player;
                player->Play();
            }
        for (auto handle : m_Registry.view<VideoPlayerComponent>())
            if (!m_Continuing.count(handle) && m_Registry.get<VideoPlayerComponent>(handle).PlayOnStart)
                PlayVideo(Entity {handle, this});
        UpdateVideoPlayers(0);
        if (springBones)
        {
            UpdateSpringBones(0);
            UpdateCloth(0);
        }
    }

    void Scene::DestroyNativeScriptInstances()
    {
        const auto                      view = m_Registry.view<NativeScriptComponent>();
        const std::vector<entt::entity> scripts(view.begin(), view.end());
        for (const auto handle : scripts)
            if (m_Registry.valid(handle))
                if (auto* script = m_Registry.try_get<NativeScriptComponent>(handle))
                    script->DestroyInstance();
    }

    void Scene::OnRuntimeStop()
    {
        m_Persistent.clear();
        for (auto h : m_Registry.view<SpriteAnimatorComponent>())
        {
            auto& a = m_Registry.get<SpriteAnimatorComponent>(h);
            a.Player.reset();
            a.TimelineSprite = {};
        }
        RuntimePath.clear();
        m_VideoPlayers.clear();
        ResetTransformConstraints();
        m_VfxWorld->Clear();
        RestoreSpringBoneTransforms();
        ResetSecondaryMotion();
        m_RuntimeOptions = {};
        m_PhysicsWorld2D.reset();
        m_PhysicsWorld.reset();
        m_PhysicsAccumulator = 0;
        m_PhysicsPaused = m_PhysicsSingleStep = false;
        ScriptLines.clear();
        GetDebugDraw().BeginFrame();
        std::vector<Ref<TimelinePlayer>> players;
        for (auto h : m_Registry.view<TimelinePlayerComponent>())
            if (auto p = m_Registry.get<TimelinePlayerComponent>(h).Player)
                players.push_back(p);
        for (auto& p : players)
            p->Stop();
        StopAudio();
        for (auto handle : m_Registry.view<PrefabInstanceComponent>())
            if (m_Registry.get<PrefabInstanceComponent>(handle).Authored)
                m_DirtyPrefabs.insert(handle);
        DestroyNativeScriptInstances();
        if (ScriptEngine::GetSceneContext() == this)
            ScriptEngine::OnRuntimeEnd();
        for (auto h : m_Registry.view<TrailComponent>())
        {
            auto& trail = m_Registry.get<TrailComponent>(h);
            trail.History.clear();
            trail.Recording = false;
        }
        m_RenderWorld->Pictures.reset();
        m_RenderWorld->m_UIRecords.clear();
        if (!m_Registry.view<SpringBoneComponent>().empty() || !m_Registry.view<ClothComponent>().empty() ||
            !m_Registry.view<RagdollComponent>().empty())
        {
            const bool preview = m_SpringBonePreview;
            SetSpringBonePreviewEnabled(false);
            m_SpringBonePreview = preview;
        }
    }

    uint32_t Scene::EffectiveRenderLayers(Entity entity) const
    {
        for (; entity; entity = GetParent(entity))
            if (entity.HasComponent<TransformComponent>())
                if (uint32_t mask = entity.GetComponent<TransformComponent>().RenderLayers)
                    return mask;
        return 1;
    }

    PictureSettings Scene::GetPicture() const { return PictureOverride.value_or(KansFileSystem::Picture()); }

    Kans::Entity Scene::GetCameraEntity()
    {
        auto view = m_Registry.view<CameraComponent>();
        for (auto entity : view)
        {
            auto [cameraCMP] = view.get(entity);
            if (cameraCMP.Primary && IsEntityActive(Entity {entity, this}))
            {
                return {entity, this};
            }
        }
        return {};
    }

    // To use entt use the call back function we should implement the function advance
    template<typename T>
    void Scene::OnComponentAdd(Entity entity, T& component)
    {
        static_assert(sizeof(T) == 0);
    }

    template<>
    KANS_API void Scene::OnComponentAdd<RigidBodyComponent>(Entity, RigidBodyComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<BoxColliderComponent>(Entity, BoxColliderComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<SphereColliderComponent>(Entity, SphereColliderComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<CapsuleColliderComponent>(Entity, CapsuleColliderComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<MeshColliderComponent>(Entity, MeshColliderComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<CharacterControllerComponent>(Entity, CharacterControllerComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<SpringBoneComponent>(Entity, SpringBoneComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<GeometryCacheComponent>(Entity, GeometryCacheComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<ClothComponent>(Entity, ClothComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<MotionColliderComponent>(Entity, MotionColliderComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<JointComponent>(Entity, JointComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<ForceFieldComponent>(Entity, ForceFieldComponent&)
    {}
    void Scene::UpdateVfxPreview(float delta, glm::vec3 camera)
    {
        UpdatePrefabs();
        m_VfxWorld->Tick(delta, true, camera);
    }
    template<>
    KANS_API void Scene::OnComponentAdd<ParticleSystemComponent>(Entity, ParticleSystemComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<RagdollComponent>(Entity, RagdollComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<VehicleComponent>(Entity, VehicleComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<WindZoneComponent>(Entity, WindZoneComponent&)
    {}

    template<>
    KANS_API void Scene::OnComponentAdd<AudioSourceComponent>(Entity, AudioSourceComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<MusicSetPlayerComponent>(Entity, MusicSetPlayerComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<AudioListenerComponent>(Entity, AudioListenerComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<AudioReverbZoneComponent>(Entity, AudioReverbZoneComponent&)
    {
        const auto count = m_Registry.view<AudioReverbZoneComponent>().size();
        if (count > m_AudioZones.capacity())
            m_AudioZones.reserve(std::max(count, 2 * m_AudioZones.capacity()));
    }

    template<>
    KANS_API void Scene::OnComponentAdd<MaterialParameterDriversComponent>(Entity, MaterialParameterDriversComponent&)
    {}

    template<>
    KANS_API void Scene::OnComponentAdd<AimConstraintComponent>(Entity, AimConstraintComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<MultiParentConstraintComponent>(Entity, MultiParentConstraintComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<SurfaceAnchorComponent>(Entity, SurfaceAnchorComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<PoseDriverComponent>(Entity, PoseDriverComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<IKComponent>(Entity, IKComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<ShapeKeysComponent>(Entity, ShapeKeysComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<TimelinePlayerComponent>(Entity, TimelinePlayerComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<ActiveComponent>(Entity entity, ActiveComponent&)
    {
        DirtySubtree(entity);
    }
    template<>
    KANS_API void Scene::OnComponentAdd<ModelPoseComponent>(Entity, ModelPoseComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<AnimatorComponent>(Entity, AnimatorComponent& component)
    {
        component.InstanceID = UUID();
    }

    template<>
    KANS_API void Scene::OnComponentAdd<CameraComponent>(Entity entity, CameraComponent& component)
    {
        // Copies arrive here too: a constrained camera keeps the ratio it was given.
        if (!component.FixedAspectRatio && m_ViewportWidth > 0 && m_ViewportHeight > 0)
            component.SceneCamera.SetViewportSize(m_ViewportWidth, m_ViewportHeight);
    }

    template<>
    KANS_API void Scene::OnComponentAdd<TransformComponent>(Entity entity, TransformComponent& component)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<UIScreenComponent>(Entity, UIScreenComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<UIWorldComponent>(Entity, UIWorldComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<TextComponent>(Entity, TextComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<MeshComponent>(Entity entity, MeshComponent& component)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<EditableMeshComponent>(Entity entity, EditableMeshComponent& component)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<BoundsComponent>(Entity entity, BoundsComponent& component)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<PrefabOwnedComponent>(Entity entity, PrefabOwnedComponent& component)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<PrefabAttachmentComponent>(Entity entity, PrefabAttachmentComponent& component)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<PrefabInstanceComponent>(Entity entity, PrefabInstanceComponent& component)
    {
        if (!component.SubmissionOrder)
            component.SubmissionOrder = m_NextSubmissionOrder++;
        else
            m_NextSubmissionOrder = std::max(m_NextSubmissionOrder, component.SubmissionOrder + 1);
    }
    template<>
    KANS_API void Scene::OnComponentAdd<TagComponent>(Entity entity, TagComponent& component)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<NativeScriptComponent>(Entity entity, NativeScriptComponent& component)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<LineComponent>(Entity, LineComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<TrailComponent>(Entity, TrailComponent& trail)
    {
        trail.History.clear();
        trail.Recording = false;
    }
    template<>
    KANS_API void Scene::OnComponentAdd<SortingGroupComponent>(Entity, SortingGroupComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<SpriteMaskComponent>(Entity, SpriteMaskComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<SpriteAnimatorComponent>(Entity, SpriteAnimatorComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<SpriteRendererComponent>(Entity entity, SpriteRendererComponent& component)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<DirLightComponent>(Entity entity, DirLightComponent& component)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<PointLightComponent>(Entity entity, PointLightComponent& component)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<ReflectionProbeComponent>(Entity entity, ReflectionProbeComponent& component)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<VolumeComponent>(Entity entity, VolumeComponent& component)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<IrradianceVolumeComponent>(Entity entity, IrradianceVolumeComponent& component)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<SpotLightComponent>(Entity entity, SpotLightComponent& component)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<FogVolumeComponent>(Entity entity, FogVolumeComponent& component)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<Light2DComponent>(Entity, Light2DComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<ShadowCaster2DComponent>(Entity, ShadowCaster2DComponent&)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<AreaLightComponent>(Entity entity, AreaLightComponent& component)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<IDComponent>(Entity entity, IDComponent& component)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<ScriptComponent>(Entity entity, ScriptComponent& component)
    {}
    template<>
    KANS_API void Scene::OnComponentAdd<RelationshipComponent>(Entity entity, RelationshipComponent& component)
    {}
} // namespace Kans
