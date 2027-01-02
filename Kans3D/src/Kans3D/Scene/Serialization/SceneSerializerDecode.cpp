#include "kspch.h"
#include "SceneSerializer.h"
#include <algorithm>
#include <exception>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include "Kans3D/Scene/Components/SortingOrder.h"
#include <cmath>
#include <mutex>
#include <set>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Animation/AnimationProduct.h"
#include "Kans3D/Animation/ContactTracks.h"
#include "Kans3D/Animation/DeformationProduct.h"
#include "Kans3D/Asset/Runtime/MaterialParameterCollection.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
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

    namespace
    {
        template<class Light>
        bool DecodeEmission(const YAML::Node& n, Light& light)
        {
            light.RenderLayers = n["RenderLayers"].as<uint32_t>(UINT32_MAX);
            if constexpr (std::is_base_of_v<ShadowedLightEmission, Light>)
            {
                if (n["VolumetricShadow"])
                    light.VolumetricShadow = n["VolumetricShadow"].as<bool>();
            }
            if (n["VolumetricScattering"])
                light.VolumetricScattering = Number(n["VolumetricScattering"]);
            Require(light.VolumetricScattering >= 0, "Invalid volumetric scattering");
            bool legacy = bool(n["Diffuse_Intensity"]);
            if (legacy)
            {
                Require(!n["Color"] && !n["Intensity"] && !n["DiffuseScale"] && !n["SpecularScale"] &&
                            !n["UseTemperature"] && !n["Temperature"],
                        "Mixed legacy and physical light fields");
                MigrateLightEmission(light, Vec3(n["Diffuse_Intensity"]), Vec3(n["Specular_Intensity"]));
                auto ambient = n["Ambient_Intensity"] ? Vec3(n["Ambient_Intensity"]) : glm::vec3(0);
                if (ambient != glm::vec3(0))
                {
                    static std::once_flag warning;
                    std::call_once(warning, [] {
                        CORE_WARN("Legacy light ambient was dropped; ambient lighting comes from the environment");
                    });
                }
            }
            else
            {
                light.Color     = Vec3(n["Color"]);
                for (const auto& field : EmissionFields)
                    if (field.Member == &LightEmission::Intensity || n[field.Name])
                        light.*field.Member = Number(n[field.Name]);
                if (n["UseTemperature"])
                    light.UseTemperature = n["UseTemperature"].as<bool>();
            }
            Require(light.Color.x >= 0 && light.Color.y >= 0 && light.Color.z >= 0,
                    "Invalid light emission");
            for (const auto& field : EmissionFields)
                Require(field.Accepts(light.*field.Member), "Invalid light emission");
            return legacy;
        }
        template<class T>
        void DecodePunctual(const YAML::Node& n, T& light, bool legacy)
        {
            if (n["Unit"])
            {
                auto unit = Text(n["Unit"]);
                Require(unit == "Candela" || unit == "Lumens", "Invalid light unit");
                light.Unit = unit == "Lumens" ? LightUnit::Lumens : LightUnit::Candela;
            }
            if (n["Range"])
                light.Range = Number(n["Range"]);
            else if (legacy)
                light.Range = 0;
            Require(light.Range >= 0, "Invalid light range");
        }
    } // namespace

    std::variant<Ref<Scene>, AssetError>
    SceneSerializer::DecodeDocument(const YAML::Node& root, bool clipboard, Ref<Scene> candidate)
    {
        KANS_PROFILE_SCOPE("Decode scene components");
        std::string context;
        try
        {
            ValidateSceneGraph(root);
            Keys(root,
                 {"Version",
                  "Scene",
                  "Entities",
                  "Environment",
                  "PostProcess",
                  "MaterialParameterCollections",
                  "Picture"});
            Require(UInt(root["Version"]) == 1, "Unsupported Scene version");
            auto entities = root["Entities"];
            Require(entities.IsSequence(), "Invalid Scene entities");
            Require(entities.size() <= EntityLimit, "Scene entity limit (262144)");
            if (!candidate)
                candidate = CreateRef<Scene>(Text(root["Scene"]));
            Ref<Scene> scratch;
            const PartDecoder decodePart = [&](const YAML::Node& fields) {
                if (!scratch)
                    scratch = CreateRef<Scene>("Part");
                auto decoded = DecodeDocument(PartDocument(fields), true, scratch);
                if (auto error = std::get_if<AssetError>(&decoded))
                    throw std::runtime_error(error->Message);
                auto part = scratch->GetEntityByUUID(UUID(1));
                PrefabNodeOverride change;
                CapturePartComponents(part, nullptr, change);
                scratch->DestroyEntity(part);
                return change.Components;
            };
            if (auto environment = root["Environment"])
            {
                Keys(environment,
                     {"Map",
                      "DiffuseIntensity",
                      "SpecularIntensity",
                      "Rotation",
                      "SurfaceWetness",
                      "SkyboxIntensity",
                      "ShowSkybox",
                      "BackgroundColor",
                      "Fog",
                      "GlobalIllumination",
                      "AmbientOcclusion",
                      "Reflections", "ScreenSpaceReflections"});
                EnvironmentSettings settings;
                settings.Fog.GridPixelSize = 8;
                if (auto node = environment["GlobalIllumination"])
                {
                    Keys(node, {"Method", "CameraVolume", "CameraCascades", "CameraVolumeSpacing", "CameraVolumeProbes", "RaysPerProbe", "ProbeUpdateBudget", "Hysteresis", "Bounces", "MaxHitLights"});
                    auto& gi = settings.GlobalIllumination;
                    if (node["Method"] && ReadMethod(node["Method"], "GlobalIllumination", {"None", "RayTraced"}) == "None")
                        gi.Method = GlobalIlluminationMethod::None;
                    if (auto probes = node["CameraVolumeProbes"])
                        for (int i = 0; i < 3; ++i)
                            gi.CameraVolumeProbes[i] = probes[i].as<int>();
                    if (node["CameraCascades"])
                        gi.CameraCascades = node["CameraCascades"].as<uint32_t>();
                    if (node["CameraVolume"])
                        gi.CameraVolume = node["CameraVolume"].as<decltype(gi.CameraVolume)>();
                    if (node["CameraVolumeSpacing"])
                        gi.CameraVolumeSpacing = node["CameraVolumeSpacing"].as<decltype(gi.CameraVolumeSpacing)>();
                    if (node["RaysPerProbe"])
                        gi.RaysPerProbe = uint32_t(std::max(0, node["RaysPerProbe"].as<int>()));
                    if (node["ProbeUpdateBudget"])
                        gi.ProbeUpdateBudget = uint32_t(std::max(0, node["ProbeUpdateBudget"].as<int>()));
                    if (node["Hysteresis"])
                        gi.Hysteresis = node["Hysteresis"].as<decltype(gi.Hysteresis)>();
                    if (node["Bounces"])
                        gi.Bounces = node["Bounces"].as<decltype(gi.Bounces)>();
                    if (node["MaxHitLights"])
                        gi.MaxHitLights = uint32_t(std::max(0, node["MaxHitLights"].as<int>()));
                }
                if (auto node = environment["AmbientOcclusion"])
                {
                    Keys(node,
                         {"Enabled",
                          "Method", "RayRadius", "RayCount", "DenoiserStrength", "BentNormals",
                          "FullResolution",
                          "Slices",
                          "Steps",
                          "Radius",
                          "Intensity",
                          "Power",
                          "Falloff",
                          "Thickness"});
                    auto& ao = settings.AmbientOcclusion;
                    if (node["Method"])
                        ao.Method = ReadMethod(node["Method"], "AmbientOcclusion", {"ScreenSpace", "RayTraced"}) == "RayTraced" ?
                            AmbientOcclusionMethod::RayTraced : AmbientOcclusionMethod::ScreenSpace;
                    if (node["RayRadius"]) ao.RayRadius = node["RayRadius"].as<float>();
                    if (node["RayCount"]) ao.RayCount = node["RayCount"].as<uint32_t>();
                    if (node["DenoiserStrength"]) ao.DenoiserStrength = node["DenoiserStrength"].as<float>();
                    if (node["BentNormals"])
                        ao.BentNormals = node["BentNormals"].as<bool>();
                    if (node["Enabled"])
                        ao.Enabled = node["Enabled"].as<bool>();
                    if (node["FullResolution"])
                        ao.FullResolution = node["FullResolution"].as<bool>();
                    if (node["Slices"])
                        ao.Slices = node["Slices"].as<uint32_t>();
                    if (node["Steps"])
                        ao.Steps = node["Steps"].as<uint32_t>();
                    if (node["Radius"])
                        ao.Radius = node["Radius"].as<float>();
                    if (node["Intensity"])
                        ao.Intensity = node["Intensity"].as<float>();
                    if (node["Power"])
                        ao.Power = node["Power"].as<float>();
                    if (node["Falloff"])
                        ao.Falloff = node["Falloff"].as<float>();
                    if (node["Thickness"])
                        ao.Thickness = node["Thickness"].as<float>();
                }
                if (auto node = environment["Reflections"])
                {
                    Keys(node, {"Method", "MaxRoughness", "HalfResolution", "MaxRayDistance", "SamplesPerPixel", "ScreenSpaceFirst"});
                    auto& rt = settings.Reflections;
                    auto method = node["Method"] ?
                        ReadMethod(node["Method"], "Reflections", {"None", "ScreenSpace", "RayTraced"}) : "RayTraced";
                    if (method == "None") rt.Method = ReflectionMethod::None;
                    if (method == "ScreenSpace") rt.Method = ReflectionMethod::ScreenSpace;
                    if (node["MaxRoughness"]) rt.MaxRoughness = node["MaxRoughness"].as<decltype(rt.MaxRoughness)>();
                    if (node["HalfResolution"]) rt.HalfResolution = node["HalfResolution"].as<decltype(rt.HalfResolution)>();
                    if (node["MaxRayDistance"]) rt.MaxRayDistance = node["MaxRayDistance"].as<decltype(rt.MaxRayDistance)>();
                    if (node["SamplesPerPixel"]) rt.SamplesPerPixel = node["SamplesPerPixel"].as<decltype(rt.SamplesPerPixel)>();
                    if (node["ScreenSpaceFirst"]) rt.ScreenSpaceFirst = node["ScreenSpaceFirst"].as<decltype(rt.ScreenSpaceFirst)>();
                    rt = rt.Validated();
                }
                if (auto node = environment["ScreenSpaceReflections"])
                {
                    Keys(node, {"Enabled", "HalfResolution", "MaxSteps", "MaxRoughness", "Thickness", "Intensity"});
                    auto& ssr = settings.ScreenSpaceReflections;
                    if (node["Enabled"])
                        ssr.Enabled = node["Enabled"].as<bool>();
                    if (node["HalfResolution"])
                        ssr.HalfResolution = node["HalfResolution"].as<bool>();
                    if (node["MaxSteps"])
                        ssr.MaxSteps = node["MaxSteps"].as<uint32_t>();
                    if (node["MaxRoughness"])
                        ssr.MaxRoughness = node["MaxRoughness"].as<float>();
                    if (node["Thickness"])
                        ssr.Thickness = node["Thickness"].as<float>();
                    if (node["Intensity"])
                        ssr.Intensity = node["Intensity"].as<float>();
                }
                if (environment["Fog"])
                    settings.Fog = DecodeFog(environment["Fog"]);
                if (environment["Map"])
                    settings.Map = Text(environment["Map"]);
                if (environment["DiffuseIntensity"])
                    settings.DiffuseIntensity = environment["DiffuseIntensity"].as<float>();
                if (environment["SpecularIntensity"])
                    settings.SpecularIntensity = environment["SpecularIntensity"].as<float>();
                if (environment["Rotation"])
                    settings.Rotation = environment["Rotation"].as<float>();
                if (environment["SurfaceWetness"])
                    settings.SurfaceWetness = environment["SurfaceWetness"].as<float>();
                if (environment["SkyboxIntensity"])
                    settings.SkyboxIntensity = environment["SkyboxIntensity"].as<float>();
                if (environment["ShowSkybox"])
                    settings.ShowSkybox = environment["ShowSkybox"].as<bool>();
                if (environment["BackgroundColor"])
                    settings.BackgroundColor = Vec3(environment["BackgroundColor"]);
                candidate->SetEnvironmentSettings(std::move(settings));
            }
            // Reserve all persisted serials before issuing any for zeros, duplicates or legacy models.
            for (const auto& node : entities)
                if (auto prefab = node["PrefabInstanceComponent"])
                {
                    const auto serial = UInt(prefab["DrawOrder"]);
                    Require(serial < UINT64_MAX, "Invalid prefab draw order");
                    candidate->m_NextSubmissionOrder = std::max(candidate->m_NextSubmissionOrder, serial + 1);
                }
            std::set<uint64_t> submissions;
            size_t             renumbered = 0;
            std::set<uint64_t>    seen;
            SceneAllocationBudget budget;
            budget.TextBytes = candidate->GetName().size();
            // (child, parent) links in file order, applied once every entity exists.
            std::vector<std::pair<uint64_t, uint64_t>> parents;
            for (const auto& node : entities)
            {
                Keys(node, EntityKeys());
                auto id = UInt(node["Entity"]);
                Require(id && seen.insert(id).second, "Duplicate/zero Scene identity");
                if (node["Parent"])
                    parents.emplace_back(id, UInt(node["Parent"]));
                Keys(node["TagComponent"], {"Tag"});
                Keys(node["TransformComponent"],
                     {"Position",
                      "Rotation",
                      "Scale",
                      "Matrix",
                      "Mobility",
                      "RenderLayers",
                      "CastWhenHidden",
                      "SortingLayer",
                      "SortingOrder",
                      "SortingGroup",
                      "SortByCentre",
                      "SortingOverride",
                      "MaskInteraction",
                      "SortingAxis"});
                auto tag       = Text(node["TagComponent"]["Tag"]);
                context = "Entity " + std::to_string(id) + " (" + tag.substr(0, 128) + ") ";
                auto textBytes = tag.size();
                if (node["TextComponent"])
                {
                    const auto text = DecodeText(node["TextComponent"]);
                    textBytes += text.Text.size() + text.Language.size();
                }
                if (node["ScriptComponent"])
                    for (const auto& entry : DecodeScripts(node["ScriptComponent"]).Entries)
                        textBytes += entry.ClassName.size();
                std::optional<ProductModelComponent> model;
                if (node["ProductModelComponent"])
                    model = DecodeModel(node["ProductModelComponent"]);
                budget.Add(textBytes, model ? &*model : nullptr);
                auto entity = candidate->CreateEntityWithID(UUID(id), tag, true);
                // Entity creation supplies a default display name; persisted tags
                // retain their exact authored value, including an empty string.
                entity.GetComponent<TagComponent>().Tag = std::move(tag);
                auto value                              = node["TransformComponent"];
                entity.SetComponent<TransformComponent>(DecodeTransform(value));
                if (node["PrefabOwnedComponent"])
                {
                    Require(clipboard, "Prefab ownership is only valid in clipboard entities");
                    const auto owned = node["PrefabOwnedComponent"];
                    Keys(owned, {"Instance", "Node", "Order"});
                    auto instance = UInt(owned["Instance"]);
                    auto key      = Text(owned["Node"]);
                    Require(instance && !key.empty(), "Invalid prefab ownership");
                    entity.AddComponent<PrefabOwnedComponent>(UUID(instance), key, SceneIndex(owned["Order"]));
                }
                if (node["PrefabInstanceComponent"])
                {
                    Require(!model, "Scene entity has both prefab and legacy model");
                    auto prefab = DecodePrefab(node["PrefabInstanceComponent"], decodePart);
                    if (!prefab.SubmissionOrder || !submissions.insert(prefab.SubmissionOrder).second)
                    {
                        Require(candidate->m_NextSubmissionOrder < UINT64_MAX, "Prefab submission order exhausted");
                        prefab.SubmissionOrder = 0;
                        ++renumbered;
                    }
                    entity.AddComponent<PrefabInstanceComponent>(std::move(prefab));
                }
                if (node["RigidBodyComponent"])
                {
                    RigidBodyComponent c;
                    PhysicsYaml::Decode(node["RigidBodyComponent"], c);
                    entity.AddComponent<RigidBodyComponent>(c);
                }
                if (node["BoxColliderComponent"])
                {
                    BoxColliderComponent c;
                    PhysicsYaml::Decode(node["BoxColliderComponent"], c);
                    entity.AddComponent<BoxColliderComponent>(c);
                }
                if (node["SphereColliderComponent"])
                {
                    SphereColliderComponent c;
                    PhysicsYaml::Decode(node["SphereColliderComponent"], c);
                    entity.AddComponent<SphereColliderComponent>(c);
                }
                if (node["CapsuleColliderComponent"])
                {
                    CapsuleColliderComponent c;
                    PhysicsYaml::Decode(node["CapsuleColliderComponent"], c);
                    entity.AddComponent<CapsuleColliderComponent>(c);
                }
                if (node["MeshColliderComponent"])
                {
                    MeshColliderComponent c;
                    PhysicsYaml::Decode(node["MeshColliderComponent"], c);
                    entity.AddComponent<MeshColliderComponent>(c);
                }
                if (node["CharacterControllerComponent"])
                {
                    CharacterControllerComponent c;
                    PhysicsYaml::Decode(node["CharacterControllerComponent"], c);
                    entity.AddComponent<CharacterControllerComponent>(c);
                }
                if (node["JointComponent"])
                {
                    JointComponent c;
                    PhysicsYaml::Decode(node["JointComponent"], c);
                    entity.AddComponent<JointComponent>(c);
                }
                if (node["WindZoneComponent"])
                {
                    WindZoneComponent c;
                    PhysicsYaml::Decode(node["WindZoneComponent"], c);
                    entity.AddComponent<WindZoneComponent>(c);
                }
                if (node["ForceFieldComponent"])
                {
                    ForceFieldComponent c;
                    PhysicsYaml::Decode(node["ForceFieldComponent"], c);
                    entity.AddComponent<ForceFieldComponent>(c);
                }
                if (node["RagdollComponent"])
                {
                    RagdollComponent c;
                    PhysicsYaml::Decode(node["RagdollComponent"], c);
                    entity.AddComponent<RagdollComponent>(c);
                }
                if (node["ParticleSystemComponent"])
                    entity.AddComponent<ParticleSystemComponent>(DecodeParticleSystem(node["ParticleSystemComponent"]));
                if (node["VehicleComponent"])
                {
                    VehicleComponent c;
                    PhysicsYaml::Decode(node["VehicleComponent"], c);
                    entity.AddComponent<VehicleComponent>(c);
                }
                if (node["MotionColliderComponent"])
                {
                    MotionColliderComponent c;
                    PhysicsYaml::Decode(node["MotionColliderComponent"], c);
                    entity.AddComponent<MotionColliderComponent>(c);
                }
                if (node["SpringBoneComponent"])
                {
                    SpringBoneComponent c;
                    PhysicsYaml::Decode(node["SpringBoneComponent"], c);
                    entity.AddComponent<SpringBoneComponent>(c);
                }
                if (node["GeometryCacheComponent"])
                {
                    GeometryCacheComponent c;
                    DecodeGeometry(node["GeometryCacheComponent"], c);
                    entity.AddComponent<GeometryCacheComponent>(c);
                }
                if (node["ClothComponent"])
                {
                    ClothComponent c;
                    PhysicsYaml::Decode(node["ClothComponent"], c);
                    entity.AddComponent<ClothComponent>(c);
                }
                if (node["MusicSetPlayerComponent"])
                    entity.AddComponent<MusicSetPlayerComponent>(DecodeMusicSet(node["MusicSetPlayerComponent"]));
                if (node["AudioSourceComponent"])
                    entity.AddComponent<AudioSourceComponent>(DecodeAudioSource(node["AudioSourceComponent"]));
                if (node["AudioReverbZoneComponent"])
                    entity.AddComponent<AudioReverbZoneComponent>(
                        DecodeAudioReverbZone(node["AudioReverbZoneComponent"]));
                if (node["AudioListenerComponent"])
                {
                    Keys(node["AudioListenerComponent"], {"Active"});
                    entity.AddComponent<AudioListenerComponent>().Active =
                        node["AudioListenerComponent"]["Active"].as<bool>();
                }
                if (const auto drivers = node["MaterialParameterDriversComponent"])
                {
                    Keys(drivers, {"Bindings"});
                    const auto list = drivers["Bindings"];
                    Require(list && list.IsSequence() && list.size() <= 4096, "Invalid material drivers");
                    MaterialParameterDriversComponent component;
                    for (const auto& item : list)
                    {
                        Keys(item, {"Parameter", "SourceEntity", "Quantity"});
                        MaterialParameterBinding binding;
                        binding.Parameter = item["Parameter"].as<std::string>();
                        Require(!binding.Parameter.empty() && binding.Parameter.size() <= 4096,
                                "Invalid parameter name");
                        binding.SourceEntity = item["SourceEntity"].as<uint64_t>();
                        const auto quantity  = item["Quantity"].as<std::string>();
                        if (quantity == "WorldPosition")
                            binding.Quantity = MaterialParameterQuantity::WorldPosition;
                        else if (quantity == "WorldForward")
                            binding.Quantity = MaterialParameterQuantity::WorldForward;
                        else if (quantity == "WorldUp")
                            binding.Quantity = MaterialParameterQuantity::WorldUp;
                        else if (quantity == "WorldRight")
                            binding.Quantity = MaterialParameterQuantity::WorldRight;
                        else
                            throw std::runtime_error("Invalid material driver quantity");
                        component.Bindings.push_back(std::move(binding));
                    }
                    entity.AddComponent<MaterialParameterDriversComponent>(std::move(component));
                }
                if (node["AimConstraintComponent"])
                    entity.AddComponent<AimConstraintComponent>(DecodeAimConstraint(node["AimConstraintComponent"]));
                if (node["MultiParentConstraintComponent"])
                    entity.AddComponent<MultiParentConstraintComponent>(
                        DecodeMultiParentConstraint(node["MultiParentConstraintComponent"]));
                if (node["SurfaceAnchorComponent"])
                    entity.AddComponent<SurfaceAnchorComponent>(
                        DecodeSurfaceAnchor(node["SurfaceAnchorComponent"]));
                if (node["IKComponent"])
                    entity.AddComponent<IKComponent>(DecodeIKComponent(node["IKComponent"]));
                if (node["PoseDriverComponent"])
                    entity.AddComponent<PoseDriverComponent>(DecodePose(node["PoseDriverComponent"]));
                if (node["ShapeKeysComponent"])
                {
                    const auto v = node["ShapeKeysComponent"];
                    Keys(v, {"Skeleton", "Expression", "Weights"});
                    ShapeKeysComponent c;
                    if (v["Skeleton"])
                        c.Skeleton = AssetID::FromString(v["Skeleton"].as<std::string>());
                    if (v["Expression"])
                        c.Expression = AssetID::FromString(v["Expression"].as<std::string>());
                    Require(v["Weights"].IsMap() && v["Weights"].size() <= 4096, "Invalid shape-key weights");
                    c.Weights = v["Weights"].as<std::map<std::string, float>>();
                    for (const auto& [name, value] : c.Weights)
                        Require(!name.empty() && std::isfinite(value), "Invalid shape-key weight");
                    entity.AddComponent<ShapeKeysComponent>(std::move(c));
                }
                if (node["ActiveComponent"])
                    entity.AddComponent<ActiveComponent>().Active = node["ActiveComponent"].as<bool>();
                if (node["TimelinePlayerComponent"])
                {
                    const auto v = node["TimelinePlayerComponent"];
                    Keys(v,
                         {"Timeline",
                          "PlayOnStart",
                          "Loop",
                          "Speed",
                          "WrapMode",
                          "Bindings",
                          "ClockSource",
                          "AudioClockTrack",
                          "AudioOffset"});
                    TimelinePlayerComponent c;
                    c.Timeline    = Identity(v["Timeline"]);
                    c.PlayOnStart = v["PlayOnStart"].as<bool>();
                    c.Loop        = v["Loop"].as<bool>();
                    c.Speed       = v["Speed"].as<double>();
                    Require(std::isfinite(c.Speed) && c.Speed >= 0, "Invalid timeline speed");
                    if (v["ClockSource"])
                    {
                        const auto clock = v["ClockSource"].as<std::string>();
                        Require(clock == "Timeline" || clock == "Audio" || clock == "MusicSet",
                                "Invalid timeline clock source");
                        if (clock == "Audio")
                            c.ClockSource = TimelineClockSource::Audio;
                        else if (clock == "MusicSet")
                            c.ClockSource = TimelineClockSource::MusicSet;
                    }
                    if (v["AudioClockTrack"])
                        c.AudioClockTrack = v["AudioClockTrack"].as<size_t>();
                    if (v["AudioOffset"])
                        c.AudioOffset = v["AudioOffset"].as<double>();
                    Require(std::isfinite(c.AudioOffset), "Invalid timeline audio offset");
                    const auto wrap = v["WrapMode"].as<std::string>();
                    Require(wrap == "Hold" || wrap == "Reset", "Invalid timeline wrap mode");
                    c.WrapMode = wrap == "Reset" ? TimelineWrapMode::Reset : TimelineWrapMode::Hold;
                    Require(v["Bindings"].IsMap() && v["Bindings"].size() <= 4096, "Invalid timeline bindings");
                    for (const auto& b : v["Bindings"])
                    {
                        auto id = Text(b.first);
                        Require(!id.empty() && !c.Bindings.count(id), "Invalid/duplicate timeline binding");
                        c.Bindings[id] = UUID(UInt(b.second));
                    }
                    entity.AddComponent<TimelinePlayerComponent>(std::move(c));
                }
                if (const auto v = node["VideoPlayerComponent"])
                {
                    Keys(v,
                         {"Clip",
                          "Target",
                          "Loop",
                          "Speed",
                          "PlayOnStart",
                          "EndBehavior",
                          "ClockSource",
                          "ClockEntity",
                          "Offset"});
                    VideoPlayerComponent c;
                    c.Clip        = Identity(v["Clip"]);
                    c.Target      = Identity(v["Target"]);
                    c.Loop        = v["Loop"].as<bool>();
                    c.Speed       = v["Speed"].as<double>();
                    c.PlayOnStart = v["PlayOnStart"].as<bool>();
                    c.Offset      = v["Offset"].as<double>();
                    Require(std::isfinite(c.Speed) && std::isfinite(c.Offset), "Invalid video speed or offset");
                    c.ClockEntity  = UUID(UInt(v["ClockEntity"]));
                    const auto end = v["EndBehavior"].as<std::string>();
                    Require(end == "Hold" || end == "Clear", "Invalid video end behavior");
                    c.EndBehavior    = end == "Hold" ? VideoEndBehavior::Hold : VideoEndBehavior::Clear;
                    const auto clock = v["ClockSource"].as<std::string>();
                    Require(clock == "Game" || clock == "Timeline" || clock == "AudioSource",
                            "Invalid video clock source");
                    c.ClockSource = clock == "Game"     ? VideoClockSource::Game :
                                    clock == "Timeline" ? VideoClockSource::Timeline :
                                                          VideoClockSource::AudioSource;
                    entity.AddComponent<VideoPlayerComponent>(c);
                }
                if (node["AnimatorComponent"])
                {
                    const auto v = node["AnimatorComponent"];
                    Keys(v,
                         {"Skeleton",
                          "Controller",
                          "Enabled",
                          "ApplyRootMotion",
                          "RetargetProfile",
                          "Retargets",
                          "Speed",
                          "Parameters",
                          "ClockSource",
                          "ClockEntity",
                          "InlineController",
                          "JointEntities"});
                    AnimatorComponent a;
                    a.Skeleton        = AssetID::FromString(v["Skeleton"].as<std::string>());
                    a.Controller      = AssetID::FromString(v["Controller"].as<std::string>());
                    a.Enabled         = v["Enabled"].as<bool>();
                    a.ApplyRootMotion = v["ApplyRootMotion"].as<bool>();
                    if (v["RetargetProfile"])
                        a.RetargetProfile = AssetID::FromString(v["RetargetProfile"].as<std::string>());
                    a.Retargets       = DecodeClipRetargets(v["Retargets"]);
                    a.Speed           = v["Speed"].as<double>();
                    Require(std::isfinite(a.Speed), "Non-finite animator speed");
                    if (v["ClockSource"])
                    {
                        const auto clock = v["ClockSource"].as<std::string>();
                        Require(clock == "Game" || clock == "Timeline" || clock == "AudioSource",
                                "Invalid animator clock source");
                        if (clock != "Game")
                            a.ClockSource =
                                clock == "Timeline" ? AnimatorClockSource::Timeline : AnimatorClockSource::AudioSource;
                    }
                    if (v["ClockEntity"])
                        a.ClockEntity = UUID(UInt(v["ClockEntity"]));
                    Require(v["Parameters"].IsMap() && v["Parameters"].size() <= 4096, "Invalid animator parameters");
                    a.Parameters = v["Parameters"].as<std::map<std::string, double>>();
                    for (const auto& p : a.Parameters)
                        Require(std::isfinite(p.second), "Non-finite animator parameter");
                    if (v["InlineController"])
                        a.InlineController = DecodeAnimationControllerNode(v["InlineController"]);
                    if (v["JointEntities"])
                    {
                        Require(clipboard && v["JointEntities"].IsSequence() && v["JointEntities"].size() <= 65536,
                                "Invalid clipboard animator joints");
                        for (const auto& joint : v["JointEntities"])
                            a.JointEntities.emplace_back(UInt(joint));
                    }
                    if (a.InlineController)
                    {
                        auto& c = *a.InlineController;
                        if (!entity.HasComponent<IKComponent>() &&
                            (!c.TwoBoneConstraints.empty() || !c.LookAtConstraints.empty()))
                        {
                            auto& ik    = entity.AddComponent<IKComponent>();
                            ik.Skeleton = a.Skeleton;
                            ik.ImportLegacy(c);
                        }
                        c.TwoBoneConstraints.clear();
                        c.LookAtConstraints.clear();
                    }
                    entity.AddComponent<AnimatorComponent>(std::move(a));
                }
                Require(!(node["MeshComponent"] && node["EditableMeshComponent"]),
                        "Mesh components are mutually exclusive");
                if (node["EditableMeshComponent"])
                    entity.AddComponent<EditableMeshComponent>(DecodeEditable(node["EditableMeshComponent"], budget));
                if (node["UIScreenComponent"])
                    entity.AddComponent<UIScreenComponent>(DecodeUIScreen(node["UIScreenComponent"]));
                if (node["UIWorldComponent"])
                    entity.AddComponent<UIWorldComponent>(DecodeUIWorld(node["UIWorldComponent"]));
                if (node["TextComponent"])
                    entity.AddComponent<TextComponent>(DecodeText(node["TextComponent"]));
                if (node["MeshComponent"])
                    entity.AddComponent<MeshComponent>(DecodeMesh(node["MeshComponent"]));
                if (node["PrefabParent"])
                {
                    const auto attachment = node["PrefabParent"];
                    Keys(attachment, {"Instance", "Node", "Ancestors"});
                    const UUID instance = UInt(attachment["Instance"]);
                    const auto key      = Text(attachment["Node"]);
                    Require(instance && !key.empty(), "Invalid prefab parent");
                    auto& link = entity.AddComponent<PrefabAttachmentComponent>(instance, key);
                    if (auto ancestors = attachment["Ancestors"])
                    {
                        Require(ancestors.IsSequence() && ancestors.size() <= 256, "Invalid prefab ancestors");
                        for (const auto& ancestor : ancestors)
                            link.Ancestors.emplace_back(UInt(ancestor));
                    }
                }
                if (model)
                {
                    Require(candidate->m_NextSubmissionOrder < UINT64_MAX, "Prefab submission order exhausted");
                    auto& prefab         = entity.AddComponent<PrefabInstanceComponent>();
                    prefab.Prefab        = model->Model;
                    prefab.LegacyPending = std::move(*model);
                }
                if (node["CameraComponent"])
                {
                    value.reset(node["CameraComponent"]);
                    Keys(value,
                         {"ProjectionType",
                          "PerspectiveFOV",
                          "PerspectiveNearClip",
                          "PerspectiveFarClip",
                          "OrthographicSize",
                          "OrthographicNearClip",
                          "OrthographicFarClip",
                          "AspectRatio",
                          "PostProcessOverride",
                          "Exposure",
                          "Bloom",
                          "AntiAliasing",
                          "Upscaling",
                          "Primary",
                          "Draw",
                          "RenderLayers",
                          "Order",
                          "Clear",
                          "ClearColour",
                          "Rectangle",
                          "PostEffects",
                          "FullQuality",
                          "Output",
                          "FixedAspectRatio"});
                    auto&      component = entity.AddComponent<CameraComponent>();
                    auto&      camera    = component.SceneCamera;
                    const auto entityContext = context;
                    auto       field         = [&](const char* name) -> YAML::Node {
                        context = entityContext + "CameraComponent." + name + " ";
                        return value[name];
                    };
                    auto number = [&](const char* name, float fallback) {
                        const YAML::Node item = field(name);
                        return item ? Number(item) : fallback;
                    };
                    if (const YAML::Node projection = field("ProjectionType"))
                    {
                        const auto type = SceneIndex(projection);
                        Require(type <= 1, "Invalid Scene camera type");
                        camera.SetProjectionType(static_cast<SceneCamera::ProjectionType>(type));
                    }
                    const auto aspect = number("AspectRatio", camera.GetAspectRatio());
                    // GLM asserts on epsilon before ValidateCamera can reject it.
                    Require(aspect > 0 && aspect != std::numeric_limits<float>::epsilon(),
                            "Invalid Scene camera aspect ratio");
                    camera.SetAspectRatio(aspect);
                    if (const YAML::Node post = field("PostProcessOverride"))
                        camera.SetPostProcessOverride(DecodePostProcess(post));
                    if (const YAML::Node exposure = field("Exposure"))
                        camera.SetExposure(Number(exposure));
                    if (const YAML::Node bloom = field("Bloom"))
                        camera.SetBloomSettings(DecodeBloom(bloom));
                    if (const YAML::Node upscale = field("Upscaling"))
                    {
                        Keys(upscale, {"Mode", "CustomRatio"});
                        UpscalingSettings settings;
                        if (upscale["Mode"])
                        {
                            const auto mode = SceneIndex(upscale["Mode"]);
                            Require(mode <= uint32_t(UpscalingMode::Custom), "Invalid camera upscaling mode");
                            settings.Mode = static_cast<UpscalingMode>(mode);
                        }
                        if (upscale["CustomRatio"])
                            settings.CustomRatio = Number(upscale["CustomRatio"]);
                        camera.SetUpscaling(settings);
                    }
                    if (const YAML::Node setting = field("AntiAliasing"))
                    {
                        const auto aa = SceneIndex(setting);
                        Require(aa <= uint32_t(AntiAliasing::TAA), "Invalid camera anti-aliasing mode");
                        camera.SetAntiAliasing(static_cast<AntiAliasing>(aa));
                    }
                    camera.SetPerspectiveVerticalFOV(number("PerspectiveFOV", camera.GetPerspectiveVerticalFOV()));
                    camera.SetPerspectiveNearClip(number("PerspectiveNearClip", camera.GetPerspectiveNearClip()));
                    camera.SetPerspectiveFarClip(number("PerspectiveFarClip", camera.GetPerspectiveFarClip()));
                    camera.SetOrthographicSize(number("OrthographicSize", camera.GetOrthographicSize()));
                    camera.SetOrthographicNearClip(number("OrthographicNearClip", camera.GetOrthographicNearClip()));
                    camera.SetOrthographicFarClip(number("OrthographicFarClip", camera.GetOrthographicFarClip()));
                    if (const YAML::Node primary = field("Primary"))
                        component.Primary = primary.as<bool>();
                    if (const YAML::Node fixed = field("FixedAspectRatio"))
                        component.FixedAspectRatio = fixed.as<bool>();
                    if (value["Draw"])
                        component.Draw = value["Draw"].as<bool>();
                    component.RenderLayers = value["RenderLayers"].as<uint32_t>(UINT32_MAX);
                    component.Order        = value["Order"].as<int>(0);
                    const auto clear       = value["Clear"].as<unsigned>(0);
                    Require(clear <= unsigned(CameraClear::Nothing), "Invalid camera clear mode");
                    component.Clear = CameraClear(clear);
                    if (value["ClearColour"])
                        component.ClearColour = Vec4(value["ClearColour"]);
                    if (value["Rectangle"])
                        component.Rectangle = Vec4(value["Rectangle"]);
                    component.PostEffects = value["PostEffects"].as<bool>(true);
                    component.FullQuality = value["FullQuality"].as<bool>(false);
                    if (value["Output"])
                        component.Output = Identity(value["Output"]);
                    context = entityContext;
                    ValidateCamera(camera);
                }
                if (node["DirLightComponent"])
                {
                    value.reset(node["DirLightComponent"]);
                    Keys(value,
                         {"Direction",
                          "Color",
                          "Intensity",
                          "UseTemperature",
                          "Temperature",
                          "DiffuseScale",
                          "SpecularScale",
                          "RenderLayers",
                          "VolumetricScattering",
                          "VolumetricShadow",
                          "Diffuse_Intensity",
                          "Specular_Intensity",
                          "Ambient_Intensity",
                          "Shadows",
                          "ContactShadows"});
                    auto& light     = entity.AddComponent<DirLightComponent>();
                    light.Direction = Vec3(value["Direction"]);
                    DecodeEmission(value, light);
                    light.Shadows = DecodeShadows(value["Shadows"]);
                    light.ContactShadows = DecodeContactShadows(value["ContactShadows"]);
                }
                if (node["PointLightComponent"])
                {
                    value.reset(node["PointLightComponent"]);
                    Keys(value,
                         {"Color",
                          "Intensity",
                          "UseTemperature",
                          "Temperature",
                          "DiffuseScale",
                          "SpecularScale",
                          "RenderLayers",
                          "VolumetricScattering",
                          "VolumetricShadow",
                          "Unit",
                          "Range",
                          "Diffuse_Intensity",
                          "Specular_Intensity",
                          "Ambient_Intensity",
                          "Shadows",
                          "ContactShadows"});
                    auto& light  = entity.AddComponent<PointLightComponent>();
                    bool  legacy = DecodeEmission(value, light);
                    DecodePunctual(value, light, legacy);
                    light.Shadows = DecodeShadows(value["Shadows"], ShadowSettings::PointDefaults());
                    light.ContactShadows = DecodeContactShadows(value["ContactShadows"]);
                }
                if (node["ReflectionProbeComponent"])
                    entity.AddComponent<ReflectionProbeComponent>(DecodeProbe(node["ReflectionProbeComponent"]));
                if (node["VolumeComponent"])
                    entity.AddComponent<VolumeComponent>(DecodeRegion(node["VolumeComponent"]));
                if (node["IrradianceVolumeComponent"])
                    entity.AddComponent<IrradianceVolumeComponent>(DecodeVolume(node["IrradianceVolumeComponent"]));
                if (node["SpotLightComponent"])
                {
                    value.reset(node["SpotLightComponent"]);
                    Keys(value,
                         {"Color",
                          "Intensity",
                          "UseTemperature",
                          "Temperature",
                          "DiffuseScale",
                          "SpecularScale",
                          "RenderLayers",
                          "VolumetricScattering",
                          "VolumetricShadow",
                          "Unit",
                          "Range",
                          "InnerConeAngle",
                          "OuterConeAngle",
                          "Cookie",
                          "CookieRotation",
                          "CookieScale",
                          "Beam",
                          "Shadows",
                          "ContactShadows"});
                    auto& light = entity.AddComponent<SpotLightComponent>();
                    DecodeEmission(value, light);
                    DecodePunctual(value, light, false);
                    if (value["InnerConeAngle"])
                        light.InnerConeAngle = Number(value["InnerConeAngle"]);
                    if (value["OuterConeAngle"])
                        light.OuterConeAngle = Number(value["OuterConeAngle"]);
                    Require(light.InnerConeAngle >= 0 && light.InnerConeAngle <= light.OuterConeAngle &&
                                light.OuterConeAngle > 0 && light.OuterConeAngle <= 89,
                            "Invalid spot cone angles");
                    if (value["Cookie"])
                        light.Cookie = Identity(value["Cookie"]);
                    if (value["CookieRotation"])
                        light.CookieRotation = Number(value["CookieRotation"]);
                    if (value["CookieScale"])
                    {
                        const auto scale = value["CookieScale"];
                        Require(scale.IsSequence() && scale.size() == 2, "Invalid spot cookie scale");
                        light.CookieScale = {Number(scale[0]), Number(scale[1])};
                    }
                    Require(light.CookieScale.x > 0 && light.CookieScale.y > 0, "Invalid spot cookie scale");
                    if (auto b = value["Beam"])
                    {
                        Keys(b,
                             {"Enabled",
                              "Intensity",
                              "Length",
                              "StartFade",
                              "EndFade",
                              "UseShadow",
                              "UseCookie",
                              "Samples"});
                        auto& beam = light.Beam;
                        if (b["Enabled"])
                            beam.Enabled = b["Enabled"].as<bool>();
                        if (b["Intensity"])
                            beam.Intensity = Number(b["Intensity"]);
                        if (b["Length"])
                            beam.Length = Number(b["Length"]);
                        if (b["StartFade"])
                            beam.StartFade = Number(b["StartFade"]);
                        if (b["EndFade"])
                            beam.EndFade = Number(b["EndFade"]);
                        if (b["UseShadow"])
                            beam.UseShadow = b["UseShadow"].as<bool>();
                        if (b["UseCookie"])
                            beam.UseCookie = b["UseCookie"].as<bool>();
                        if (b["Samples"])
                            beam.Samples = SceneIndex(b["Samples"]);
                        Require(beam == beam.Validated(), "Invalid spot beam settings");
                    }
                    light.Shadows = DecodeShadows(value["Shadows"], ShadowSettings::SpotDefaults());
                    light.ContactShadows = DecodeContactShadows(value["ContactShadows"]);
                }
                if (auto fog = node["FogVolumeComponent"])
                {
                    Keys(fog,
                         {"Shape",
                          "Density",
                          "Albedo",
                          "EdgeFalloff",
                          "Noise",
                          "FollowWind",
                          "NoiseScale",
                          "NoiseAmount",
                          "NoiseScroll"});
                    auto& c = entity.AddComponent<FogVolumeComponent>();
                    if (fog["Shape"])
                    {
                        auto shape = Text(fog["Shape"]);
                        Require(shape == "Box" || shape == "Sphere", "Invalid fog volume shape");
                        c.Shape = shape == "Sphere" ? FogVolumeShape::Sphere : FogVolumeShape::Box;
                    }
                    if (fog["Density"])
                        c.Density = Number(fog["Density"]);
                    if (fog["Albedo"])
                        c.Albedo = Vec3(fog["Albedo"]);
                    if (fog["EdgeFalloff"])
                        c.EdgeFalloff = Number(fog["EdgeFalloff"]);
                    c.Noise      = fog["Noise"].as<bool>(false);
                    c.FollowWind = fog["FollowWind"].as<bool>(false);
                    if (fog["NoiseScale"])
                        c.NoiseScale = Number(fog["NoiseScale"]);
                    if (fog["NoiseAmount"])
                        c.NoiseAmount = Number(fog["NoiseAmount"]);
                    if (fog["NoiseScroll"])
                        c.NoiseScroll = Vec3(fog["NoiseScroll"]);
                    Require(c.NoiseScale > 0 && c.NoiseAmount >= 0 && c.NoiseAmount <= 1, "Invalid fog volume noise");
                    Require(c.Density >= 0 && c.EdgeFalloff >= 0 && c.EdgeFalloff <= 1 &&
                                glm::all(glm::greaterThanEqual(c.Albedo, glm::vec3(0))) &&
                                glm::all(glm::lessThanEqual(c.Albedo, glm::vec3(1))),
                            "Invalid fog volume medium");
                }
                auto loadPolygon = [&](Polygon2D& points) {
                    if (!value["Points"])
                        return;
                    points.clear();
                    for (const YAML::Node p : value["Points"])
                        points.push_back(UIVec2(p, glm::vec2(0)));
                };
                if (node["Light2DComponent"])
                {
                    value.reset(node["Light2DComponent"]);
                    Keys(value,
                         {"Shape",
                          "Color",
                          "Multiply",
                          "GlowLayer",
                          "Sprite",
                          "Layers",
                          "ShadowLayers",
                          "Points",
                          "Strength",
                          "Height",
                          "InnerRadius",
                          "Radius",
                          "InnerAngle",
                          "Angle",
                          "Falloff",
                          "ShadowStrength",
                          "Softness",
                          "Glow"});
                    auto& light = entity.AddComponent<Light2DComponent>();
                    light.Shape = LightShape2D(value["Shape"].as<int>(0));
                    if (value["Color"])
                        light.Color = Vec3(value["Color"]);
                    if (value["Strength"])
                        light.Strength = Number(value["Strength"]);
                    if (value["Height"])
                        light.Height = Number(value["Height"]);
                    if (value["InnerRadius"])
                        light.InnerRadius = Number(value["InnerRadius"]);
                    if (value["Radius"])
                        light.Radius = Number(value["Radius"]);
                    if (value["InnerAngle"])
                        light.InnerAngle = Number(value["InnerAngle"]);
                    if (value["Angle"])
                        light.Angle = Number(value["Angle"]);
                    if (value["Falloff"])
                        light.Falloff = Number(value["Falloff"]);
                    if (value["ShadowStrength"])
                        light.ShadowStrength = Number(value["ShadowStrength"]);
                    if (value["Softness"])
                        light.Softness = Number(value["Softness"]);
                    if (value["Glow"])
                        light.Glow = Number(value["Glow"]);
                    light.Multiply  = value["Multiply"].as<bool>(false);
                    light.GlowLayer = value["GlowLayer"].as<uint32_t>(0);
                    if (value["Sprite"])
                        light.Sprite = Identity(value["Sprite"]);
                    for (const YAML::Node layer : value["Layers"])
                        light.Layers.push_back(layer.as<uint32_t>());
                    for (const YAML::Node layer : value["ShadowLayers"])
                        light.ShadowLayers.push_back(layer.as<uint32_t>());
                    loadPolygon(light.Points);
                }
                if (node["ShadowCaster2DComponent"])
                {
                    value.reset(node["ShadowCaster2DComponent"]);
                    Keys(value, {"Polygon", "Colliders", "SelfShadow", "Points"});
                    auto& caster = entity.AddComponent<ShadowCaster2DComponent>();
                    caster.Shape = value["Polygon"].as<bool>(false) ? ShadowShape2D::Polygon : ShadowShape2D::Outline;
                    if (value["Colliders"].as<bool>(false))
                        caster.Shape = ShadowShape2D::Colliders;
                    caster.SelfShadow = value["SelfShadow"].as<bool>(false);
                    loadPolygon(caster.Points);
                }
                if (node["AreaLightComponent"])
                {
                    value.reset(node["AreaLightComponent"]);
                    Keys(value,
                         {"Color",
                          "Intensity",
                          "UseTemperature",
                          "Temperature",
                          "DiffuseScale",
                          "SpecularScale",
                          "RenderLayers",
                          "VolumetricScattering",
                          "Shape",
                          "Unit",
                          "Width",
                          "Height",
                          "Radius",
                          "Range",
                          "Shadows",
                          "TwoSided",
                          "SourceTexture"});
                    auto& light = entity.AddComponent<AreaLightComponent>();
                    light.Shadows = DecodeShadows(value["Shadows"]);
                    DecodeEmission(value, light);
                    if (value["Shape"])
                    {
                        auto shape = Text(value["Shape"]);
                        Require(shape == "Rectangle" || shape == "Disc", "Invalid area light shape");
                        light.Shape = shape == "Disc" ? AreaLightShape::Disc : AreaLightShape::Rectangle;
                    }
                    if (value["Unit"])
                    {
                        auto unit = Text(value["Unit"]);
                        Require(unit == "Nits" || unit == "Lumens", "Invalid area light unit");
                        light.Unit = unit == "Lumens" ? AreaLightUnit::Lumens : AreaLightUnit::Nits;
                    }
                    if (value["Width"])
                        light.Width = Number(value["Width"]);
                    if (value["Height"])
                        light.Height = Number(value["Height"]);
                    if (value["Radius"])
                        light.Radius = Number(value["Radius"]);
                    if (value["Range"])
                        light.Range = Number(value["Range"]);
                    if (value["TwoSided"])
                        light.TwoSided = value["TwoSided"].as<bool>();
                    if (value["SourceTexture"])
                        light.SourceTexture = Identity(value["SourceTexture"]);
                    Require(light.Width > 0 && light.Height > 0 && light.Radius > 0 && light.Range >= 0,
                            "Invalid area light size or range");
                }
                if (node["ScriptComponent"])
                {
                    entity.AddComponent<ScriptComponent>(DecodeScripts(node["ScriptComponent"]));
                }
                auto readRibbon = [&](const YAML::Node& src, RibbonStyle& style) {
                    float previous = 0;
                    if (src["WidthKeys"])
                    {
                        Require(src["WidthKeys"].IsSequence(), "Width keys must be a list");
                        for (const YAML::Node key : src["WidthKeys"])
                        {
                            auto v = UIVec2(key, glm::vec2(-1));
                            Require(v.x > previous && v.x < 1 && v.y >= 0, "Order width keys between 0 and 1");
                            style.WidthKeys.push_back(v);
                            previous = v.x;
                        }
                    }
                    previous = 0;
                    if (src["ColorStops"])
                    {
                        Require(src["ColorStops"].IsSequence(), "Colour stops must be a list");
                        for (const YAML::Node stop : src["ColorStops"])
                        {
                            float at = Number(stop["At"]);
                            Require(at > previous && at < 1, "Order colour stops between 0 and 1");
                            style.Stops.push_back({at, Vec4(stop["Color"])});
                            previous = at;
                        }
                    }
                    style.Material     = Identity(src["Material"]);
                    style.Color        = Vec4(src["Color"]);
                    style.EndColor     = Vec4(src["EndColor"]);
                    style.Width        = Number(src["Width"]);
                    style.EndWidth     = Number(src["EndWidth"]);
                    style.SortingLayer    = src["SortingLayer"].as<uint32_t>(0);
                    style.MaskInteraction = src["MaskInteraction"].as<int>(0);
                    style.SortingOrder = src["SortingOrder"].as<int>();
                    style.TextureMode  = src["TextureMode"].as<int>();
                    style.Emitting     = src["Emitting"].as<bool>();
                    style.WorldSpace   = src["WorldSpace"].as<bool>();
                    style.Flat         = src["Flat"].as<bool>();
                    style.RoundCorners = src["RoundCorners"].as<bool>();
                    style.RoundEnds    = src["RoundEnds"].as<bool>();
                    style.Lit          = src["Lit"].as<bool>();
                    style.CastShadows  = src["CastShadows"].as<bool>();
                    Require(style.Width >= 0 && style.EndWidth >= 0 && style.TextureMode >= 0 && style.TextureMode <= 2,
                            "Check ribbon widths and texture mode");
                };
                if (node["LineComponent"])
                {
                    value.reset(node["LineComponent"]);
                    Keys(value,
                         {"Material",   "Color",        "EndColor",        "Width",        "EndWidth",    "WidthKeys",
                          "ColorStops", "SortingLayer", "MaskInteraction", "SortingOrder", "TextureMode", "Emitting",
                          "WorldSpace", "Flat",         "RoundCorners",    "RoundEnds",    "Lit",         "CastShadows",
                          "Closed",     "Points"});
                    auto& line = entity.AddComponent<LineComponent>();
                    readRibbon(value, line);
                    line.Closed = value["Closed"].as<bool>();
                    Require(value["Points"].IsSequence(), "Line points must be a list");
                    line.Points.clear();
                    for (const YAML::Node p : value["Points"])
                        line.Points.push_back(Vec3(p));
                }
                if (node["TrailComponent"])
                {
                    value.reset(node["TrailComponent"]);
                    Keys(value, {"Material",
                                 "Color",
                                 "EndColor",
                                 "Width",
                                 "EndWidth",
                                 "WidthKeys",
                                 "ColorStops",
                                 "SortingLayer",
                                 "MaskInteraction",
                                 "SortingOrder",
                                 "TextureMode",
                                 "Emitting",
                                 "WorldSpace",
                                 "Flat",
                                 "RoundCorners",
                                 "RoundEnds",
                                 "Lit",
                                 "CastShadows",
                                 "Lifetime",
                                 "MinimumDistance",
                                 "BreakDistance"});
                    auto& trail = entity.AddComponent<TrailComponent>();
                    readRibbon(value, trail);
                    trail.Lifetime        = Number(value["Lifetime"]);
                    trail.MinimumDistance = Number(value["MinimumDistance"]);
                    trail.BreakDistance   = Number(value["BreakDistance"]);
                    Require(trail.Lifetime >= 0 && trail.MinimumDistance >= 0 && trail.BreakDistance >= 0,
                            "Use nonnegative trail distances and lifetime");
                }
                if (node["SpriteAnimatorComponent"])
                {
                    value.reset(node["SpriteAnimatorComponent"]);
                    Keys(value, {"Asset", "Start", "Speed", "RandomStart", "Unscaled", "Manual", "PlayOnStart"});
                    auto& a       = entity.AddComponent<SpriteAnimatorComponent>();
                    a.Asset       = Identity(value["Asset"]);
                    a.Start       = value["Start"].as<std::string>();
                    a.Speed       = Number(value["Speed"]);
                    a.RandomStart = value["RandomStart"].as<bool>();
                    a.Unscaled    = value["Unscaled"].as<bool>();
                    a.Manual      = value["Manual"].as<bool>();
                    a.PlayOnStart = value["PlayOnStart"].as<bool>();
                }
                if (const YAML::Node group = node["SortingGroupComponent"])
                {
                    Keys(group, {"SortingLayer", "SortingOrder"});
                    entity.AddComponent<SortingGroupComponent>(SortingGroupComponent {
                        group["SortingLayer"].as<uint32_t>(0), group["SortingOrder"].as<int>(0)});
                }
                auto loadSprite = [&](const char* key, SpriteRendererComponent& sprite) {
                    value.reset(node[key]);
                    Keys(value,
                         {"Color",
                          "TilingFactor",
                          "Lighting",
                          "Texture",
                          "TextureAsset",
                          "Material",
                          "CastShadows",
                          "Billboard",
                          "BothSides",
                          "ShadowOnly",
                          "ShadowFacesLight",
                          "FixedNormal",
                          "Normal",
                          "ReceiveShadows",
                          "Sprite",
                          "UVRect",
                          "FlipX",
                          "FlipY",
                          "SortingOrder",
                          "SpriteMask",
                          "LimitMask",
                          "MaskThreshold",
                          "MaskFrom",
                          "MaskTo",
                          "DrawMode",
                          "PivotOffset",
                          "Size",
                          "Repeat",
                          "SortingLayer",
                          "MaskInteraction",
                          "SortByCentre",
                          "PixelSnap",
                          "RenderCustomDepth",
                          "CustomStencil"});
                    sprite.Lighting          = SpriteLighting(value["Lighting"].as<int>(0));
                    sprite.SortingLayer    = value["SortingLayer"].as<uint32_t>(0);
                    sprite.MaskInteraction = value["MaskInteraction"].as<int>(0);
                    sprite.SortByCentre    = value["SortByCentre"].as<bool>(false);
                    sprite.RenderCustomDepth = value["RenderCustomDepth"].as<bool>(false);
                    sprite.CustomStencil     = value["CustomStencil"].as<uint8_t>(0);
                    if (value["PixelSnap"])
                        sprite.PixelSnap = value["PixelSnap"].as<bool>();
                    if (value["Material"])
                        sprite.Material = Identity(value["Material"]);
                    auto&      facing    = sprite.Facing;
                    const auto billboard = value["Billboard"].as<std::string>("Off");
                    Require(billboard == "Off" || billboard == "Camera" || billboard == "Vertical",
                            "Invalid sprite billboard");
                    facing.Billboard        = billboard == "Camera"   ? SpriteBillboard::Camera :
                                              billboard == "Vertical" ? SpriteBillboard::Vertical :
                                                                        SpriteBillboard::Off;
                    facing.BothSides        = value["BothSides"].as<bool>(true);
                    facing.ShadowOnly       = value["ShadowOnly"].as<bool>(false);
                    facing.ShadowFacesLight = value["ShadowFacesLight"].as<bool>(false);
                    facing.FixedNormal      = value["FixedNormal"].as<bool>(false);
                    if (value["Normal"])
                        facing.Normal = Vec3(value["Normal"]);
                    sprite.CastShadows    = value["CastShadows"].as<bool>(true);
                    facing.ShadowOnly &= sprite.CastShadows;
                    facing.BothSides      = !sprite.CastShadows || (!facing.ShadowOnly && facing.BothSides);
                    sprite.ReceiveShadows = value["ReceiveShadows"].as<bool>(true);
                    sprite.Color        = Vec4(value["Color"]);
                    sprite.TilingFactor = Number(value["TilingFactor"]);
                    Require(sprite.TilingFactor >= 0, "Invalid Sprite tiling");
                    // Legacy Texture was a runtime object/path: only TextureAsset has persistent identity.
                    if (value["Sprite"])
                        sprite.Sprite = Identity(value["Sprite"]);
                    if (value["TextureAsset"])
                        sprite.Texture = Identity(value["TextureAsset"]);
                    if (value["UVRect"])
                        sprite.UVRect = Vec4(value["UVRect"]);
                    sprite.FlipX        = value["FlipX"].as<bool>(false);
                    sprite.FlipY        = value["FlipY"].as<bool>(false);
                    sprite.SortingOrder = value["SortingOrder"].as<int>(0);
                    sprite.SpriteMask    = value["SpriteMask"].as<bool>(false);
                    sprite.LimitMask     = value["LimitMask"].as<bool>(false);
                    sprite.MaskThreshold = std::clamp(value["MaskThreshold"].as<float>(.5f), 0.f, 1.f);
                    sprite.MaskFrom      = value["MaskFrom"].as<uint32_t>(0);
                    sprite.MaskTo        = value["MaskTo"].as<uint32_t>(0);
                    const auto mode     = value["DrawMode"].as<std::string>("Simple");
                    sprite.DrawMode     = mode == "Sliced" ? SpriteDrawMode::Sliced :
                                          mode == "Tiled"  ? SpriteDrawMode::Tiled :
                                                             SpriteDrawMode::Simple;
                    if (value["PivotOffset"])
                        sprite.PivotOffset = Vec3(value["PivotOffset"]);
                    sprite.Size         = glm::abs(UIVec2(value["Size"], sprite.Size));
                    sprite.Repeat       = value["Repeat"].as<bool>(false);
                };
                if (node["SpriteRendererComponent"])
                    loadSprite("SpriteRendererComponent", entity.AddComponent<SpriteRendererComponent>());
                if (node["SpriteMaskComponent"])
                {
                    auto& mask = entity.AddComponent<SpriteMaskComponent>();
                    loadSprite("SpriteMaskComponent", mask);
                    mask.SpriteMask = true;
                }
                for (const auto& entry : ComponentRegistry::Runtime().Entries())
                    if (!entry.SceneKey.empty() && node[entry.SceneKey])
                        entry.Deserialize(entity, YAML::Dump(node[entry.SceneKey]));
                MigrateTransformSorting(entity);
            }
            context.clear();
            for (const auto& node : entities)
                if (const auto plugins = node["PluginComponents"])
                {
                    ReadPluginComponents(candidate->GetEntityByUUID(UInt(node["Entity"])), plugins);
                }
            if (const auto collections = root["MaterialParameterCollections"])
            {
                Require(collections.IsSequence() && collections.size() <= MaterialCollectionLimit,
                        "Invalid material parameter collection list size");
                std::vector<AssetID> ids;
                for (const auto& node : collections)
                    ids.push_back(AssetID::FromString(node.as<std::string>()));
                Require(candidate->SetMaterialParameterCollections(std::move(ids)),
                        "Invalid material parameter collection list");
            }
            if (const YAML::Node picture = root["Picture"])
                candidate->PictureOverride = DecodePicture(picture);
            if (root["PostProcess"])
                candidate->SetPostProcessSettings(DecodePostProcess(root["PostProcess"]));
            else
            {
                PostProcessSettings migrated;
                for (auto handle : candidate->m_Registry.view<CameraComponent>())
                {
                    const auto& component = candidate->m_Registry.get<CameraComponent>(handle);
                    if (component.Primary)
                    {
                        migrated = component.SceneCamera.ResolvePostProcess(PostProcessSettings {});
                        break;
                    }
                }
                candidate->SetPostProcessSettings(migrated);
                for (auto handle : candidate->m_Registry.view<CameraComponent>())
                {
                    auto&      camera   = candidate->m_Registry.get<CameraComponent>(handle).SceneCamera;
                    const auto previous = camera.ResolvePostProcess(PostProcessSettings {});
                    camera.SetPostProcessOverride(previous == migrated ? std::nullopt :
                                                                         std::optional<PostProcessSettings>(previous));
                }
            }
            candidate->m_ReconcilingPrefab = true;
            for (const auto& [child, parent] : parents)
            {
                Entity entity = candidate->GetEntityByUUID(UUID(child));
                Entity owner  = candidate->GetEntityByUUID(UUID(parent));
                if (!owner && entity.HasComponent<PrefabAttachmentComponent>())
                {
                    const auto& attachment = entity.GetComponent<PrefabAttachmentComponent>();
                    Entity root = candidate->PendingPrefabParent(attachment);
                    Require(root && root.HasComponent<PrefabInstanceComponent>() &&
                                Scene::PrefabEntityUUID(attachment.Instance, attachment.NodeKey) == UUID(parent),
                            "Invalid pending prefab parent");
                    owner = root;
                }
                Require(owner && candidate->SetParent(entity, owner, {}, false), "Invalid Scene entity parent");
            }
            candidate->m_ReconcilingPrefab = false;
            if (!clipboard)
                candidate->UpdatePrefabs();
            if (renumbered && !clipboard && Log::GetCoreLogger())
                CORE_WARN("Renumbered {0} prefab submission orders in scene {1}", renumbered, candidate->GetName());
            return candidate;
        }
        catch (const std::exception& error)
        {
            return AssetError {AssetErrorCode::InvalidData, (context + error.what()).substr(0, 2048)};
        }
    }
} // namespace Kans
