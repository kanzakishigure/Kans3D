#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <map>
#include <optional>
#include <string>
#include <vector>
#include "Kans3D/Renderer/Camera/Picture.h"
#include "Kans3D/Scene/Components/Components.h"
#include "Kans3D/Scene/Environment/EnvironmentSettings.h"

namespace YAML
{
    class Node;
}
namespace Kans
{
    class Entity;
    struct MissingPluginComponents
    {
        // Component name -> original owner and opaque serialized text.
        std::map<std::string, std::pair<std::string, std::string>> Values;
    };
    void ReadPluginComponents(Entity entity, const YAML::Node& plugins);

    // In-memory copy of a scene's editable state, for undo/redo. Entities keep
    // their UUIDs, so references and selections survive a restore. Runtime-only
    // state (native scripts) is not captured.
    struct EntitySnapshot
    {
        std::map<std::string, std::string>     PluginComponents;
        std::optional<MissingPluginComponents> MissingPlugins;
        UUID                                   ID = 0;
        std::string                            Tag;
        TransformComponent                     Transform;
        RelationshipComponent                  Relationship;
        std::optional<TextComponent>           Text;
        std::optional<UIScreenComponent>       UIScreen;
        std::optional<UIWorldComponent>        UIWorld;
        std::optional<CameraComponent>         Camera;
        std::optional<LineComponent>           Line;
        std::optional<TrailComponent>          Trail;
        std::optional<SortingGroupComponent>   SortingGroup;
        std::optional<SpriteMaskComponent>     SpriteMask;
        std::optional<SpriteRendererComponent> Sprite;
        std::optional<SpriteAnimatorComponent> SpriteAnimator;
        std::optional<MeshComponent>           Model; // Mesh state; name retained for SceneHistory component labels.
        std::optional<EditableMeshComponent>   Editable;
        std::optional<PrefabInstanceComponent> Prefab;
        std::optional<AnimatorComponent>       Animator;
        std::optional<TimelinePlayerComponent> Timeline;
        std::optional<VideoPlayerComponent>    Video;
        std::optional<ActiveComponent>         Active;
        std::optional<IKComponent>             IK;
        std::optional<PoseDriverComponent>     PoseDrivers;
        std::optional<AimConstraintComponent>  AimConstraint;
        std::optional<MultiParentConstraintComponent>           MultiParentConstraint;
        std::optional<SurfaceAnchorComponent>           SurfaceAnchor;
        std::optional<ShapeKeysComponent>      ShapeKeys;
        std::optional<MaterialParameterDriversComponent> MaterialDrivers;
        std::optional<AudioSourceComponent>              AudioSource;
        std::optional<MusicSetPlayerComponent>           MusicSet;
        std::optional<AudioListenerComponent>            AudioListener;
        std::optional<AudioReverbZoneComponent>          AudioReverbZone;
        std::optional<PrefabAttachmentComponent>         PrefabParent;
        std::optional<DirLightComponent>                 DirLight;
        std::optional<PointLightComponent>               PointLight;
        std::optional<ReflectionProbeComponent>                ReflectionProbe;
        std::optional<VolumeComponent>                Volume;
        std::optional<IrradianceVolumeComponent>                IrradianceVolume;
        std::optional<SpotLightComponent>                SpotLight;
        std::optional<Light2DComponent>                         Light2D;
        std::optional<ShadowCaster2DComponent>                  ShadowCaster2D;
        std::optional<AreaLightComponent>                AreaLight;
        std::optional<FogVolumeComponent>                FogVolume;
        std::optional<ScriptComponent>                   Script;
        std::optional<RigidBodyComponent>                RigidBody;
        std::optional<BoxColliderComponent>              BoxCollider;
        std::optional<SphereColliderComponent>           SphereCollider;
        std::optional<CapsuleColliderComponent>          CapsuleCollider;
        std::optional<MeshColliderComponent>             MeshCollider;
        std::optional<ForceFieldComponent>               ForceField;
        std::optional<RagdollComponent>                  Ragdoll;
        std::optional<ParticleSystemComponent>           Particles;
        std::optional<VehicleComponent>                  Vehicle;
        std::optional<WindZoneComponent>                 GlobalWind;
        std::optional<CharacterControllerComponent>      CharacterController;
        std::optional<GeometryCacheComponent>                   GeometryCache;
        std::optional<ClothComponent>                    Cloth;
        std::optional<SpringBoneComponent>               SpringBone;
        std::optional<MotionColliderComponent>           MotionCollider;
        std::optional<JointComponent>                    Joint;
    };

    // Component-level prefab edits share the ordinary snapshot and scene codecs.
    // Transform, mesh, scripts and legacy override fields have their own merge rules.
    template<class F>
    void VisitPrefabComponents(F visit)
    {
        visit("TextComponent", &EntitySnapshot::Text);
        visit("CameraComponent", &EntitySnapshot::Camera);
        visit("SpriteAnimatorComponent", &EntitySnapshot::SpriteAnimator);
        visit("LineComponent", &EntitySnapshot::Line);
        visit("TrailComponent", &EntitySnapshot::Trail);
        visit("SortingGroupComponent", &EntitySnapshot::SortingGroup);
        visit("SpriteMaskComponent", &EntitySnapshot::SpriteMask);
        visit("SpriteRendererComponent", &EntitySnapshot::Sprite);
        visit("ActiveComponent", &EntitySnapshot::Active);
        visit("AnimatorComponent", &EntitySnapshot::Animator);
        visit("ShapeKeysComponent", &EntitySnapshot::ShapeKeys);
        visit("MaterialParameterDriversComponent", &EntitySnapshot::MaterialDrivers);
        visit("TimelinePlayerComponent", &EntitySnapshot::Timeline);
        visit("VideoPlayerComponent", &EntitySnapshot::Video);
        visit("AudioListenerComponent", &EntitySnapshot::AudioListener);
        visit("DirLightComponent", &EntitySnapshot::DirLight);
        visit("PointLightComponent", &EntitySnapshot::PointLight);
        visit("SpotLightComponent", &EntitySnapshot::SpotLight);
        visit("Light2DComponent", &EntitySnapshot::Light2D);
        visit("ShadowCaster2DComponent", &EntitySnapshot::ShadowCaster2D);
        visit("AreaLightComponent", &EntitySnapshot::AreaLight);
        visit("FogVolumeComponent", &EntitySnapshot::FogVolume);
    }

    void CapturePartComponents(Entity part, const EntitySnapshot* base, PrefabNodeOverride& change);
    void ApplyPartComponents(Entity part, const EntitySnapshot* base, const PrefabNodeOverride* change);
    bool SameOverrides(const std::map<std::string, PrefabNodeOverride>& a,
                       const std::map<std::string, PrefabNodeOverride>& b);

    class Scene;
    // Compare card values without copying the hierarchy or expanded prefab caches.
    KANS_API EntitySnapshot CaptureComponentValues(Entity entity);
    KANS_API EntitySnapshot CaptureEntity(const Scene& scene, UUID id);

    struct SceneSnapshot
    {
        std::optional<PictureSettings>     PictureOverride;
        PostProcessSettings                PostProcess;
        std::vector<AssetID>               MaterialParameterCollections;
        std::string                        Name;
        std::optional<EnvironmentSettings> Environment;
        std::vector<UUID>                  RootOrder;
        std::vector<EntitySnapshot>        Entities; // Ordered by UUID.

        KANS_API const EntitySnapshot* Find(UUID id) const;
    };

    KANS_API bool operator==(const EntitySnapshot& a, const EntitySnapshot& b);
    KANS_API bool operator==(const SceneSnapshot& a, const SceneSnapshot& b);
    inline bool operator!=(const SceneSnapshot& a, const SceneSnapshot& b) { return !(a == b); }
} // namespace Kans
