#pragma once
#include "Kans3D/Asset/AssetType.h"

namespace Kans::SceneFields
{
    struct AssetField
    {
        const char* Path;
        AssetType   Type;
    };

    // Shared by the scene visitor and the editor field schema. * is a sequence element.
    inline constexpr AssetField Assets[] = {
        {"AnimatorComponent.Controller", AssetType::AnimationController},
        {"AnimatorComponent.Skeleton", AssetType::Skeleton},
        {"AnimatorComponent.RetargetProfile", AssetType::RetargetProfile},
        {"Light2DComponent.Sprite", AssetType::Sprite},
        {"AreaLightComponent.SourceTexture", AssetType::Texture},
        {"AudioSourceComponent.AttenuationAsset", AssetType::AudioAttenuation},
        {"AudioSourceComponent.Clip", AssetType::AudioClip},
        {"AudioSourceComponent.Event", AssetType::AudioEvent},
        {"BoxColliderComponent.Material.Asset", AssetType::PhysicsMaterial},
        {"CameraComponent.Output", AssetType::Texture},
        {"CapsuleColliderComponent.Material.Asset", AssetType::PhysicsMaterial},
        {"ClothComponent.Asset", AssetType::Cloth},
        {"EditableMeshComponent.Materials.*", AssetType::Material},
        {"GeometryCacheComponent.Asset", AssetType::GeometryCache},
        {"IKComponent.Skeleton", AssetType::Skeleton},
        {"MaterialParameterCollections.*", AssetType::MaterialParameterCollection},
        {"MeshColliderComponent.Material.Asset", AssetType::PhysicsMaterial},
        {"MeshColliderComponent.Shape.Mesh", AssetType::StaticMesh},
        {"MeshComponent.Materials.*", AssetType::Material},
        {"MeshComponent.Mesh", AssetType::StaticMesh},
        {"MusicSetPlayerComponent.Asset", AssetType::MusicSet},
        {"ParticleSystemComponent.System", AssetType::VfxSystem},
        {"PostProcess.Bloom.DirtTexture", AssetType::Texture},
        {"PostProcess.ColorGrading.LUT", AssetType::Texture},
        {"PostProcess.Materials.*.Material", AssetType::Material},
        {"PrefabInstanceComponent.Prefab", AssetType::Model},
        {"RagdollComponent.Asset", AssetType::Ragdoll},
        {"ReflectionProbeComponent.Custom", AssetType::Texture},
        {"ShapeKeysComponent.Skeleton", AssetType::Skeleton},
        {"ShapeKeysComponent.Expression", AssetType::Expression},
        {"SphereColliderComponent.Material.Asset", AssetType::PhysicsMaterial},
        {"SpotLightComponent.Cookie", AssetType::Texture},
        {"VehicleComponent.Wheels.*.MaterialFriction.*.Material", AssetType::PhysicsMaterial},
        {"LineComponent.Material", AssetType::Material},
        {"TrailComponent.Material", AssetType::Material},
        {"TilemapComponent.Set", AssetType::TileSet},
        {"TilemapComponent.Material", AssetType::Material},
        {"SpriteAnimatorComponent.Asset", AssetType::SpriteAnimation},
        {"SpriteRendererComponent.Material", AssetType::Material},
        {"SpriteRendererComponent.Sprite", AssetType::Sprite},
        {"SpriteRendererComponent.TextureAsset", AssetType::Texture},
        {"SpriteMaskComponent.Material", AssetType::Material},
        {"SpriteMaskComponent.Sprite", AssetType::Sprite},
        {"SpriteMaskComponent.TextureAsset", AssetType::Texture},
        {"TextComponent.Font", AssetType::Font},
        {"TimelinePlayerComponent.Timeline", AssetType::Timeline},
        {"UIScreenComponent.UI", AssetType::UI},
        {"UIWorldComponent.UI", AssetType::UI},
        {"VideoPlayerComponent.Clip", AssetType::VideoClip},
        {"VideoPlayerComponent.Target", AssetType::Texture},
        {"VolumeComponent.Profile", AssetType::VolumeProfile},
    };
} // namespace Kans::SceneFields
