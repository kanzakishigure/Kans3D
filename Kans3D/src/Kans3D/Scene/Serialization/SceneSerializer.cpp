#include "kspch.h"
#include "SceneSerializer.h"
#include <algorithm>
#include <exception>
#include <limits>
#include <map>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include "Kans3D/Scene/Components/SortingOrder.h"
#include <cmath>
#include <functional>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Animation/AnimationProduct.h"
#include "Kans3D/Animation/ContactTracks.h"
#include "Kans3D/Animation/DeformationProduct.h"
#include "Kans3D/Asset/Runtime/MaterialParameterCollection.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Core/Utilities/YamlFields.h"
#include "Kans3D/Physics/PhysicsSerialization.h"
#include "Kans3D/Renderer/Camera/PictureYaml.h"
#include "Kans3D/UI/UIAsset.h"
#include "Kans3D/Scene/Prefab/AuthoredPrefab.h"
#include "Kans3D/Scene/Components/ComponentRegistry.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Environment/FogFields.h"
#include "Kans3D/Scene/Environment/LightFields.h"
#include "SceneAssetReferences.h"
#include "SceneSnapshot.h"
#include "SceneComponentYaml.h"
#include "SceneLightingYaml.h"

namespace Kans
{
    using namespace SceneYaml;

    const std::initializer_list<const char*>& SceneSerializer::EntityKeys()
    {
        static const std::initializer_list<const char*> keys = {"Entity",
                                                                "Parent",
                                                                "TagComponent",
                                                                "TransformComponent",
                                                                "ProductModelComponent",
                                                                "PrefabInstanceComponent",
                                                                "AnimatorComponent",
                                                                "TimelinePlayerComponent",
                                                                "VideoPlayerComponent",
                                                                "ActiveComponent",
                                                                "IKComponent",
                                                                "PoseDriverComponent",
                                                                "ShapeKeysComponent",
                                                                "MaterialParameterDriversComponent",
                                                                "RigidBody2DComponent",
                                                                "BoxCollider2DComponent",
                                                                "CircleCollider2DComponent",
                                                                "CapsuleCollider2DComponent",
                                                                "PolygonCollider2DComponent",
                                                                "EdgeCollider2DComponent",
                                                                "Area2DComponent",
                                                                "Joint2DComponent",
                                                                "CharacterController2DComponent",
                                                                "RigidBodyComponent",
                                                                "BoxColliderComponent",
                                                                "SphereColliderComponent",
                                                                "CapsuleColliderComponent",
                                                                "MeshColliderComponent",
                                                                "ReflectionProbeComponent",
                                                                "VolumeComponent",
                                                                "IrradianceVolumeComponent",
                                                                "WindZoneComponent",
                                                                "ForceFieldComponent",
                                                                "RagdollComponent",
                                                                "ParticleSystemComponent",
                                                                "VehicleComponent",
                                                                "MotionColliderComponent",
                                                                "GeometryCacheComponent",
                                                                "ClothComponent",
                                                                "AimConstraintComponent",
                                                                "MultiParentConstraintComponent",
                                                                "SurfaceAnchorComponent",
                                                                "SpringBoneComponent",
                                                                "CharacterControllerComponent",
                                                                "JointComponent",
                                                                "AudioSourceComponent",
                                                                "MusicSetPlayerComponent",
                                                                "AudioListenerComponent",
                                                                "AudioReverbZoneComponent",
                                                                "TextComponent",
                                                                "UIScreenComponent",
                                                                "UIWorldComponent",
                                                                "MeshComponent",
                                                                "EditableMeshComponent",
                                                                "PrefabParent",
                                                                "PrefabOwnedComponent",
                                                                "CameraComponent",
                                                                "DirLightComponent",
                                                                "PointLightComponent",
                                                                "SpotLightComponent",
                                                                "Light2DComponent",
                                                                "ShadowCaster2DComponent",
                                                                "AreaLightComponent",
                                                                "FogVolumeComponent",
                                                                "ScriptComponent",
                                                                "LineComponent",
                                                                "TrailComponent",
                                                                "TilemapComponent",
                                                                "SpriteAnimatorComponent",
                                                                "SortingGroupComponent",
                                                                "SpriteMaskComponent",
                                                                "SpriteRendererComponent",
                                                                "PluginComponents"};
        return keys;
    }

    namespace SceneYaml
    {
        void               Require(bool valid, const char* message)
        {
            if (!valid)
                throw std::runtime_error(message);
        }

        void Keys(const YAML::Node& node, std::initializer_list<const char*> allowed)
        {
            Require(node.IsMap(), "Invalid Scene mapping");
            YamlFields::Check(node, allowed);
        }
        std::string Text(const YAML::Node& node)
        {
            Require(node.IsScalar(), "Missing Scene string");
            auto value = node.as<std::string>();
            Require(value.size() <= 4096 && value.find('\0') == std::string::npos, "Invalid Scene string");
            return value;
        }
        float Number(const YAML::Node& node)
        {
            Require(node.IsScalar(), "Missing Scene number");
            auto value = node.as<float>();
            Require(std::isfinite(value), "Non-finite Scene number");
            return value;
        }

        uint64_t UInt(const YAML::Node& node)
        {
            Require(node.IsScalar(), "Missing Scene integer");
            auto value = node.Scalar();
            Require(!value.empty() && value.size() <= 20 &&
                        std::all_of(value.begin(), value.end(), [](char c) { return c >= '0' && c <= '9'; }),
                    "Invalid unsigned Scene integer");
            return node.as<uint64_t>();
        }
        uint32_t SceneIndex(const YAML::Node& node)
        {
            auto value = UInt(node);
            Require(value <= UINT32_MAX, "Scene index overflow");
            return uint32_t(value);
        }
        glm::vec3 Vec3(const YAML::Node& node)
        {
            Require(node.IsSequence() && node.size() == 3, "Invalid Scene vec3");
            return {Number(node[0]), Number(node[1]), Number(node[2])};
        }
        glm::vec4 Vec4(const YAML::Node& node)
        {
            Require(node.IsSequence() && node.size() == 4, "Invalid Scene color");
            return {Number(node[0]), Number(node[1]), Number(node[2]), Number(node[3])};
        }

        // An empty string is an unassigned reference.
        AssetID Identity(const YAML::Node& node)
        {
            const auto text = Text(node);
            // Older sprite, timeline, UI and video encoders wrote the null ID in full.
            if (text.empty() || text == AssetID {}.ToString())
                return {};
            auto value = AssetID::FromString(text);
            Require(value.IsValid(), "Invalid Scene Product identity");
            return value;
        }
        std::string IdentityText(AssetID id) { return id.Persistent().IsValid() ? id.ToString() : std::string(); }
    } // namespace SceneYaml

    namespace
    {
        template<class Light>
        void EncodeEmission(YAML::Node& n, const Light& light)
        {
            n["Color"] = Vector(light.Color, 3);
            if (light.RenderLayers != UINT32_MAX)
                n["RenderLayers"] = light.RenderLayers;
            if constexpr (std::is_base_of_v<ShadowedLightEmission, Light>)
                n["VolumetricShadow"] = light.VolumetricShadow;
            for (const auto& field : EmissionFields)
            {
                const float value = light.*field.Member;
                Require(field.Accepts(value), "Invalid light emission");
                n[field.Name] = value;
                if (field.Member == &LightEmission::Intensity)
                    n["UseTemperature"] = light.UseTemperature;
            }
        }

        YAML::Node EncodeEntity(Entity entity, Ref<Scene>& scratch, bool clipboard = false, bool referencesOnly = false)
        {
            Require(entity.HasComponent<TagComponent>() && entity.HasComponent<TransformComponent>(),
                    "Incomplete Scene entity");
            YAML::Node node;
            node["Entity"] = uint64_t(entity.GetComponent<IDComponent>().ID);
            // Written in hierarchy order, so children follow their parent in sibling order.
            if (const UUID parent = entity.GetComponent<RelationshipComponent>().Parent)
                node["Parent"] = uint64_t(parent);
            auto name = entity.GetComponent<TagComponent>().Tag;
            Require(name.size() <= 4096 && name.find('\0') == std::string::npos, "Invalid Scene tag");
            node["TagComponent"]["Tag"] = name;
            const auto& transform       = entity.GetComponent<TransformComponent>();
            YAML::Node  value;
            node["TransformComponent"] = EncodeTransform(transform);
            if (clipboard && entity.HasComponent<PrefabOwnedComponent>())
            {
                const auto& owned                        = entity.GetComponent<PrefabOwnedComponent>();
                node["PrefabOwnedComponent"]["Instance"] = uint64_t(owned.Instance);
                node["PrefabOwnedComponent"]["Node"]     = owned.NodeKey;
                node["PrefabOwnedComponent"]["Order"]    = owned.Order;
            }
            if (entity.HasComponent<PrefabInstanceComponent>())
                node["PrefabInstanceComponent"] = EncodePrefab(entity.GetComponent<PrefabInstanceComponent>(), scratch);
            if (entity.HasComponent<RigidBodyComponent>())
                node["RigidBodyComponent"] = PhysicsYaml::Encode(entity.GetComponent<RigidBodyComponent>());
            if (entity.HasComponent<BoxColliderComponent>())
                node["BoxColliderComponent"] = PhysicsYaml::Encode(entity.GetComponent<BoxColliderComponent>());
            if (entity.HasComponent<SphereColliderComponent>())
                node["SphereColliderComponent"] = PhysicsYaml::Encode(entity.GetComponent<SphereColliderComponent>());
            if (entity.HasComponent<CapsuleColliderComponent>())
                node["CapsuleColliderComponent"] = PhysicsYaml::Encode(entity.GetComponent<CapsuleColliderComponent>());
            if (entity.HasComponent<MeshColliderComponent>())
                node["MeshColliderComponent"] = PhysicsYaml::Encode(entity.GetComponent<MeshColliderComponent>());
            if (entity.HasComponent<CharacterControllerComponent>())
                node["CharacterControllerComponent"] =
                    PhysicsYaml::Encode(entity.GetComponent<CharacterControllerComponent>());
            if (entity.HasComponent<JointComponent>())
                node["JointComponent"] = PhysicsYaml::Encode(entity.GetComponent<JointComponent>());
            if (entity.HasComponent<WindZoneComponent>())
                node["WindZoneComponent"] = PhysicsYaml::Encode(entity.GetComponent<WindZoneComponent>());
            if (entity.HasComponent<ForceFieldComponent>())
                node["ForceFieldComponent"] = PhysicsYaml::Encode(entity.GetComponent<ForceFieldComponent>());
            if (entity.HasComponent<RagdollComponent>())
                node["RagdollComponent"] = PhysicsYaml::Encode(entity.GetComponent<RagdollComponent>());
            if (entity.HasComponent<ParticleSystemComponent>())
                node["ParticleSystemComponent"] = EncodeParticleSystem(entity.GetComponent<ParticleSystemComponent>());
            if (entity.HasComponent<VehicleComponent>())
                node["VehicleComponent"] = PhysicsYaml::Encode(entity.GetComponent<VehicleComponent>());
            if (entity.HasComponent<MotionColliderComponent>())
                node["MotionColliderComponent"] = PhysicsYaml::Encode(entity.GetComponent<MotionColliderComponent>());
            if (entity.HasComponent<SpringBoneComponent>())
                node["SpringBoneComponent"] = PhysicsYaml::Encode(entity.GetComponent<SpringBoneComponent>());
            if (entity.HasComponent<GeometryCacheComponent>())
                node["GeometryCacheComponent"] = EncodeGeometry(entity.GetComponent<GeometryCacheComponent>());
            if (entity.HasComponent<ClothComponent>())
                node["ClothComponent"] = PhysicsYaml::Encode(entity.GetComponent<ClothComponent>());
            if (entity.HasComponent<MusicSetPlayerComponent>())
                node["MusicSetPlayerComponent"] = EncodeMusicSet(entity.GetComponent<MusicSetPlayerComponent>());
            if (entity.HasComponent<AudioSourceComponent>())
                node["AudioSourceComponent"] = EncodeAudioSource(entity.GetComponent<AudioSourceComponent>());
            if (entity.HasComponent<AudioListenerComponent>())
                node["AudioListenerComponent"]["Active"] = entity.GetComponent<AudioListenerComponent>().Active;
            if (entity.HasComponent<AudioReverbZoneComponent>())
                node["AudioReverbZoneComponent"] =
                    EncodeAudioReverbZone(entity.GetComponent<AudioReverbZoneComponent>());
            if (entity.HasComponent<MaterialParameterDriversComponent>())
            {
                auto list = node["MaterialParameterDriversComponent"]["Bindings"];
                list      = YAML::Node(YAML::NodeType::Sequence);
                for (const auto& binding : entity.GetComponent<MaterialParameterDriversComponent>().Bindings)
                {
                    YAML::Node item;
                    item["Parameter"]        = binding.Parameter;
                    item["SourceEntity"]     = uint64_t(binding.SourceEntity);
                    const char* quantities[] = {"WorldPosition", "WorldForward", "WorldUp", "WorldRight"};
                    Require(uint32_t(binding.Quantity) < 4, "Invalid material driver quantity");
                    item["Quantity"] = quantities[uint32_t(binding.Quantity)];
                    list.push_back(item);
                }
            }
            if (entity.HasComponent<AimConstraintComponent>())
                node["AimConstraintComponent"] = EncodeAimConstraint(entity.GetComponent<AimConstraintComponent>());
            if (entity.HasComponent<MultiParentConstraintComponent>())
                node["MultiParentConstraintComponent"] =
                    EncodeMultiParentConstraint(entity.GetComponent<MultiParentConstraintComponent>());
            if (entity.HasComponent<SurfaceAnchorComponent>())
                node["SurfaceAnchorComponent"] =
                    EncodeSurfaceAnchor(entity.GetComponent<SurfaceAnchorComponent>());
            if (entity.HasComponent<IKComponent>())
                node["IKComponent"] = EncodeIKComponent(entity.GetComponent<IKComponent>());
            if (entity.HasComponent<PoseDriverComponent>())
                node["PoseDriverComponent"] = EncodePose(entity.GetComponent<PoseDriverComponent>());
            if (entity.HasComponent<ShapeKeysComponent>())
            {
                const auto& c   = entity.GetComponent<ShapeKeysComponent>();
                auto        v   = node["ShapeKeysComponent"];
                v["Skeleton"]   = c.Skeleton.ToString();
                v["Expression"] = c.Expression.ToString();
                v["Weights"]    = c.Weights;
                Require(c.Weights.size() <= 4096, "Too many shape-key weights");
                for (const auto& [name, value] : c.Weights)
                    Require(!name.empty() && std::isfinite(value), "Invalid shape-key weight");
            }
            if (entity.HasComponent<ActiveComponent>())
                node["ActiveComponent"] = entity.GetComponent<ActiveComponent>().Active;
            if (entity.HasComponent<TimelinePlayerComponent>())
            {
                const auto& c = entity.GetComponent<TimelinePlayerComponent>();
                YAML::Node  v;
                v["Timeline"]    = IdentityText(c.Timeline);
                v["PlayOnStart"] = c.PlayOnStart;
                v["Loop"]        = c.Loop;
                v["Speed"]       = c.Speed;
                v["WrapMode"]    = c.WrapMode == TimelineWrapMode::Reset ? "Reset" : "Hold";
                if (c.ClockSource == TimelineClockSource::Audio)
                    v["ClockSource"] = "Audio";
                else if (c.ClockSource == TimelineClockSource::MusicSet)
                    v["ClockSource"] = "MusicSet";
                if (c.AudioClockTrack != 0)
                    v["AudioClockTrack"] = c.AudioClockTrack;
                if (c.AudioOffset != 0)
                    v["AudioOffset"] = c.AudioOffset;
                v["Bindings"]    = YAML::Node(YAML::NodeType::Map);
                for (const auto& [id, entityID] : c.Bindings)
                    v["Bindings"][id] = uint64_t(entityID);
                node["TimelinePlayerComponent"] = v;
            }
            if (entity.HasComponent<VideoPlayerComponent>())
            {
                const auto& c = entity.GetComponent<VideoPlayerComponent>();
                YAML::Node  v;
                v["Clip"]                    = IdentityText(c.Clip);
                v["Target"]                  = IdentityText(c.Target);
                v["Loop"]                    = c.Loop;
                v["Speed"]                   = c.Speed;
                v["PlayOnStart"]             = c.PlayOnStart;
                v["EndBehavior"]             = c.EndBehavior == VideoEndBehavior::Hold ? "Hold" : "Clear";
                v["ClockSource"]             = c.ClockSource == VideoClockSource::Game     ? "Game" :
                                               c.ClockSource == VideoClockSource::Timeline ? "Timeline" :
                                                                                             "AudioSource";
                v["ClockEntity"]             = uint64_t(c.ClockEntity);
                v["Offset"]                  = c.Offset;
                node["VideoPlayerComponent"] = v;
            }
            if (entity.HasComponent<AnimatorComponent>() &&
                (!entity.HasComponent<PrefabInstanceComponent>() ||
                 !entity.GetComponent<PrefabInstanceComponent>().IsGeneratedAnimator(
                     entity.GetComponent<AnimatorComponent>())))
            {
                const auto& a        = entity.GetComponent<AnimatorComponent>();
                auto        v        = node["AnimatorComponent"];
                v["Skeleton"]        = a.Skeleton.ToString();
                v["Controller"]      = a.Controller.ToString();
                v["Enabled"]         = a.Enabled;
                v["ApplyRootMotion"] = a.ApplyRootMotion;
                if (a.RetargetProfile.IsValid())
                    v["RetargetProfile"] = a.RetargetProfile.ToString();
                v["Retargets"]       = EncodeClipRetargets(a.Retargets);
                v["Speed"]           = a.Speed;
                v["Parameters"]      = a.Parameters;
                if (a.ClockSource != AnimatorClockSource::Game)
                    v["ClockSource"] = a.ClockSource == AnimatorClockSource::Timeline ? "Timeline" : "AudioSource";
                if (a.ClockEntity != UUID(0))
                    v["ClockEntity"] = uint64_t(a.ClockEntity);
                if (a.InlineController)
                    v["InlineController"] = EncodeAnimationControllerNode(*a.InlineController);
                else if (clipboard && a.ControllerSource)
                    v["InlineController"] = EncodeAnimationControllerNode(a.ControllerSource->GetData());
                if (clipboard)
                {
                    auto joints = v["JointEntities"];
                    joints      = YAML::Node(YAML::NodeType::Sequence);
                    for (UUID joint : a.JointEntities)
                        joints.push_back(uint64_t(joint));
                }
            }
            Require(!(entity.HasComponent<MeshComponent>() && entity.HasComponent<EditableMeshComponent>()),
                    "Mesh components are mutually exclusive");
            if (entity.HasComponent<EditableMeshComponent>())
                node["EditableMeshComponent"] =
                    EncodeEditable(entity.GetComponent<EditableMeshComponent>(), referencesOnly);
            if (entity.HasComponent<UIScreenComponent>())
                node["UIScreenComponent"] = EncodeUIScreen(entity.GetComponent<UIScreenComponent>());
            if (entity.HasComponent<UIWorldComponent>())
                node["UIWorldComponent"] = EncodeUIWorld(entity.GetComponent<UIWorldComponent>());
            if (entity.HasComponent<TextComponent>())
                node["TextComponent"] = EncodeText(entity.GetComponent<TextComponent>());
            if (entity.HasComponent<MeshComponent>())
                node["MeshComponent"] = EncodeMesh(entity.GetComponent<MeshComponent>());
            if (entity.HasComponent<PrefabAttachmentComponent>())
            {
                const auto& attachment           = entity.GetComponent<PrefabAttachmentComponent>();
                // A clipboard includes the live hierarchy. A scene rebuilds the missing parts.
                if (!clipboard)
                    node["Parent"] = uint64_t(Scene::PrefabEntityUUID(attachment.Instance, attachment.NodeKey));
                node["PrefabParent"]["Instance"] = uint64_t(attachment.Instance);
                node["PrefabParent"]["Node"]     = attachment.NodeKey;
                for (auto ancestor : attachment.Ancestors)
                    node["PrefabParent"]["Ancestors"].push_back(uint64_t(ancestor));
            }
            if (entity.HasComponent<CameraComponent>())
            {
                auto& component = entity.GetComponent<CameraComponent>();
                auto& camera    = component.SceneCamera;
                ValidateCamera(camera);
                value.reset(node["CameraComponent"]);
                value["ProjectionType"]       = uint32_t(camera.GetProjectionType());
                value["PerspectiveFOV"]       = camera.GetPerspectiveVerticalFOV();
                value["PerspectiveNearClip"]  = camera.GetPerspectiveNearClip();
                value["PerspectiveFarClip"]   = camera.GetPerspectiveFarClip();
                value["OrthographicSize"]     = camera.GetOrthographicSize();
                value["OrthographicNearClip"] = camera.GetOrthographicNearClip();
                value["OrthographicFarClip"]  = camera.GetOrthographicFarClip();
                value["AspectRatio"]          = camera.GetAspectRatio();
                if (camera.GetPostProcessOverride())
                    value["PostProcessOverride"] = EncodePostProcess(*camera.GetPostProcessOverride());
                if (!(camera.GetUpscaling() == UpscalingSettings {}))
                {
                    value["Upscaling"]["Mode"]        = uint32_t(camera.GetUpscaling().Mode);
                    value["Upscaling"]["CustomRatio"] = camera.GetUpscaling().CustomRatio;
                }
                if (camera.GetAntiAliasing() != AntiAliasing::None)
                    value["AntiAliasing"] = uint32_t(camera.GetAntiAliasing());
                value["Primary"]          = component.Primary;
                value["FixedAspectRatio"] = component.FixedAspectRatio;
                if (component.Draw)
                    value["Draw"] = *component.Draw;
                if (component.RenderLayers != UINT32_MAX)
                    value["RenderLayers"] = component.RenderLayers;
                if (component.Order)
                    value["Order"] = component.Order;
                if (component.Clear != CameraClear::Sky)
                    value["Clear"] = int(component.Clear);
                if (component.ClearColour != glm::vec4(0))
                    value["ClearColour"] = Vector(component.ClearColour, 4);
                if (component.Rectangle != glm::vec4(0, 0, 1, 1))
                    value["Rectangle"] = Vector(component.Rectangle, 4);
                if (!component.PostEffects)
                    value["PostEffects"] = false;
                if (component.FullQuality)
                    value["FullQuality"] = true;
                if (component.Output.IsValid())
                    value["Output"] = IdentityText(component.Output);
            }
            if (entity.HasComponent<DirLightComponent>())
            {
                const auto& light = entity.GetComponent<DirLightComponent>();
                value.reset(node["DirLightComponent"]);
                value["Direction"]          = Vector(light.Direction, 3);
                EncodeEmission(value, light);
                value["Shadows"]            = EncodeShadows(light.Shadows);
                value["ContactShadows"]     = EncodeContactShadows(light.ContactShadows);
            }
            if (entity.HasComponent<PointLightComponent>())
            {
                const auto& light = entity.GetComponent<PointLightComponent>();
                value.reset(node["PointLightComponent"]);
                value["Range"] = light.Range;
                value["Unit"]  = light.Unit == LightUnit::Lumens ? "Lumens" : "Candela";
                EncodeEmission(value, light);
                value["Shadows"]            = EncodeShadows(light.Shadows);
                value["ContactShadows"]     = EncodeContactShadows(light.ContactShadows);
            }
            if (entity.HasComponent<ReflectionProbeComponent>())
                node["ReflectionProbeComponent"] = EncodeProbe(entity.GetComponent<ReflectionProbeComponent>());
            if (entity.HasComponent<VolumeComponent>())
                node["VolumeComponent"] = EncodeRegion(entity.GetComponent<VolumeComponent>());
            if (entity.HasComponent<IrradianceVolumeComponent>())
                node["IrradianceVolumeComponent"] = EncodeVolume(entity.GetComponent<IrradianceVolumeComponent>());
            if (entity.HasComponent<SpotLightComponent>())
            {
                const auto& light = entity.GetComponent<SpotLightComponent>();
                value.reset(node["SpotLightComponent"]);
                EncodeEmission(value, light);
                value["Range"]          = light.Range;
                value["Unit"]           = light.Unit == LightUnit::Lumens ? "Lumens" : "Candela";
                value["InnerConeAngle"] = light.InnerConeAngle;
                value["OuterConeAngle"] = light.OuterConeAngle;
                Require(std::isfinite(light.CookieRotation) && std::isfinite(light.CookieScale.x) &&
                            std::isfinite(light.CookieScale.y) && light.CookieScale.x > 0 && light.CookieScale.y > 0,
                        "Invalid spot cookie transform");
                value["Cookie"]         = IdentityText(light.Cookie);
                value["CookieRotation"] = light.CookieRotation;
                value["CookieScale"]    = Vector(light.CookieScale, 2);
                const auto& beam        = light.Beam;
                Require(beam == beam.Validated(), "Invalid spot beam settings");
                auto b                  = value["Beam"];
                b["Enabled"]            = beam.Enabled;
                b["Intensity"]          = beam.Intensity;
                b["Length"]             = beam.Length;
                b["StartFade"]          = beam.StartFade;
                b["EndFade"]            = beam.EndFade;
                b["UseShadow"]          = beam.UseShadow;
                b["UseCookie"]          = beam.UseCookie;
                b["Samples"]            = beam.Samples;
                value["Shadows"]        = EncodeShadows(light.Shadows);
                value["ContactShadows"] = EncodeContactShadows(light.ContactShadows);
            }
            auto savePolygon = [&](const Polygon2D& points) {
                value["Points"] = YAML::Node(YAML::NodeType::Sequence);
                for (auto point : points)
                    value["Points"].push_back(Vector(point, 2));
            };
            if (entity.HasComponent<Light2DComponent>())
            {
                const auto& light = entity.GetComponent<Light2DComponent>();
                value.reset(node["Light2DComponent"]);
                value["Shape"]          = int(light.Shape);
                value["Color"]          = Vector(light.Color, 3);
                value["Strength"]       = light.Strength;
                value["Height"]         = light.Height;
                value["InnerRadius"]    = light.InnerRadius;
                value["Radius"]         = light.Radius;
                value["InnerAngle"]     = light.InnerAngle;
                value["Angle"]          = light.Angle;
                value["Falloff"]        = light.Falloff;
                value["ShadowStrength"] = light.ShadowStrength;
                value["Softness"]       = light.Softness;
                value["Glow"]           = light.Glow;
                value["Multiply"]       = light.Multiply;
                value["GlowLayer"]      = light.GlowLayer;
                if (light.Sprite.IsValid())
                    value["Sprite"] = IdentityText(light.Sprite);
                for (auto layer : light.Layers)
                    value["Layers"].push_back(layer);
                for (auto layer : light.ShadowLayers)
                    value["ShadowLayers"].push_back(layer);
                savePolygon(light.Points);
            }
            if (entity.HasComponent<ShadowCaster2DComponent>())
            {
                const auto& caster = entity.GetComponent<ShadowCaster2DComponent>();
                value.reset(node["ShadowCaster2DComponent"]);
                value["Polygon"]    = caster.Shape == ShadowShape2D::Polygon;
                if (caster.Shape == ShadowShape2D::Colliders)
                    value["Colliders"] = true;
                value["SelfShadow"] = caster.SelfShadow;
                savePolygon(caster.Points);
            }
            if (entity.HasComponent<AreaLightComponent>())
            {
                const auto& light = entity.GetComponent<AreaLightComponent>();
                value.reset(node["AreaLightComponent"]);
                value["Shadows"] = EncodeShadows(light.Shadows);
                Require(uint32_t(light.Shape) <= uint32_t(AreaLightShape::Disc) &&
                            uint32_t(light.Unit) <= uint32_t(AreaLightUnit::Lumens) && std::isfinite(light.Width) &&
                            std::isfinite(light.Height) && std::isfinite(light.Radius) && std::isfinite(light.Range) &&
                            light.Width > 0 && light.Height > 0 && light.Radius > 0 && light.Range >= 0,
                        "Invalid area light size, range, shape or unit");
                EncodeEmission(value, light);
                value["Shape"]         = light.Shape == AreaLightShape::Disc ? "Disc" : "Rectangle";
                value["Unit"]          = light.Unit == AreaLightUnit::Lumens ? "Lumens" : "Nits";
                value["Width"]         = light.Width;
                value["Height"]        = light.Height;
                value["Radius"]        = light.Radius;
                value["Range"]         = light.Range;
                value["TwoSided"]      = light.TwoSided;
                value["SourceTexture"] = IdentityText(light.SourceTexture);
            }
            if (entity.HasComponent<FogVolumeComponent>())
            {
                const auto& fog = entity.GetComponent<FogVolumeComponent>();
                Require(uint32_t(fog.Shape) <= uint32_t(FogVolumeShape::Sphere) && std::isfinite(fog.Density) &&
                            fog.Density >= 0 && std::isfinite(fog.EdgeFalloff) && fog.EdgeFalloff >= 0 &&
                            fog.EdgeFalloff <= 1 && std::isfinite(fog.NoiseScale) && fog.NoiseScale > 0 &&
                            std::isfinite(fog.NoiseAmount) && fog.NoiseAmount >= 0 && fog.NoiseAmount <= 1 &&
                            std::isfinite(fog.NoiseScroll.x) && std::isfinite(fog.NoiseScroll.y) &&
                            std::isfinite(fog.NoiseScroll.z) &&
                            glm::all(glm::greaterThanEqual(fog.Albedo, glm::vec3(0))) &&
                            glm::all(glm::lessThanEqual(fog.Albedo, glm::vec3(1))),
                        "Invalid fog volume medium");
                value.reset(node["FogVolumeComponent"]);
                value["Shape"]       = fog.Shape == FogVolumeShape::Sphere ? "Sphere" : "Box";
                value["Density"]     = fog.Density;
                value["Albedo"]      = Vector(fog.Albedo, 3);
                value["EdgeFalloff"] = fog.EdgeFalloff;
                value["Noise"]       = fog.Noise;
                value["FollowWind"]  = fog.FollowWind;
                value["NoiseScale"]  = fog.NoiseScale;
                value["NoiseAmount"] = fog.NoiseAmount;
                value["NoiseScroll"] = Vector(fog.NoiseScroll, 3);
            }
            if (entity.HasComponent<ScriptComponent>())
            {
                node["ScriptComponent"] = EncodeScripts(entity.GetComponent<ScriptComponent>());
            }
            auto writeRibbon = [&](YAML::Node target, const RibbonStyle& style) {
                target["Material"] = IdentityText(style.Material);
                target["Color"]    = Vector(style.Color, 4);
                target["EndColor"] = Vector(style.EndColor, 4);
                for (auto key : style.WidthKeys)
                    target["WidthKeys"].push_back(Vector(key, 2));
                for (auto key : style.Stops)
                {
                    YAML::Node stop;
                    stop["At"]    = key.At;
                    stop["Color"] = Vector(key.Color, 4);
                    target["ColorStops"].push_back(stop);
                }
                target["Width"]        = style.Width;
                target["EndWidth"]     = style.EndWidth;
                if (style.SortingLayer)
                    target["SortingLayer"] = style.SortingLayer;
                if (style.MaskInteraction)
                    target["MaskInteraction"] = style.MaskInteraction;
                target["SortingOrder"] = style.SortingOrder;
                target["TextureMode"]  = style.TextureMode;
                target["Emitting"]     = style.Emitting;
                target["WorldSpace"]   = style.WorldSpace;
                target["Flat"]         = style.Flat;
                target["RoundCorners"] = style.RoundCorners;
                target["RoundEnds"]    = style.RoundEnds;
                target["Lit"]          = style.Lit;
                target["CastShadows"]  = style.CastShadows;
            };
            if (entity.HasComponent<LineComponent>())
            {
                auto& line = entity.GetComponent<LineComponent>();
                value.reset(node["LineComponent"]);
                writeRibbon(value, line);
                value["Closed"] = line.Closed;
                value["Points"] = YAML::Node(YAML::NodeType::Sequence);
                for (auto p : line.Points)
                    value["Points"].push_back(Vector(p, 3));
            }
            if (entity.HasComponent<TrailComponent>())
            {
                auto& trail = entity.GetComponent<TrailComponent>();
                value.reset(node["TrailComponent"]);
                writeRibbon(value, trail);
                value["Lifetime"]        = trail.Lifetime;
                value["MinimumDistance"] = trail.MinimumDistance;
                value["BreakDistance"]   = trail.BreakDistance;
            }
            if (entity.HasComponent<SpriteAnimatorComponent>())
            {
                const auto& a = entity.GetComponent<SpriteAnimatorComponent>();
                value.reset(node["SpriteAnimatorComponent"]);
                value["Asset"]       = IdentityText(a.Asset);
                value["Start"]       = a.Start;
                value["Speed"]       = a.Speed;
                value["RandomStart"] = a.RandomStart;
                value["Unscaled"]    = a.Unscaled;
                value["Manual"]      = a.Manual;
                value["PlayOnStart"] = a.PlayOnStart;
            }
            if (entity.HasComponent<SortingGroupComponent>())
            {
                const auto& group = entity.GetComponent<SortingGroupComponent>();
                value.reset(node["SortingGroupComponent"]);
                value["SortingLayer"] = group.SortingLayer;
                value["SortingOrder"] = group.SortingOrder;
            }
            auto saveSprite = [&](const char* key, const SpriteRendererComponent& sprite) {
                value.reset(node[key]);
                if (sprite.Lighting != SpriteLighting::Material)
                    value["Lighting"] = int(sprite.Lighting);
                if (sprite.SortingLayer)
                    value["SortingLayer"] = sprite.SortingLayer;
                if (sprite.MaskInteraction)
                    value["MaskInteraction"] = sprite.MaskInteraction;
                if (sprite.SortByCentre)
                    value["SortByCentre"] = true;
                if (sprite.RenderCustomDepth)
                    value["RenderCustomDepth"] = true;
                if (sprite.CustomStencil)
                    value["CustomStencil"] = unsigned(sprite.CustomStencil);
                if (sprite.PixelSnap)
                    value["PixelSnap"] = *sprite.PixelSnap;
                if (sprite.Material.IsValid())
                    value["Material"] = IdentityText(sprite.Material);
                const auto& facing = sprite.Facing;
                if (facing.Billboard != SpriteBillboard::Off)
                    value["Billboard"] = facing.Billboard == SpriteBillboard::Camera ? "Camera" : "Vertical";
                if (sprite.CastShadows && !facing.ShadowOnly && !facing.BothSides)
                    value["BothSides"] = false;
                if (facing.ShadowOnly)
                    value["ShadowOnly"] = true;
                if (facing.ShadowFacesLight)
                    value["ShadowFacesLight"] = true;
                if (facing.FixedNormal)
                    value["FixedNormal"] = true;
                if (facing.Normal != glm::vec3(0, 1, 0))
                    value["Normal"] = Vector(facing.Normal, 3);
                if (!sprite.CastShadows)
                    value["CastShadows"] = false;
                if (!sprite.ReceiveShadows)
                    value["ReceiveShadows"] = false;
                value["Color"] = Vector(sprite.Color, 4);
                Require(std::isfinite(sprite.TilingFactor) && sprite.TilingFactor >= 0, "Invalid Sprite tiling");
                value["TilingFactor"] = sprite.TilingFactor;
                if (sprite.Sprite.IsValid())
                    value["Sprite"] = IdentityText(sprite.Sprite);
                value["TextureAsset"] = IdentityText(sprite.Texture);
                value["UVRect"]       = Vector(sprite.UVRect, 4);
                value["FlipX"]        = sprite.FlipX;
                value["FlipY"]        = sprite.FlipY;
                value["SortingOrder"] = sprite.SortingOrder;
                if (sprite.SpriteMask && std::string_view(key) == "SpriteRendererComponent")
                    value["SpriteMask"] = true;
                if (sprite.LimitMask)
                    value["LimitMask"] = true;
                if (sprite.MaskThreshold != .5f)
                    value["MaskThreshold"] = sprite.MaskThreshold;
                if (sprite.MaskFrom)
                    value["MaskFrom"] = sprite.MaskFrom;
                if (sprite.MaskTo)
                    value["MaskTo"] = sprite.MaskTo;
                if (sprite.DrawMode != SpriteDrawMode::Simple)
                    value["DrawMode"] = sprite.DrawMode == SpriteDrawMode::Sliced ? "Sliced" : "Tiled";
                if (sprite.PivotOffset != glm::vec3(0))
                    value["PivotOffset"] = Vector(sprite.PivotOffset, 3);
                if (sprite.Size != glm::vec2(1))
                    value["Size"] = Vector(sprite.Size, 2);
                if (sprite.Repeat)
                    value["Repeat"] = true;
            };
            if (entity.HasComponent<SpriteRendererComponent>())
                saveSprite("SpriteRendererComponent", entity.GetComponent<SpriteRendererComponent>());
            if (entity.HasComponent<SpriteMaskComponent>())
                saveSprite("SpriteMaskComponent", entity.GetComponent<SpriteMaskComponent>());
            for (const auto& entry : ComponentRegistry::Runtime().Entries())
                if (entry.Serialize && entry.Has(entity))
                {
                    if (entry.SceneKey.empty())
                        WritePluginComponent(node, entry.Name, entry.PluginModule, entry.Serialize(entity));
                    else
                        node[entry.SceneKey] = YAML::Load(entry.Serialize(entity));
                }
            if (entity.HasComponent<MissingPluginComponents>())
                for (const auto& [name, payload] : entity.GetComponent<MissingPluginComponents>().Values)
                    WritePluginComponent(node, name.substr(0, name.find('\0')), payload.first, payload.second);
            return node;
        }
    } // namespace

    YAML::Node SceneSerializer::SerializeNode(const Scene& scene, bool includeGenerated)
    {
        return SerializeNode(scene, includeGenerated, false);
    }

    YAML::Node SceneSerializer::SerializeRow(Entity entity)
    {
        Ref<Scene> scratch;
        return EncodeEntity(entity, scratch);
    }

    YAML::Node
    SceneSerializer::SerializeNode(const Scene& scene, bool includeGenerated, bool settingsOnly, bool referencesOnly)
    {
        auto& registry = scene.m_Registry;
        auto  name     = scene.GetName();
        Require(name.size() <= 4096 && name.find('\0') == std::string::npos, "Invalid Scene name");
        YAML::Node root;
        root["Version"]     = 1;
        root["Scene"]       = name;
        if (scene.PictureOverride)
            root["Picture"] = EncodePicture(*scene.PictureOverride);
        root["PostProcess"] = EncodePostProcess(scene.GetPostProcessSettings(), settingsOnly);
        for (const auto& id : scene.GetMaterialParameterCollections())
            root["MaterialParameterCollections"].push_back(id.ToString());
        if (scene.HasEnvironmentSettings())
        {
            const auto& settings    = scene.GetEnvironmentSettings();
            auto        environment = root["Environment"];
            environment["Fog"]      = EncodeFog(settings.Fog);
            auto giNode = environment["GlobalIllumination"];
            const auto gi = settings.GlobalIllumination.Validated();
            giNode["Method"] = gi.Method == GlobalIlluminationMethod::None ? "None" : "RayTraced";
            for (int i = 0; i < 3; ++i)
                giNode["CameraVolumeProbes"].push_back(gi.CameraVolumeProbes[i]);
            giNode["CameraCascades"] = gi.CameraCascades;
            giNode["CameraVolume"] = gi.CameraVolume;
            giNode["CameraVolumeSpacing"] = gi.CameraVolumeSpacing;
            giNode["RaysPerProbe"] = gi.RaysPerProbe;
            giNode["ProbeUpdateBudget"] = gi.ProbeUpdateBudget;
            giNode["Hysteresis"] = gi.Hysteresis;
            giNode["Bounces"] = gi.Bounces;
            giNode["MaxHitLights"] = gi.MaxHitLights;
            const auto& ao          = settings.AmbientOcclusion;
            auto        node        = environment["AmbientOcclusion"];
            if (ao.Method == AmbientOcclusionMethod::RayTraced)
                node["Method"] = "RayTraced";
            if (ao.RayRadius != 1.5f) node["RayRadius"] = ao.RayRadius;
            if (ao.RayCount != 1) node["RayCount"] = ao.RayCount;
            if (ao.DenoiserStrength != 1) node["DenoiserStrength"] = ao.DenoiserStrength;
            node["BentNormals"] = ao.BentNormals;
            node["Enabled"]         = ao.Enabled;
            node["FullResolution"]  = ao.FullResolution;
            node["Slices"]          = ao.Slices;
            node["Steps"]           = ao.Steps;
            node["Radius"]          = ao.Radius;
            node["Intensity"]       = ao.Intensity;
            node["Power"]           = ao.Power;
            node["Falloff"]         = ao.Falloff;
            node["Thickness"]       = ao.Thickness;
            const auto& rt = settings.Reflections;
            auto reflections = environment["Reflections"];
            reflections["Method"] = rt.Method == ReflectionMethod::None ? "None" :
                                    rt.Method == ReflectionMethod::ScreenSpace ? "ScreenSpace" : "RayTraced";
            reflections["MaxRoughness"] = rt.MaxRoughness;
            reflections["HalfResolution"] = rt.HalfResolution;
            reflections["MaxRayDistance"] = rt.MaxRayDistance;
            reflections["SamplesPerPixel"] = rt.SamplesPerPixel;
            reflections["ScreenSpaceFirst"] = rt.ScreenSpaceFirst;
            const auto& ssr              = settings.ScreenSpaceReflections;
            auto        reflection       = environment["ScreenSpaceReflections"];
            reflection["Enabled"]        = ssr.Enabled;
            reflection["HalfResolution"] = ssr.HalfResolution;
            reflection["MaxSteps"]       = ssr.MaxSteps;
            reflection["MaxRoughness"]   = ssr.MaxRoughness;
            reflection["Thickness"]      = ssr.Thickness;
            reflection["Intensity"]      = ssr.Intensity;
            environment["Map"]      = settings.Map.generic_string(); // Empty explicitly disables IBL.
            if (settingsOnly || settings.DiffuseIntensity != 1)
                environment["DiffuseIntensity"] = settings.DiffuseIntensity;
            if (settingsOnly || settings.SpecularIntensity != 1)
                environment["SpecularIntensity"] = settings.SpecularIntensity;
            if (settingsOnly || settings.Rotation != 0)
                environment["Rotation"] = settings.Rotation;
            if (settingsOnly || settings.SurfaceWetness != 0)
                environment["SurfaceWetness"] = settings.SurfaceWetness;
            if (settingsOnly || settings.SkyboxIntensity != 1)
                environment["SkyboxIntensity"] = settings.SkyboxIntensity;
            if (settingsOnly || !settings.ShowSkybox)
                environment["ShowSkybox"] = settings.ShowSkybox;
            if (settingsOnly || settings.BackgroundColor != glm::vec3(0))
                environment["BackgroundColor"] = Vector(settings.BackgroundColor, 3);
        }
        root["Entities"] = YAML::Node(YAML::NodeType::Sequence);
        if (settingsOnly)
            return root;
        std::map<uint64_t, Entity> entities;
        SceneAllocationBudget      budget;
        budget.TextBytes = name.size();
        registry.each([&](auto handle) {
            Entity entity {handle, const_cast<Scene*>(&scene)};
            Require(entity.HasComponent<IDComponent, TagComponent, TransformComponent>(), "Incomplete Scene entity");
            if (!includeGenerated && entity.HasComponent<PrefabOwnedComponent>())
                return;
            auto id = uint64_t(entity.GetComponent<IDComponent>().ID);
            Require(id && entities.emplace(id, entity).second, "Invalid/duplicate Scene identity");
            if (referencesOnly)
                return;
            Require(entities.size() <= EntityLimit, "Scene entity limit (262144)");
            auto textBytes = entity.GetComponent<TagComponent>().Tag.size();
            if (entity.HasComponent<TextComponent>())
                textBytes += entity.GetComponent<TextComponent>().Text.size() +
                             entity.GetComponent<TextComponent>().Language.size();
            if (entity.HasComponent<ScriptComponent>())
                for (const auto& entry : entity.GetComponent<ScriptComponent>().Entries)
                    textBytes += entry.ClassName.size();
            const auto* prefab = registry.try_get<PrefabInstanceComponent>(handle);
            budget.Add(textBytes, prefab && prefab->LegacyPending ? &*prefab->LegacyPending : nullptr);
            if (const auto* editable = registry.try_get<EditableMeshComponent>(handle))
                budget.AddEditable(*editable, GeneratedGeometry(*editable), editable->Materials.size());
        });
        // Parents before children, siblings in order.
        Ref<Scene> scratch;
        size_t                      encoded = 0;
        std::function<void(Entity)> write   = [&](Entity entity) {
            if (includeGenerated || !entity.HasComponent<PrefabOwnedComponent>())
            {
                auto row = EncodeEntity(entity, scratch, false, referencesOnly);
                if (!includeGenerated && entity.HasComponent<PrefabInstanceComponent>() &&
                    entity.GetComponent<PrefabInstanceComponent>().Authored)
                    row.reset(PrefabPlacement(row));
                root["Entities"].push_back(row);
                ++encoded;
            }
            for (Entity child : scene.GetChildren(entity))
                write(child);
        };
        for (Entity entity : scene.GetRootEntities())
            write(entity);
        Require(encoded == entities.size(), "Scene hierarchy does not reach every entity");
        return root;
    }
    SceneSerializer::SceneSerializer(const Ref<Scene>& scene) : m_Scene(scene) {}
    std::variant<std::string, AssetError> SceneSerializer::EncodeChecked()
    {
        if (!m_Scene)
            return AssetError {AssetErrorCode::InvalidArgument, "Scene absent"};
        try
        {
            m_Scene->UpdatePrefabs();
            m_Scene->CapturePrefabOverrides();
            // Capture attachments before filtering out generated entities.
            for (auto handle : m_Scene->m_Registry.view<RelationshipComponent>())
            {
                Entity entity {handle, m_Scene.get()};
                Entity parent = m_Scene->GetParent(entity);
                if (!entity.HasComponent<PrefabOwnedComponent>() && !entity.HasComponent<PrefabAttachmentComponent>() &&
                    parent && parent.HasComponent<PrefabOwnedComponent>())
                    entity.AddComponent<PrefabAttachmentComponent>(m_Scene->PrefabAttachment(parent));
            }
            if (!m_Scene->m_Registry.view<NativeScriptComponent>().empty())
                return AssetError {AssetErrorCode::NotImplemented,
                                   "Scenes with native script components cannot be saved"};
            YAML::Emitter output;
            output.SetFloatPrecision(std::numeric_limits<float>::max_digits10);
            output.SetDoublePrecision(std::numeric_limits<double>::max_digits10);
            // Release the encoding graph before parsing the emitted bytes for validation.
            output << SerializeNode(*m_Scene);
            Require(output.good(), "Scene YAML emission failed");
            Require(output.size() <= SceneBytes, "Scene file size limit (64 MiB)");
            // Check the exact bytes, including scalar quoting, before touching the destination.
            std::string text(output.c_str(), output.size());
            auto        checked = DeserializeNodeChecked(YAML::Load(text));
            if (auto failure = std::get_if<AssetError>(&checked))
                return *failure;
            return text;
        }
        catch (const std::exception& error)
        {
            return AssetError {AssetErrorCode::InvalidData, std::string(error.what()).substr(0, 2048)};
        }
    }

    std::variant<std::monostate, AssetError> SceneSerializer::SerializeChecked(const std::filesystem::path& path)
    {
        if (!m_Scene || path.empty())
            return AssetError {AssetErrorCode::InvalidArgument, "Scene/path absent"};
        std::filesystem::path temporary;
        try
        {
            auto encoded = EncodeChecked();
            if (auto* error = std::get_if<AssetError>(&encoded))
                return *error;
            const auto&     output = std::get<std::string>(encoded);
            std::error_code error;
            auto            status = std::filesystem::symlink_status(path, error);
            if (error && error != std::errc::no_such_file_or_directory)
                return AssetError {AssetErrorCode::IoError, error.message()};
            Require(!std::filesystem::is_symlink(status) &&
                        (!std::filesystem::exists(status) || std::filesystem::is_regular_file(status)),
                    "Scene destination not a regular file");
            temporary = path;
            temporary += "." + SourceAssetID::Generate().ToString() + ".tmp";
            auto first   = reinterpret_cast<const std::byte*>(output.c_str());
            auto written = WriteProductFile(temporary, {first, first + output.size()});
            if (auto failure = std::get_if<AssetError>(&written))
            {
                std::filesystem::remove(temporary, error);
                return *failure;
            }
            auto replaced = ReplaceProductCatalog(temporary, path);
            if (auto failure = std::get_if<AssetError>(&replaced))
            {
                std::filesystem::remove(temporary, error);
                return *failure;
            }
            return std::monostate {};
        }
        catch (const std::exception& error)
        {
            if (!temporary.empty())
            {
                std::error_code ignored;
                std::filesystem::remove(temporary, ignored);
            }
            return AssetError {AssetErrorCode::InvalidData, std::string(error.what()).substr(0, 2048)};
        }
    }
    std::variant<Ref<Scene>, AssetError> SceneSerializer::DeserializeChecked(const std::filesystem::path& path)
    {
        auto document = ReadChecked(path);
        if (auto* error = std::get_if<AssetError>(&document))
            return std::move(*error);
        auto result = DeserializeNodeChecked(*std::get<std::shared_ptr<const YAML::Node>>(document));
        if (auto* error = std::get_if<AssetError>(&result))
            error->Message = path.generic_u8string() + ": " + error->Message;
        return result;
    }

    std::variant<std::shared_ptr<const YAML::Node>, AssetError>
    SceneSerializer::ReadChecked(const std::filesystem::path& path)
    {
        KANS_PROFILE_SCOPE("Deserialize scene file");
        auto input = ReadProductFile(path, SceneBytes);
        if (auto error = std::get_if<AssetError>(&input))
        {
            if (error->Code == AssetErrorCode::InvalidData)
                return AssetError {error->Code, path.generic_u8string() + ": Scene file size limit (64 MiB)"};
            return *error;
        }
        return ReadBytesChecked(path, std::get<std::vector<std::byte>>(input));
    }
    std::variant<std::shared_ptr<const YAML::Node>, AssetError>
    SceneSerializer::ReadBytesChecked(const std::filesystem::path& path, const std::vector<std::byte>& bytes)
    {
        try
        {
            Require(bytes.size() <= SceneBytes, "Scene file size limit (64 MiB)");
            Require(!bytes.empty(), "Empty Scene file");
            const std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            Require(text.find('\0') == std::string::npos, "NUL in Scene file");
            auto documents = YAML::LoadAll(text);
            Require(documents.size() == 1, "Scene requires one YAML document");
            ValidateSceneGraph(documents.front());
            return std::make_shared<const YAML::Node>(std::move(documents.front()));
        }
        catch (const std::exception& error)
        {
            return AssetError {AssetErrorCode::InvalidData,
                               path.generic_u8string() + ": " + std::string(error.what()).substr(0, 2048)};
        }
    }
    std::variant<Ref<Scene>, AssetError> SceneSerializer::DeserializeNodeChecked(const YAML::Node& root, bool clipboard)
    {
        return DecodeDocument(root, clipboard, nullptr);
    }

    void SceneSerializer::Serialize(const std::filesystem::path& path)
    {
        auto value = SerializeChecked(path);
        if (auto error = std::get_if<AssetError>(&value))
            CORE_ERROR("Scene save: {0}", error->Message);
    }
    void SceneSerializer::Deserialize(const std::filesystem::path& path)
    {
        auto value = DeserializeChecked(path);
        if (auto error = std::get_if<AssetError>(&value))
            CORE_ERROR("Scene load: {0}", error->Message);
        else
            m_Scene = std::get<Ref<Scene>>(std::move(value));
    }
    void SceneSerializer::SerializeEntity(YAML::Emitter& output, Entity entity, bool clipboard)
    {
        Ref<Scene> scratch;
        output << EncodeEntity(entity, scratch, clipboard);
    }
    void SceneSerializer::SerializeRuntime(const std::filesystem::path& path) { Serialize(path); }
    void SceneSerializer::DeserializeEntity(YAML::Node&, Ref<Scene>)
    {
        CORE_ERROR("Use checked whole-Scene deserialization");
    }
} // namespace Kans
