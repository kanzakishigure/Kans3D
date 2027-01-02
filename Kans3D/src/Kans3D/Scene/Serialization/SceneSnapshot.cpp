#include "kspch.h"
#include "SceneSnapshot.h"
#include "Kans3D/Physics/TwoD/PhysicsWorld2D.h"
#include <algorithm>
#include "Kans3D/Physics/Scene/PhysicsEquality.h"
#include "Kans3D/Physics/PhysicsWorld.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "Kans3D/Scene/Components/ComponentRegistry.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Scene.h"

namespace Kans
{
    namespace
    {
        bool Same(const TransformComponent& a, const TransformComponent& b)
        {
            return a.RenderLayers == b.RenderLayers && a.CastWhenHidden == b.CastWhenHidden &&
                   a.SortingLayer == b.SortingLayer && a.SortingOrder == b.SortingOrder &&
                   a.SortingGroup == b.SortingGroup && a.SortByCentre == b.SortByCentre &&
                   a.SortingOverride == b.SortingOverride && a.MaskInteraction == b.MaskInteraction &&
                   a.SortingAxis == b.SortingAxis && a.RenderMobility == b.RenderMobility && a.Position == b.Position &&
                   a.Rotation == b.Rotation && a.Scale == b.Scale && a.GetTransform() == b.GetTransform();
        }
        bool Same(const RelationshipComponent& a, const RelationshipComponent& b)
        {
            return a.Parent == b.Parent && a.Children == b.Children;
        }
        bool Same(const CameraComponent& a, const CameraComponent& b)
        {
            auto& x = const_cast<SceneCamera&>(a.SceneCamera);
            auto& y = const_cast<SceneCamera&>(b.SceneCamera);
            return a.RenderLayers == b.RenderLayers && a.Order == b.Order && a.Clear == b.Clear &&
                   a.ClearColour == b.ClearColour && a.Rectangle == b.Rectangle && a.Draw == b.Draw &&
                   a.PostEffects == b.PostEffects && a.FullQuality == b.FullQuality && a.Output == b.Output &&
                   a.Primary == b.Primary && a.FixedAspectRatio == b.FixedAspectRatio &&
                   x.GetProjectionType() == y.GetProjectionType() &&
                   x.GetPerspectiveVerticalFOV() == y.GetPerspectiveVerticalFOV() &&
                   x.GetPerspectiveNearClip() == y.GetPerspectiveNearClip() &&
                   x.GetPerspectiveFarClip() == y.GetPerspectiveFarClip() &&
                   x.GetOrthographicSize() == y.GetOrthographicSize() &&
                   x.GetOrthographicNearClip() == y.GetOrthographicNearClip() &&
                   x.GetOrthographicFarClip() == y.GetOrthographicFarClip() &&
                   x.GetPostProcessOverride() == y.GetPostProcessOverride() &&
                   x.GetAntiAliasing() == y.GetAntiAliasing() && x.GetUpscaling() == y.GetUpscaling() &&
                   // A free aspect ratio follows the viewport; resizing it is not an edit.
                   (!a.FixedAspectRatio || x.GetAspectRatio() == y.GetAspectRatio());
        }
        bool Same(const LineComponent& a, const LineComponent& b) { return a == b; }
        bool Same(const TrailComponent& a, const TrailComponent& b) { return a == b; }
        bool Same(const SpriteAnimatorComponent& a, const SpriteAnimatorComponent& b) { return a == b; }
        bool Same(const SortingGroupComponent& a, const SortingGroupComponent& b) { return a == b; }
        bool Same(const SpriteMaskComponent& a, const SpriteMaskComponent& b) { return a == b; }
        bool Same(const SpriteRendererComponent& a, const SpriteRendererComponent& b) { return a == b; }
        bool Same(const ProductModelComponent& a, const ProductModelComponent& b)
        {
            return a.Model == b.Model && a.Overrides.size() == b.Overrides.size() &&
                   std::equal(
                       a.Overrides.begin(), a.Overrides.end(), b.Overrides.begin(), [](const auto& x, const auto& y) {
                           return x.Authored == y.Authored && x.Replacement == y.Replacement;
                       });
        }
        bool Same(const UIScreenComponent& a, const UIScreenComponent& b) { return a == b; }
        bool Same(const UIWorldComponent& a, const UIWorldComponent& b) { return a == b; }
        bool Same(const TextComponent& a, const TextComponent& b) { return a == b; }
        bool Same(const MeshComponent& a, const MeshComponent& b) { return a == b; }
        bool Same(const EditableMeshComponent& a, const EditableMeshComponent& b) { return a == b; }
        bool Same(const PrefabAttachmentComponent& a, const PrefabAttachmentComponent& b)
        {
            return a.Instance == b.Instance && a.NodeKey == b.NodeKey && a.Ancestors == b.Ancestors;
        }
        bool Same(const PrefabInstanceComponent& a, const PrefabInstanceComponent& b)
        {
            if (a.Prefab != b.Prefab || a.SubmissionOrder != b.SubmissionOrder || a.SceneryMobility != b.SceneryMobility ||
                a.LegacyPending.has_value() != b.LegacyPending.has_value() ||
                (a.LegacyPending && !Same(*a.LegacyPending, *b.LegacyPending)) ||
                a.Overrides.size() != b.Overrides.size())
                return false;
            return SameOverrides(a.Overrides, b.Overrides);
        }
        bool Same(const DirLightComponent& a, const DirLightComponent& b) { return a == b; }
        bool Same(const PointLightComponent& a, const PointLightComponent& b) { return a == b; }
        bool Same(const ReflectionProbeComponent& a, const ReflectionProbeComponent& b) { return a == b; }
        bool Same(const VolumeComponent& a, const VolumeComponent& b) { return a == b; }
        bool Same(const IrradianceVolumeComponent& a, const IrradianceVolumeComponent& b) { return a == b; }
        bool Same(const SpotLightComponent& a, const SpotLightComponent& b) { return a == b; }
        bool Same(const FogVolumeComponent& a, const FogVolumeComponent& b) { return a == b; }
        bool Same(const Light2DComponent& a, const Light2DComponent& b) { return a == b; }
        bool Same(const ShadowCaster2DComponent& a, const ShadowCaster2DComponent& b) { return a == b; }
        bool Same(const AreaLightComponent& a, const AreaLightComponent& b) { return a == b; }
        bool Same(const AudioSourceComponent& a, const AudioSourceComponent& b) { return a == b; }
        bool Same(const MusicSetPlayerComponent& a, const MusicSetPlayerComponent& b) { return a == b; }
        bool Same(const AudioListenerComponent& a, const AudioListenerComponent& b) { return a == b; }
        bool Same(const AudioReverbZoneComponent& a, const AudioReverbZoneComponent& b) { return a == b; }
        bool Same(const MaterialParameterDriversComponent& a, const MaterialParameterDriversComponent& b)
        {
            return a.Bindings.size() == b.Bindings.size() &&
                   std::equal(
                       a.Bindings.begin(), a.Bindings.end(), b.Bindings.begin(), [](const auto& x, const auto& y) {
                           return x.Parameter == y.Parameter && x.SourceEntity == y.SourceEntity &&
                                  x.Quantity == y.Quantity;
                       });
        }
        bool Same(const AnimatorComponent& a, const AnimatorComponent& b) { return a == b; }
        bool Same(const TimelinePlayerComponent& a, const TimelinePlayerComponent& b) { return a == b; }
        bool Same(const VideoPlayerComponent& a, const VideoPlayerComponent& b) { return a == b; }
        bool Same(const ActiveComponent& a, const ActiveComponent& b) { return a == b; }
        bool Same(const AimConstraintComponent& a, const AimConstraintComponent& b) { return a == b; }
        bool Same(const MultiParentConstraintComponent& a, const MultiParentConstraintComponent& b) { return a == b; }
        bool Same(const SurfaceAnchorComponent& a, const SurfaceAnchorComponent& b) { return a == b; }
        bool Same(const PoseDriverComponent& a, const PoseDriverComponent& b) { return a == b; }
        bool Same(const IKComponent& a, const IKComponent& b) { return a == b; }
        bool Same(const ShapeKeysComponent& a, const ShapeKeysComponent& b) { return a == b; }
        bool Same(const RigidBodyComponent& a, const RigidBodyComponent& b) { return a == b; }
        bool Same(const BoxColliderComponent& a, const BoxColliderComponent& b) { return a == b; }
        bool Same(const SphereColliderComponent& a, const SphereColliderComponent& b) { return a == b; }
        bool Same(const CapsuleColliderComponent& a, const CapsuleColliderComponent& b) { return a == b; }
        bool Same(const MeshColliderComponent& a, const MeshColliderComponent& b) { return a == b; }
        bool Same(const ForceFieldComponent& a, const ForceFieldComponent& b) { return a == b; }
        bool Same(const RagdollComponent& a, const RagdollComponent& b) { return a == b; }
        bool Same(const ParticleSystemComponent& a, const ParticleSystemComponent& b) { return a == b; }
        bool Same(const VehicleComponent& a, const VehicleComponent& b) { return a == b; }
        bool Same(const WindZoneComponent& a, const WindZoneComponent& b) { return a == b; }
        bool Same(const CharacterControllerComponent& a, const CharacterControllerComponent& b) { return a == b; }
        bool Same(const JointComponent& a, const JointComponent& b) { return a == b; }
        bool Same(const GeometryCacheComponent& a, const GeometryCacheComponent& b) { return a == b; }
        bool Same(const ClothComponent& a, const ClothComponent& b) { return a == b; }
        bool Same(const SpringBoneComponent& a, const SpringBoneComponent& b) { return a == b; }
        bool Same(const MotionColliderComponent& a, const MotionColliderComponent& b) { return a == b; }
        bool Same(const ScriptComponent& a, const ScriptComponent& b) { return a == b; }

        template<typename T>
        bool Same(const std::optional<T>& a, const std::optional<T>& b)
        {
            return a.has_value() == b.has_value() && (!a || Same(*a, *b));
        }

        template<typename T>
        void Capture(Entity entity, std::optional<T>& slot)
        {
            if (entity.HasComponent<T>())
                slot = entity.GetComponent<T>();
        }

        template<typename T>
        void Restore(Entity entity, const std::optional<T>& slot)
        {
            if (slot)
                entity.AddComponent<T>(*slot);
        }
    } // namespace

    void CapturePartComponents(Entity part, const EntitySnapshot* base, PrefabNodeOverride& change)
    {
        std::shared_ptr<EntitySnapshot> edits;
        change.RemovedComponents.clear();
        VisitPrefabComponents([&](const char* name, auto member) {
            using Slot = std::decay_t<decltype(base->*member)>;
            using T = typename Slot::value_type;
            if (!part.HasComponent<T>())
            {
                if (base && (base->*member))
                    change.RemovedComponents.emplace_back(name);
                return;
            }
            const auto& value = part.GetComponent<T>();
            if constexpr (std::is_same_v<T, AnimatorComponent>)
                if (part.HasComponent<PrefabInstanceComponent>() &&
                    part.GetComponent<PrefabInstanceComponent>().IsGeneratedAnimator(value))
                    return;
            if (base && (base->*member) && Same(value, *(base->*member)))
                return;
            if (!edits)
                edits = std::make_shared<EntitySnapshot>();
            (*edits).*member = value;
        });
        for (const auto& entry : ComponentRegistry::Runtime().Entries())
            if (entry.Serialize && entry.Has(part))
            {
                if (!edits)
                    edits = std::make_shared<EntitySnapshot>();
                edits->PluginComponents.emplace(entry.Name, entry.Serialize(part));
            }
        if (part.HasComponent<MissingPluginComponents>())
        {
            if (!edits)
                edits = std::make_shared<EntitySnapshot>();
            Capture(part, edits->MissingPlugins);
        }
        change.Components = std::move(edits);
    }

    void ApplyPartComponents(Entity part, const EntitySnapshot* base, const PrefabNodeOverride* change)
    {
        const auto* edits = change ? change->Components.get() : nullptr;
        if (part.HasComponent<MissingPluginComponents>())
            part.RemoveComponent<MissingPluginComponents>();
        if (edits)
            Restore(part, edits->MissingPlugins);
        VisitPrefabComponents([&](const char* name, auto member) {
            using Slot = std::decay_t<decltype(base->*member)>;
            using T = typename Slot::value_type;
            const T* value = base && (base->*member) ? &*(base->*member) : nullptr;
            if (edits && (edits->*member))
                value = &*(edits->*member);
            if (change && std::find(change->RemovedComponents.begin(), change->RemovedComponents.end(), name) !=
                              change->RemovedComponents.end())
                value = nullptr;
            if (value)
            {
                if (!part.HasComponent<T>())
                    part.AddComponent<T>(*value);
                else if (!Same(part.GetComponent<T>(), *value))
                    part.SetComponent<T>(*value);
            }
            else if (part.HasComponent<T>())
            {
                if constexpr (std::is_same_v<T, AnimatorComponent>)
                    if (part.HasComponent<PrefabInstanceComponent>() &&
                        part.GetComponent<PrefabInstanceComponent>().IsGeneratedAnimator(part.GetComponent<T>()))
                        return;
                part.RemoveComponent<T>();
            }
        });
        for (const auto& entry : ComponentRegistry::Runtime().Entries())
            if (entry.Serialize && entry.Deserialize)
            {
                if (edits && edits->PluginComponents.count(entry.Name))
                    entry.Deserialize(part, edits->PluginComponents.at(entry.Name));
                else if (entry.Has(part))
                    entry.Remove(part);
            }
    }

    const EntitySnapshot* SceneSnapshot::Find(UUID id) const
    {
        const auto found = std::lower_bound(
            Entities.begin(), Entities.end(), id, [](const EntitySnapshot& e, UUID value) { return e.ID < value; });
        return found != Entities.end() && found->ID == id ? &*found : nullptr;
    }

    bool operator==(const EntitySnapshot& a, const EntitySnapshot& b)
    {
        // The rest of an authored root is a projection of its current product.
        // Retain it for recovery, but compare only placement and persisted changes.
        if (a.Prefab && b.Prefab && a.Prefab->Authored && b.Prefab->Authored)
            return a.ID == b.ID && a.Transform.Position == b.Transform.Position &&
                   a.Transform.Rotation == b.Transform.Rotation && Same(a.Relationship,b.Relationship) &&
                   Same(a.PrefabParent,b.PrefabParent) && Same(a.Prefab,b.Prefab);
        return a.MissingPlugins.has_value() == b.MissingPlugins.has_value() &&
               (!a.MissingPlugins || a.MissingPlugins->Values == b.MissingPlugins->Values) &&
               a.PluginComponents == b.PluginComponents && a.ID == b.ID && a.Tag == b.Tag &&
               Same(a.Transform, b.Transform) && Same(a.Relationship, b.Relationship) && Same(a.Camera, b.Camera) &&
               Same(a.Line, b.Line) && Same(a.Trail, b.Trail) && Same(a.SpriteAnimator, b.SpriteAnimator) &&
               Same(a.SortingGroup, b.SortingGroup) && Same(a.SpriteMask, b.SpriteMask) && Same(a.Sprite, b.Sprite) &&
               Same(a.Text, b.Text) && Same(a.UIScreen, b.UIScreen) && Same(a.UIWorld, b.UIWorld) &&
               Same(a.Model, b.Model) && Same(a.Editable, b.Editable) && Same(a.Prefab, b.Prefab) &&
               Same(a.PrefabParent, b.PrefabParent) && Same(a.Animator, b.Animator) && Same(a.IK, b.IK) &&
               Same(a.PoseDrivers, b.PoseDrivers) && Same(a.SurfaceAnchor, b.SurfaceAnchor) &&
               Same(a.MultiParentConstraint, b.MultiParentConstraint) && Same(a.AimConstraint, b.AimConstraint) &&
               Same(a.Timeline, b.Timeline) && Same(a.Video, b.Video) && Same(a.Active, b.Active) &&
               Same(a.ShapeKeys, b.ShapeKeys) && Same(a.MaterialDrivers, b.MaterialDrivers) &&
               Same(a.DirLight, b.DirLight) && Same(a.ReflectionProbe, b.ReflectionProbe) && Same(a.Volume, b.Volume) &&
               Same(a.IrradianceVolume, b.IrradianceVolume) && Same(a.Light2D, b.Light2D) &&
               Same(a.ShadowCaster2D, b.ShadowCaster2D) && Same(a.AreaLight, b.AreaLight) &&
               Same(a.FogVolume, b.FogVolume) && Same(a.SpotLight, b.SpotLight) && Same(a.PointLight, b.PointLight) &&
               Same(a.Script, b.Script) && Same(a.AudioSource, b.AudioSource) &&
               Same(a.AudioListener, b.AudioListener) && Same(a.MusicSet, b.MusicSet) &&
               Same(a.AudioReverbZone, b.AudioReverbZone) && Same(a.RigidBody, b.RigidBody) &&
               Same(a.BoxCollider, b.BoxCollider) && Same(a.SphereCollider, b.SphereCollider) &&
               Same(a.CapsuleCollider, b.CapsuleCollider) && Same(a.MeshCollider, b.MeshCollider) &&
               Same(a.Vehicle, b.Vehicle) && Same(a.Ragdoll, b.Ragdoll) && Same(a.Particles, b.Particles) &&
               Same(a.ForceField, b.ForceField) && Same(a.GlobalWind, b.GlobalWind) &&
               Same(a.CharacterController, b.CharacterController) && Same(a.Joint, b.Joint) &&
               Same(a.SpringBone, b.SpringBone) && Same(a.GeometryCache, b.GeometryCache) && Same(a.Cloth, b.Cloth) &&
               Same(a.MotionCollider, b.MotionCollider);
    }

    bool operator==(const SceneSnapshot& a, const SceneSnapshot& b)
    {
        return a.PictureOverride == b.PictureOverride && a.PostProcess == b.PostProcess && a.Name == b.Name &&
               a.Environment == b.Environment && a.MaterialParameterCollections == b.MaterialParameterCollections &&
               a.RootOrder == b.RootOrder && a.Entities == b.Entities;
    }

    EntitySnapshot CaptureComponentValues(Entity entity)
    {
        EntitySnapshot item;
        item.ID           = entity.GetUUID();
        item.Tag          = entity.GetComponent<TagComponent>().Tag;
        item.Transform    = entity.GetComponent<TransformComponent>();
        Kans::Capture(entity, item.Camera);
        Kans::Capture(entity, item.Text);
        Kans::Capture(entity, item.UIScreen);
        Kans::Capture(entity, item.UIWorld);
        Kans::Capture(entity, item.Line);
        Kans::Capture(entity, item.Trail);
        if (item.Trail)
        {
            item.Trail->History.clear();
            item.Trail->Recording = false;
        }
        Kans::Capture(entity, item.SortingGroup);
        Kans::Capture(entity, item.SpriteMask);
        Kans::Capture(entity, item.Sprite);
        Kans::Capture(entity, item.SpriteAnimator);
        if (item.SpriteAnimator)
        {
            item.SpriteAnimator->Player.reset();
            item.SpriteAnimator->TimelineSprite = {};
        }
        Kans::Capture(entity, item.Model);
        Kans::Capture(entity, item.Editable);
        Kans::Capture(entity, item.Animator);
        Kans::Capture(entity, item.Timeline);
        Kans::Capture(entity, item.Video);
        Kans::Capture(entity, item.Active);
        Kans::Capture(entity, item.IK);
        Kans::Capture(entity, item.PoseDrivers);
        Kans::Capture(entity, item.AimConstraint);
        Kans::Capture(entity, item.MultiParentConstraint);
        Kans::Capture(entity, item.SurfaceAnchor);
        Kans::Capture(entity, item.ShapeKeys);
        Kans::Capture(entity, item.MaterialDrivers);
        Kans::Capture(entity, item.AudioSource);
        Kans::Capture(entity, item.AudioListener);
        Kans::Capture(entity, item.MusicSet);
        Kans::Capture(entity, item.AudioReverbZone);
        Kans::Capture(entity, item.DirLight);
        Kans::Capture(entity, item.PointLight);
        Kans::Capture(entity, item.ReflectionProbe);
        Kans::Capture(entity, item.Volume);
        Kans::Capture(entity, item.IrradianceVolume);
        Kans::Capture(entity, item.SpotLight);
        Kans::Capture(entity, item.Light2D);
        Kans::Capture(entity, item.ShadowCaster2D);
        Kans::Capture(entity, item.AreaLight);
        Kans::Capture(entity, item.FogVolume);
        Kans::Capture(entity, item.Script);
        Kans::Capture(entity, item.RigidBody);
        Kans::Capture(entity, item.BoxCollider);
        Kans::Capture(entity, item.SphereCollider);
        Kans::Capture(entity, item.CapsuleCollider);
        Kans::Capture(entity, item.MeshCollider);
        Kans::Capture(entity, item.GlobalWind);
        Kans::Capture(entity, item.ForceField);
        Kans::Capture(entity, item.Ragdoll);
        Kans::Capture(entity, item.Particles);
        Kans::Capture(entity, item.Vehicle);
        Kans::Capture(entity, item.CharacterController);
        Kans::Capture(entity, item.Joint);
        Kans::Capture(entity, item.SpringBone);
        Kans::Capture(entity, item.GeometryCache);
        Kans::Capture(entity, item.Cloth);
        Kans::Capture(entity, item.MotionCollider);
        Kans::Capture(entity, item.MissingPlugins);

        for (const auto& entry : ComponentRegistry::Runtime().Entries())
            if (entry.Serialize && entry.Has(entity))
                item.PluginComponents.emplace(entry.Name, entry.Serialize(entity));
        return item;
    }

    EntitySnapshot CaptureEntity(const Scene& scene, UUID id)
    {
        auto entity = scene.GetEntityByUUID(id);
        auto item = CaptureComponentValues(entity);
        item.Relationship = entity.GetComponent<RelationshipComponent>();
        Kans::Capture(entity, item.Prefab);
        Kans::Capture(entity, item.PrefabParent);
        if (item.Prefab)
        {
            if (item.Animator && item.Prefab->IsGeneratedAnimator(*item.Animator))
                item.Animator.reset();
            item.Prefab->Expanded = false;
            item.Prefab->Nodes.clear();
        }
        const auto parent = scene.GetParent(entity);
        if (!item.PrefabParent && parent && parent.HasComponent<PrefabOwnedComponent>())
            item.PrefabParent = scene.PrefabAttachment(parent);
        // Attachments wait under the instance root while its products load.
        // Capture their authored parent, independent of that temporary hierarchy.
        if (item.PrefabParent)
            item.Relationship.Parent = Scene::PrefabEntityUUID(item.PrefabParent->Instance, item.PrefabParent->NodeKey);
        auto& children = item.Relationship.Children;
        children.erase(std::remove_if(children.begin(),
                                      children.end(),
                                      [&](UUID child) {
                                          auto e = scene.GetEntityByUUID(child);
                                          return e && (e.HasComponent<PrefabOwnedComponent>() ||
                                                       e.HasComponent<PrefabAttachmentComponent>());
                                      }),
                       children.end());
        return item;
    }

    SceneSnapshot Scene::Capture() const
    {
        KANS_PROFILE_SCOPE("Capture scene snapshot");
        const_cast<Scene*>(this)->UpdatePrefabs();
        const_cast<Scene*>(this)->CapturePrefabOverrides();
        SceneSnapshot snapshot;
        snapshot.Name        = m_Name;
        snapshot.PictureOverride              = PictureOverride;
        snapshot.PostProcess = m_PostProcessSettings;
        snapshot.MaterialParameterCollections = GetMaterialParameterCollections();
        if (m_HasEnvironmentSettings)
            snapshot.Environment = m_EnvironmentSettings;
        snapshot.RootOrder = m_RootOrder;
        // Sort lightweight IDs before capturing. Reallocating and sorting full component
        // snapshots costs several copies of the scene even when most components are absent.
        std::vector<UUID> ids;
        ids.reserve(m_EntityMap.size());
        for (const auto& [id, value] : m_EntityMap)
        {
            Entity entity = value;
            if (entity.HasComponent<PrefabOwnedComponent>())
                continue;
            ids.push_back(id);
        }
        std::sort(ids.begin(), ids.end());
        snapshot.Entities.reserve(ids.size());
        for (UUID id : ids)
            snapshot.Entities.push_back(CaptureEntity(*this, id));
        return snapshot;
    }

    void Scene::Restore(const SceneSnapshot& snapshot)
    {
        ResetTransformConstraints();
        m_PhysicsWorld2D.reset();
        m_PhysicsWorld.reset();
        StopAudio();
        DestroyNativeScriptInstances();
        if (ScriptEngine::GetSceneContext() == this && ScriptEngine::IsInitialized())
            ScriptEngine::OnRuntimeEnd();
        for (const auto& [handle, record] : m_RenderWorld->m_Records)
            m_RenderWorld->Dirty(handle);
        m_SuppressNotifications = true;
        m_Registry.clear();
        m_RenderWorld->m_TextRecords.clear();
        m_RenderWorld->m_UIRecords.clear();
        m_EditableMeshes.clear();
        m_Shapes.clear();
        m_EditableSources.clear();
        m_SuppressNotifications = false;
        m_DirtyPrefabs.clear();
        m_PendingPrefabs.clear();
        m_PrefabLoadErrors.clear();
        m_LoadRequests.Items.clear();
        m_QueuedPrefabProducts.clear();
        m_CapturePrefabNodes.clear();
        m_DeferredPrefabNodes.clear();
        m_DirtyBounds.clear();
        m_EntityMap.clear();
        m_PrefabDependencies.clear();
        m_PrefabAssetUsers.clear();
        m_ChildBounds.clear();
        m_RootOrder.clear();
        m_Persistent.clear();
        AppendSnapshot(snapshot);
    }

    void Scene::AppendSnapshot(const SceneSnapshot& snapshot)
    {
        auto roots = m_RootOrder;
        m_Name = snapshot.Name;
        PictureOverride = snapshot.PictureOverride;
        SetPostProcessSettings(snapshot.PostProcess);
        SetMaterialParameterCollections(snapshot.MaterialParameterCollections);
        if (snapshot.Environment)
            SetEnvironmentSettings(*snapshot.Environment);
        else
            ClearEnvironmentSettings();
        for (const auto& item : snapshot.Entities)
        {
            Entity entity                           = CreateEntityWithID(item.ID, item.Tag, false);
            entity.GetComponent<TagComponent>().Tag = item.Tag;
            entity.SetComponent<TransformComponent>(item.Transform);
            entity.SetComponent<RelationshipComponent>(item.Relationship);
            Kans::Restore(entity, item.Camera);
            Kans::Restore(entity, item.Text);
            Kans::Restore(entity, item.UIScreen);
            Kans::Restore(entity, item.UIWorld);
            Kans::Restore(entity, item.Line);
            Kans::Restore(entity, item.Trail);
            Kans::Restore(entity, item.SortingGroup);
            Kans::Restore(entity, item.SpriteMask);
            Kans::Restore(entity, item.Sprite);
            Kans::Restore(entity, item.SpriteAnimator);
            Kans::Restore(entity, item.Model);
            Kans::Restore(entity, item.Editable);
            Kans::Restore(entity, item.Prefab);
            Kans::Restore(entity, item.IK);
            Kans::Restore(entity, item.PoseDrivers);
            Kans::Restore(entity, item.AimConstraint);
            Kans::Restore(entity, item.MultiParentConstraint);
            Kans::Restore(entity, item.SurfaceAnchor);
            Kans::Restore(entity, item.ShapeKeys);
            if (item.Animator)
                entity.AddComponent<AnimatorComponent>(*item.Animator).InstanceID = item.Animator->InstanceID;
            Kans::Restore(entity, item.Timeline);
            Kans::Restore(entity, item.Video);
            Kans::Restore(entity, item.Active);
            Kans::Restore(entity, item.MaterialDrivers);
            Kans::Restore(entity, item.AudioSource);
            Kans::Restore(entity, item.AudioListener);
            Kans::Restore(entity, item.MusicSet);
            Kans::Restore(entity, item.AudioReverbZone);
            Kans::Restore(entity, item.PrefabParent);
            Kans::Restore(entity, item.DirLight);
            Kans::Restore(entity, item.PointLight);
            Kans::Restore(entity, item.ReflectionProbe);
            Kans::Restore(entity, item.Volume);
            Kans::Restore(entity, item.IrradianceVolume);
            Kans::Restore(entity, item.SpotLight);
            Kans::Restore(entity, item.Light2D);
            Kans::Restore(entity, item.ShadowCaster2D);
            Kans::Restore(entity, item.AreaLight);
            Kans::Restore(entity, item.FogVolume);
            Kans::Restore(entity, item.Script);
            Kans::Restore(entity, item.RigidBody);
            Kans::Restore(entity, item.BoxCollider);
            Kans::Restore(entity, item.SphereCollider);
            Kans::Restore(entity, item.CapsuleCollider);
            Kans::Restore(entity, item.MeshCollider);
            Kans::Restore(entity, item.GlobalWind);
            Kans::Restore(entity, item.ForceField);
            Kans::Restore(entity, item.Ragdoll);
            Kans::Restore(entity, item.Particles);
            Kans::Restore(entity, item.Vehicle);
            Kans::Restore(entity, item.CharacterController);
            Kans::Restore(entity, item.Joint);
            Kans::Restore(entity, item.SpringBone);
            Kans::Restore(entity, item.GeometryCache);
            Kans::Restore(entity, item.Cloth);
            Kans::Restore(entity, item.MotionCollider);
            Kans::Restore(entity, item.MissingPlugins);
            for (const auto& entry : ComponentRegistry::Runtime().Entries())
                if (entry.Serialize)
                {
                    const auto found = item.PluginComponents.find(entry.Name);
                    if (found != item.PluginComponents.end())
                        entry.Deserialize(entity, found->second);
                    else if (entry.Has(entity))
                        entry.Remove(entity);
                }
        }
        roots.insert(roots.end(), snapshot.RootOrder.begin(), snapshot.RootOrder.end());
        m_RootOrder         = std::move(roots);
        m_ReconcilingPrefab = true;
        for (auto handle : m_Registry.view<PrefabAttachmentComponent>())
        {
            Entity entity {handle, this};
            if (!GetParent(entity))
            {
                const auto& attachment = entity.GetComponent<PrefabAttachmentComponent>();
                SetParent(entity, PendingPrefabParent(attachment), {}, false);
            }
        }
        m_ReconcilingPrefab = false;
        UpdatePrefabs();
    }
} // namespace Kans
