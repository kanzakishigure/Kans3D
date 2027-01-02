#include "kspch.h"
#include "Kans3D/Tiles/TileSet.h"
#include "Kans3D/Physics/TwoD/PhysicsComponents2D.h"
#include "ScriptAgent.h"
#include <future>
#include "Kans3D/Asset/Importer/Texture/TextureSource.h"
#include "Kans3D/Asset/Runtime/MaterialShaderInterface.h"
#include "Kans3D/Asset/Runtime/MeshCalculation.h"
#include "Kans3D/Asset/Runtime/MeshData.h"
#include "Kans3D/Asset/Runtime/ModelData.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Asset/Runtime/TextureBlocks.h"
#include "Kans3D/Core/Application.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/Input/Input.h"
#include "Kans3D/Geometry/EditableMesh.h"
#include "Kans3D/Physics/PhysicsWorld.h"
#include "Kans3D/Project/PlayerSettings.h"
#include "Kans3D/RHI/Backend.h"
#include "Kans3D/Renderer/Camera/PictureCamera.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Scene/Prefab/AuthoredPrefab.h"
#include "Kans3D/Scene/Components/SortingOrder.h"
#include "Kans3D/Scene/Components/Components.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/UI/UIInstance.h"
#include "Kans3D/VFX/VfxWorld.h"
#include "Kans3D/Video/WebPicture.h"
#include "ScriptAnimation.h"
#include "ScriptAudio.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "ScriptInput.h"
#include "ScriptPhysics.h"
#include "ScriptTimeline.h"
#include "ScriptUI.h"
#include "ScriptVfx.h"

namespace Kans
{
#include "ScriptPictures.inl"
    namespace
    {
        Entity Resolve(uint64_t id)
        {
            auto* scene = ScriptEngine::GetSceneContext();
            return scene ? scene->GetEntityByUUID(id) : Entity {};
        }
#include "Kans3D/Script/Scene/ScriptScene.inl"
        void KANS_SCRIPT_CALL NativeLog(int32_t level, const char* message) noexcept
        {
            try
            {
                if (level == 2)
                {
                    CORE_ERROR("{}", message);
                }
                else if (level == 1)
                {
                    CORE_WARN("{}", message);
                }
                else
                {
                    CORE_INFO("{}", message);
                }
            }
            catch (...)
            {}
        }
        int32_t KANS_SCRIPT_CALL HasComponent(uint64_t id, uint32_t type) noexcept
        {
            try
            {
                auto entity = Resolve(id);
                if (!entity)
                    return 0;
                switch (Scripting::ComponentType(type))
                {
                    case Scripting::ComponentType::RigidBodyComponent:
                        return entity.HasComponent<RigidBodyComponent>();
                    case Scripting::ComponentType::RigidBody2DComponent:
                        return entity.HasComponent<RigidBody2DComponent>();
                    case Scripting::ComponentType::BoxCollider2DComponent:
                        return entity.HasComponent<BoxCollider2DComponent>();
                    case Scripting::ComponentType::CircleCollider2DComponent:
                        return entity.HasComponent<CircleCollider2DComponent>();
                    case Scripting::ComponentType::CapsuleCollider2DComponent:
                        return entity.HasComponent<CapsuleCollider2DComponent>();
                    case Scripting::ComponentType::PolygonCollider2DComponent:
                        return entity.HasComponent<PolygonCollider2DComponent>();
                    case Scripting::ComponentType::EdgeCollider2DComponent:
                        return entity.HasComponent<EdgeCollider2DComponent>();
                    case Scripting::ComponentType::Area2DComponent:
                        return entity.HasComponent<Area2DComponent>();
                    case Scripting::ComponentType::Joint2DComponent:
                        return entity.HasComponent<Joint2DComponent>();
                    case Scripting::ComponentType::CharacterController2DComponent:
                        return entity.HasComponent<CharacterController2DComponent>();
                    case Scripting::ComponentType::BoxColliderComponent:
                        return entity.HasComponent<BoxColliderComponent>();
                    case Scripting::ComponentType::SphereColliderComponent:
                        return entity.HasComponent<SphereColliderComponent>();
                    case Scripting::ComponentType::CapsuleColliderComponent:
                        return entity.HasComponent<CapsuleColliderComponent>();
                    case Scripting::ComponentType::MeshColliderComponent:
                        return entity.HasComponent<MeshColliderComponent>();
                    case Scripting::ComponentType::CharacterControllerComponent:
                        return entity.HasComponent<CharacterControllerComponent>();
                    case Scripting::ComponentType::JointComponent:
                        return entity.HasComponent<JointComponent>();
                    case Scripting::ComponentType::SpringBoneComponent:
                        return entity.HasComponent<SpringBoneComponent>();
                    case Scripting::ComponentType::ClothComponent:
                        return entity.HasComponent<ClothComponent>();
                    case Scripting::ComponentType::MotionColliderComponent:
                        return entity.HasComponent<MotionColliderComponent>();
                    case Scripting::ComponentType::ParticleSystemComponent:
                        return entity.HasComponent<ParticleSystemComponent>();
                    case Scripting::ComponentType::RagdollComponent:
                        return entity.HasComponent<RagdollComponent>();
                    case Scripting::ComponentType::VehicleComponent:
                        return entity.HasComponent<VehicleComponent>();
                    case Scripting::ComponentType::ForceFieldComponent:
                        return entity.HasComponent<ForceFieldComponent>();
                    case Scripting::ComponentType::WindZoneComponent:
                        return entity.HasComponent<WindZoneComponent>();
                    case Scripting::ComponentType::TimelinePlayerComponent:
                        return entity.HasComponent<TimelinePlayerComponent>();
                    case Scripting::ComponentType::AudioSourceComponent:
                        return entity.HasComponent<AudioSourceComponent>();
                    case Scripting::ComponentType::MusicSetPlayerComponent:
                        return entity.HasComponent<MusicSetPlayerComponent>();
                    case Scripting::ComponentType::AnimatorComponent:
                        return entity.HasComponent<AnimatorComponent>();
                    case Scripting::ComponentType::TransformComponent:
                        return entity.HasComponent<TransformComponent>();
                    case Scripting::ComponentType::MaterialComponent:
                        return 0; // Retired native component.
                    case Scripting::ComponentType::DirLightComponent:
                        return entity.HasComponent<DirLightComponent>();
                    case Scripting::ComponentType::PointLightComponent:
                        return entity.HasComponent<PointLightComponent>();
                    case Scripting::ComponentType::SpotLightComponent:
                        return entity.HasComponent<SpotLightComponent>();
                    case Scripting::ComponentType::Light2DComponent:
                        return entity.HasComponent<Light2DComponent>();
                    case Scripting::ComponentType::ShadowCaster2DComponent:
                        return entity.HasComponent<ShadowCaster2DComponent>();
                    case Scripting::ComponentType::AreaLightComponent:
                        return entity.HasComponent<AreaLightComponent>();
                    case Scripting::ComponentType::MeshComponent:
                        return entity.HasComponent<EditableMeshComponent>() || entity.HasComponent<MeshComponent>();
                    case Scripting::ComponentType::VideoPlayerComponent:
                        return entity.HasComponent<VideoPlayerComponent>();
                    case Scripting::ComponentType::VolumeComponent:
                        return entity.HasComponent<VolumeComponent>();
                    case Scripting::ComponentType::ReflectionProbeComponent:
                        return entity.HasComponent<ReflectionProbeComponent>();
                    case Scripting::ComponentType::IrradianceVolumeComponent:
                        return entity.HasComponent<IrradianceVolumeComponent>();
                    case Scripting::ComponentType::FogVolumeComponent:
                        return entity.HasComponent<FogVolumeComponent>();
                    case Scripting::ComponentType::IKComponent:
                        return entity.HasComponent<IKComponent>();
                    case Scripting::ComponentType::ShapeKeysComponent:
                        return entity.HasComponent<ShapeKeysComponent>();
                    case Scripting::ComponentType::AimConstraintComponent:
                        return entity.HasComponent<AimConstraintComponent>();
                    case Scripting::ComponentType::MultiParentConstraintComponent:
                        return entity.HasComponent<MultiParentConstraintComponent>();
                    case Scripting::ComponentType::PoseDriverComponent:
                        return entity.HasComponent<PoseDriverComponent>();
                    case Scripting::ComponentType::SurfaceAnchorComponent:
                        return entity.HasComponent<SurfaceAnchorComponent>();
                    case Scripting::ComponentType::AudioListenerComponent:
                        return entity.HasComponent<AudioListenerComponent>();
                    case Scripting::ComponentType::AudioReverbZoneComponent:
                        return entity.HasComponent<AudioReverbZoneComponent>();
                    case Scripting::ComponentType::GeometryCacheComponent:
                        return entity.HasComponent<GeometryCacheComponent>();
                    case Scripting::ComponentType::MaterialParameterDriversComponent:
                        return entity.HasComponent<MaterialParameterDriversComponent>();
                    case Scripting::ComponentType::CameraComponent:
                        return entity.HasComponent<CameraComponent>();
                    case Scripting::ComponentType::TextComponent:
                        return entity.HasComponent<TextComponent>();
                    case Scripting::ComponentType::LineComponent:
                        return entity.HasComponent<LineComponent>();
                    case Scripting::ComponentType::TrailComponent:
                        return entity.HasComponent<TrailComponent>();
                    case Scripting::ComponentType::TilemapComponent:
                        return entity.HasComponent<TilemapComponent>();
                    case Scripting::ComponentType::SpriteAnimatorComponent:
                        return entity.HasComponent<SpriteAnimatorComponent>();
                    case Scripting::ComponentType::SortingGroupComponent:
                        return entity.HasComponent<SortingGroupComponent>();
                    case Scripting::ComponentType::SpriteMaskComponent:
                        return entity.HasComponent<SpriteMaskComponent>();
                    case Scripting::ComponentType::SpriteRendererComponent:
                        return entity.HasComponent<SpriteRendererComponent>();
                    case Scripting::ComponentType::UIScreenComponent:
                        return entity.HasComponent<UIScreenComponent>();
                    case Scripting::ComponentType::UIWorldComponent:
                        return entity.HasComponent<UIWorldComponent>();
                    case Scripting::ComponentType::ScriptComponent:
                        return entity.HasComponent<ScriptComponent>();
                }
            }
            catch (...)
            {}
            return 0;
        }
        void KANS_SCRIPT_CALL NativeGetTranslation(uint64_t id, Scripting::Vector3* out) noexcept
        {
            *out = {};
            try
            {
                if (auto entity = Resolve(id); entity && entity.HasComponent<TransformComponent>())
                {
                    auto v = entity.GetComponent<TransformComponent>().Position;
                    *out   = {v.x, v.y, v.z};
                }
            }
            catch (...)
            {}
        }
        void KANS_SCRIPT_CALL NativeSetTranslation(uint64_t id, const Scripting::Vector3* v) noexcept
        {
            try
            {
                if (auto entity = Resolve(id); entity && entity.HasComponent<TransformComponent>())
                    ScriptAgent::SetTranslation(entity, {v->X, v->Y, v->Z});
            }
            catch (...)
            {}
        }
        void KANS_SCRIPT_CALL NativeGetRotation(uint64_t id, Scripting::Vector3* out) noexcept
        {
            *out = {};
            try
            {
                if (auto entity = Resolve(id); entity && entity.HasComponent<TransformComponent>())
                {
                    auto v = entity.GetComponent<TransformComponent>().Rotation;
                    *out   = {v.x, v.y, v.z};
                }
            }
            catch (...)
            {}
        }
        void KANS_SCRIPT_CALL NativeSetRotation(uint64_t id, const Scripting::Vector3* v) noexcept
        {
            try
            {
                if (auto entity = Resolve(id); entity && entity.HasComponent<TransformComponent>())
                    ScriptAgent::SetRotation(entity, {v->X, v->Y, v->Z});
            }
            catch (...)
            {}
        }
        void KANS_SCRIPT_CALL SetMaterialParameter(uint64_t id, const char* name, const float* value) noexcept
        {
            try
            {
                auto entity = Resolve(id);
                if (!entity || !name || !value)
                    return;
                auto&                      drivers = entity.HasComponent<MaterialParameterDriversComponent>() ?
                                                         entity.GetComponent<MaterialParameterDriversComponent>() :
                                                         entity.AddComponent<MaterialParameterDriversComponent>();
                const std::array<float, 4> v {value[0], value[1], value[2], value[3]};
                for (auto& entry : drivers.Overrides)
                    if (entry.first == name)
                    {
                        entry.second = v;
                        return;
                    }
                drivers.Overrides.emplace_back(name, v);
            }
            catch (...)
            {}
        }
        void KANS_SCRIPT_CALL ClearMaterialParameter(uint64_t id, const char* name) noexcept
        {
            try
            {
                auto entity = Resolve(id);
                if (!entity || !name || !entity.HasComponent<MaterialParameterDriversComponent>())
                    return;
                auto& overrides = entity.GetComponent<MaterialParameterDriversComponent>().Overrides;
                overrides.erase(std::remove_if(overrides.begin(),
                                               overrides.end(),
                                               [&](const auto& entry) { return entry.first == name; }),
                                overrides.end());
            }
            catch (...)
            {}
        }
        int32_t KANS_SCRIPT_CALL GetMaterialParameter(uint64_t id, const char* name, float* out) noexcept
        {
            if (!out)
                return 0;
            std::fill_n(out, 4, 0.0f);
            try
            {
                auto entity = Resolve(id);
                if (!entity || !name || !entity.HasComponent<MaterialParameterDriversComponent>())
                    return 0;
                ScriptEngine::GetSceneContext()->UpdateMaterialParameterDrivers(entity);
                const auto& values = *entity.GetComponent<MaterialParameterDriversComponent>().Values;
                // Match the renderer: the last resolved binding with this name wins.
                for (auto value = values.rbegin(); value != values.rend(); ++value)
                    if (value->Resolved && value->Parameter == name)
                    {
                        std::copy(value->Value.begin(), value->Value.end(), out);
                        return 1;
                    }
            }
            catch (...)
            {}
            return 0;
        }
        int32_t KANS_SCRIPT_CALL KeyPressed(int32_t key) noexcept
        {
            try
            {
                return ScriptInput::Held(key);
            }
            catch (...)
            {
                return 0;
            }
        }
    } // namespace
    void ScriptAgent::SetTranslation(Entity entity, const glm::vec3& value)
    {
        entity.PatchComponent<TransformComponent>([&](auto& transform) { transform.Position = value; });
        if (auto* scene = ScriptEngine::GetSceneContext(); scene && scene->GetPhysicsWorld())
            scene->GetPhysicsWorld()->NotifyTransformChanged(entity, true);
    }
    void ScriptAgent::SetRotation(Entity entity, const glm::vec3& value)
    {
        entity.PatchComponent<TransformComponent>([&](auto& transform) { transform.Rotation = value; });
        if (auto* scene = ScriptEngine::GetSceneContext(); scene && scene->GetPhysicsWorld())
            scene->GetPhysicsWorld()->NotifyTransformChanged(entity, true);
    }
    Scripting::NativeApi ScriptAgent::CreateApi()
    {
        Scripting::NativeApi api {Scripting::ApiVersion,
                                  sizeof(Scripting::NativeApi),
                                  &NativeLog,
                                  &HasComponent,
                                  &NativeGetTranslation,
                                  &NativeSetTranslation,
                                  &NativeGetRotation,
                                  &NativeSetRotation,
                                  &KeyPressed,
                                  &SetMaterialParameter,
                                  &ClearMaterialParameter,
                                  &GetMaterialParameter};
        api.SceneCall = &SceneCall;
        api.AgentCall = &ScriptEngine::AgentCall;
        ScriptUI::Install(api);
        ScriptAnimation::Install(api);
        ScriptTimeline::Install(api);
        ScriptPhysics::Install(api);
        ScriptAudio::Install(api);
        ScriptVfx::Install(api);
        ScriptInput::Install(api);
        return api;
    }
} // namespace Kans
