#include "kspch.h"
#include "SceneSerializer.h"
#include "Kans3D/Scene/Components/SortingOrder.h"
#include <cmath>
#include <cstring>
#include <functional>
#include <mutex>
#include <set>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Animation/AnimationProduct.h"
#include "Kans3D/Animation/ContactTracks.h"
#include "Kans3D/Animation/DeformationProduct.h"
#include "Kans3D/Asset/Runtime/MaterialParameterCollection.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Core/Utilities/YamlFields.h"
#include "Kans3D/Physics/Motion/GeometryCache.h"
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
namespace Kans
{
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

    namespace
    {
        YAML::Node EncodeGeometry(const GeometryCacheComponent& c)
        {
            YAML::Node n;
            n["Start"]    = c.Start;
            n["End"]      = c.End;
            n["Offset"]   = c.Offset;
            n["Rate"]     = c.Rate;
            n["Timeline"] = c.Timeline;
            n["Loop"]     = c.Loop;
            n["Nearest"]  = c.Nearest;
            if (c.Asset.IsValid())
                n["Asset"] = c.Asset.ToString();
            else if (c.Product)
            {
                auto bytes   = c.Product->Encode();
                n["Payload"] = YAML::Binary(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size());
            }
            return n;
        }
        void DecodeGeometry(const YAML::Node& n, GeometryCacheComponent& c)
        {
            c.Start    = n["Start"].as<double>();
            c.End      = n["End"].as<double>();
            c.Offset   = n["Offset"].as<double>();
            c.Rate     = n["Rate"].as<double>();
            c.Timeline = n["Timeline"].as<bool>();
            c.Loop     = n["Loop"].as<bool>();
            c.Nearest  = n["Nearest"].as<bool>();
            if (!std::isfinite(c.Start) || !std::isfinite(c.End) || !std::isfinite(c.Offset) || !std::isfinite(c.Rate))
                throw std::runtime_error("Invalid geometry section");
            if (n["Asset"])
                c.Asset = AssetID::FromString(n["Asset"].as<std::string>());
            else if (n["Payload"])
            {
                auto bytes = n["Payload"].as<YAML::Binary>();
                c.Product  = GeometryCache::Read(bytes.data(), bytes.size());
            }
        }
        constexpr uint64_t SceneBytes    = 64ull * 1024 * 1024;
        constexpr uint64_t EditableBytes = 32ull * 1024 * 1024;
        constexpr size_t   EntityLimit   = 262144;
        void               Require(bool valid, const char* message)
        {
            if (!valid)
                throw std::runtime_error(message);
        }
        // Older files may carry a descriptor alongside authored geometry. Only elide an
        // exact reconstruction, including face attributes and material assignments.
        bool GeneratedGeometry(const EditableMeshComponent& component)
        {
            return component.Shape && component.Mesh == GenerateShape(*component.Shape);
        }
        struct SceneAllocationBudget
        {
            // Ordinary entities have their own count bound. Keep a separate allowance for
            // allocations driven by mesh attributes, material slots and model overrides.
            uint64_t ExtraUnits = 0, TextBytes = 0, MeshBytes = 0;
            void     AddExtra(uint64_t units)
            {
                ExtraUnits += units;
                Require(ExtraUnits <= 1024 * 1024, "Scene mesh and override allocation limit (1048576 units)");
            }
            void     AddEditable(uint64_t bytes, uint64_t attributes, uint64_t materials)
            {
                Require(bytes <= EditableBytes - MeshBytes, "Scene editable payload limit (32 MiB)");
                MeshBytes += bytes;
                AddExtra(16 + attributes * 16 + materials);
            }
            void AddEditable(const EditableMeshComponent& component, bool generated, size_t materials)
            {
                uint64_t bytes      = component.Mesh.Positions.size() * 12ull + component.Mesh.Faces.size() * 4ull;
                uint64_t attributes = 0;
                for (const auto& face : component.Mesh.Faces)
                {
                    bytes += face.Indices.size() * 4ull;
                    if (face.Material || face.SmoothingGroup || !(face.UV == FaceUV {}))
                        ++attributes;
                }
                AddEditable(bytes, generated ? 0 : attributes, materials);
            }
            void Add(size_t textBytes, const ProductModelComponent* model)
            {
                TextBytes += textBytes;
                Require(TextBytes <= SceneBytes, "Scene text limit (64 MiB)");
                if (model)
                {
                    auto valid = ValidateProductModelComponent(*model);
                    if (auto error = std::get_if<AssetError>(&valid))
                        throw std::runtime_error(error->Message);
                    AddExtra(model->Overrides.size() * 8);
                }
            }
        };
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
        AssetID Identity(const YAML::Node& node);

        YAML::Node EncodeScripts(const ScriptComponent& scripts)
        {
            YAML::Node node;
            auto list = node["Entries"] = YAML::Node(YAML::NodeType::Sequence);
            std::set<uint64_t> ids;
            for (const auto& entry : scripts.Entries)
            {
                Require(entry.InstanceID && ids.insert(entry.InstanceID).second, "Invalid script ID");
                Require(entry.ClassName.size() <= 4096 && entry.ClassName.find('\0') == std::string::npos, "Invalid Script name");
                YAML::Node item;
                item["InstanceID"] = entry.InstanceID;
                item["ClassName"] = entry.ClassName;
                item["Enabled"] = entry.Enabled;
                if (entry.Patch) item["Patch"] = true;
                if (entry.OverrideEnabled) item["OverrideEnabled"] = true;
                for (const auto& [key, value] : entry.Fields)
                {
                    item["Fields"][key] = value;
                    if (value.find("$asset") == std::string::npos)
                        continue;
                    VisitStoredScriptAssets(value, [&](const std::string& text) { item["Assets"].push_back(text); });
                }
                list.push_back(item);
            }
            return node;
        }

        ScriptComponent DecodeScripts(const YAML::Node& node)
        {
            if (node["ClassName"])
            {
                Keys(node, {"ClassName"});
                // Legacy files have exactly one slot. IDs are local to the owner.
                ScriptComponent scripts;
                scripts.Entries.push_back({Text(node["ClassName"]), true, 1});
                return scripts;
            }
            Keys(node, {"Entries"});
            const auto list = node["Entries"];
            Require(list.IsSequence(), "Invalid script list");
            ScriptComponent result;
            std::set<uint64_t> ids;
            for (auto item : list)
            {
                Keys(item, {"InstanceID", "ClassName", "Enabled", "Fields", "Assets", "Patch", "OverrideEnabled"});
                auto id = item["InstanceID"].as<uint64_t>();
                Require(id && ids.insert(id).second, "Invalid script ID");
                result.Entries.push_back({Text(item["ClassName"]), item["Enabled"].as<bool>(), id});
                result.Entries.back().Patch = item["Patch"].as<bool>(false);
                result.Entries.back().OverrideEnabled = item["OverrideEnabled"].as<bool>(false);
                if (item["Fields"])
                    result.Entries.back().Fields = item["Fields"].as<std::map<std::string, std::string>>();
            }
            return result;
        }

        YAML::Node EncodeMusicSet(const MusicSetPlayerComponent& component)
        {
            YAML::Node node;
            if (component.Asset.IsValid())
                node["Asset"] = component.Asset.ToString();
            node["BusOverride"]  = component.BusOverride;
            node["InitialState"] = component.InitialState;
            node["PlayOnStart"]  = component.PlayOnStart;
            node["Parameters"]   = YAML::Node(YAML::NodeType::Map);
            for (const auto& [name, value] : component.Parameters)
                node["Parameters"][name] = value;
            return node;
        }

        MusicSetPlayerComponent DecodeMusicSet(const YAML::Node& node)
        {
            Keys(node, {"Asset", "BusOverride", "InitialState", "PlayOnStart", "Parameters"});
            MusicSetPlayerComponent component;
            if (node["Asset"])
                component.Asset = Identity(node["Asset"]);
            if (node["BusOverride"])
                component.BusOverride = Text(node["BusOverride"]);
            if (node["InitialState"])
                component.InitialState = Text(node["InitialState"]);
            if (node["PlayOnStart"])
                component.PlayOnStart = node["PlayOnStart"].as<bool>();
            if (const auto parameters = node["Parameters"])
            {
                Require(parameters.IsMap(), "Music set parameters must be a map");
                for (const auto& pair : parameters)
                    Require(component.Parameters.emplace(Text(pair.first), Number(pair.second)).second,
                            "Duplicate music set parameter override");
            }
            return component;
        }

        YAML::Node EncodeAudioSource(const AudioSourceComponent& c)
        {
            YAML::Node v;
            v["Clip"] = c.Clip.ToString();
            if (c.Kind)
                v["Kind"] = int(*c.Kind);
            if (c.GetSourceKind() == AudioSourceKind::Generator || c.Generator != AudioGeneratorFormat {})
            {
                v["GeneratorChannels"]   = c.Generator.Channels;
                v["GeneratorSampleRate"] = c.Generator.SampleRate;
            }
            if (c.Event.IsValid())
                v["Event"] = c.Event.ToString();
            if (c.AttenuationAsset.IsValid())
                v["AttenuationAsset"] = c.AttenuationAsset.ToString();
            if (!(c.Shape == AudioEmitterShape {}))
            {
                auto shape      = v["Shape"];
                shape["Type"]   = int(c.Shape.Type);
                shape["Radius"] = c.Shape.Radius;
                auto extents    = shape["HalfExtents"];
                extents.SetStyle(YAML::EmitterStyle::Flow);
                for (int axis = 0; axis < 3; ++axis)
                    extents.push_back(c.Shape.HalfExtents[axis]);
                shape["Length"] = c.Shape.Length;
            }
            v["Attenuation"]    = int(c.Attenuation);
            v["Volume"]         = c.Volume;
            v["Pitch"]          = c.Pitch;
            v["PlayOnStart"]    = c.PlayOnStart;
            v["Loop"]           = c.Loop;
            v["Spatial"]        = c.Spatial;
            if (c.Spatializer)
                v["Spatializer"] = int(*c.Spatializer);
            if (c.SpatialBlend)
                v["SpatialBlend"] = *c.SpatialBlend;
            if (c.Occlusion != AudioOcclusionOverrides {})
                v["AcousticOcclusion"] = EncodeAudioOcclusion(c.Occlusion);
            v["Pan"]            = c.Pan;
            if (!c.ReverbZoneSend)
                v["ReverbZoneSend"] = false;
            if (c.PinToCenter)
                v["PinToCenter"] = true;
            if (c.LfeSendDb != AudioSendOffDb)
                v["LfeSendDb"] = c.LfeSendDb;
            v["MinDistance"]    = c.MinDistance;
            v["MaxDistance"]    = c.MaxDistance;
            v["Rolloff"]        = c.Rolloff;
            v["DopplerFactor"]  = c.DopplerFactor;
            v["ConeInnerAngle"] = c.ConeInnerAngle;
            v["ConeOuterAngle"] = c.ConeOuterAngle;
            v["ConeOuterGain"]  = c.ConeOuterGain;
            if (c.Bus != MasterAudioBus)
                v["Bus"] = c.Bus;
            if (c.Priority != DefaultAudioVoicePriority)
                v["Priority"] = static_cast<unsigned>(c.Priority);
            if (!c.ConcurrencyGroup.empty())
                v["ConcurrencyGroup"] = c.ConcurrencyGroup;
            return v;
        }

        YAML::Node EncodeAudioReverbZone(const AudioReverbZoneComponent& zone)
        {
            YAML::Node node;
            node["Shape"]  = zone.Shape == AudioReverbZoneShape::Sphere ? "Sphere" : "Box";
            node["Radius"] = zone.Radius;
            auto extents   = node["HalfExtents"];
            extents.SetStyle(YAML::EmitterStyle::Flow);
            for (int axis = 0; axis < 3; ++axis)
                extents.push_back(zone.HalfExtents[axis]);
            node["FadeDistance"] = zone.FadeDistance;
            node["Bus"]          = zone.Bus;
            node["SendDb"]       = zone.SendDb;
            node["Priority"]     = zone.Priority;
            return node;
        }

        AudioReverbZoneComponent DecodeAudioReverbZone(const YAML::Node& node)
        {
            Keys(node, {"Shape", "Radius", "HalfExtents", "FadeDistance", "Bus", "SendDb", "Priority"});
            AudioReverbZoneComponent zone;
            if (node["Shape"])
            {
                const auto shape = Text(node["Shape"]);
                Require(shape == "Sphere" || shape == "Box", "Invalid audio reverb zone shape");
                zone.Shape = shape == "Box" ? AudioReverbZoneShape::Box : AudioReverbZoneShape::Sphere;
            }
            if (node["Radius"])
                zone.Radius = Number(node["Radius"]);
            if (const auto extents = node["HalfExtents"])
            {
                Require(extents.IsSequence() && extents.size() == 3, "Expected three reverb zone half extents");
                for (int axis = 0; axis < 3; ++axis)
                    zone.HalfExtents[axis] = Number(extents[axis]);
            }
            if (node["FadeDistance"])
                zone.FadeDistance = Number(node["FadeDistance"]);
            if (node["Bus"])
                zone.Bus = Text(node["Bus"]);
            if (node["SendDb"])
                zone.SendDb = node["SendDb"].as<float>();
            if (node["Priority"])
                zone.Priority = node["Priority"].as<int>();
            Require(zone.Radius >= 0 && glm::all(glm::greaterThanEqual(zone.HalfExtents, glm::vec3(0))) &&
                        zone.FadeDistance >= 0 && IsValidAudioBusLevel(zone.SendDb),
                    "Invalid audio reverb zone range");
            return zone;
        }

        AudioSourceComponent DecodeAudioSource(const YAML::Node& node)
        {
            Keys(node,
                 {"Clip",
                  "Event",
                  "Kind",
                  "GeneratorChannels",
                  "GeneratorSampleRate",
                  "AttenuationAsset",
                  "Shape",
                  "Bus",
                  "Priority",
                  "ConcurrencyGroup",
                  "Volume",
                  "Pitch",
                  "PlayOnStart",
                  "Loop",
                  "Spatial",
                  "Spatializer",
                  "SpatialBlend",
                  "AcousticOcclusion",
                  "Pan",
                  "ReverbZoneSend",
                  "LfeSendDb",
                  "PinToCenter",
                  "Attenuation",
                  "MinDistance",
                  "MaxDistance",
                  "Rolloff",
                  "DopplerFactor",
                  "ConeInnerAngle",
                  "ConeOuterAngle",
                  "ConeOuterGain"});
            AudioSourceComponent c;
            if (node["Kind"])
            {
                const int kind = node["Kind"].as<int>();
                Require(kind >= int(AudioSourceKind::Clip) && kind <= int(AudioSourceKind::Generator),
                        "Invalid audio source kind");
                c.Kind = static_cast<AudioSourceKind>(kind);
            }
            Require(c.Kind == AudioSourceKind::Generator || node["Clip"] || node["Event"],
                    "AudioSourceComponent requires Clip or Event");
            if (node["GeneratorChannels"])
                c.Generator.Channels = node["GeneratorChannels"].as<uint32_t>();
            if (node["GeneratorSampleRate"])
                c.Generator.SampleRate = node["GeneratorSampleRate"].as<uint32_t>();
            Require(c.Generator.IsValid(), "Invalid audio generator format");
            if (node["Clip"])
                c.Clip = AssetID::FromString(Text(node["Clip"]));
            if (node["Event"])
                c.Event = AssetID::FromString(Text(node["Event"]));
            if (node["AttenuationAsset"])
                c.AttenuationAsset = AssetID::FromString(Text(node["AttenuationAsset"]));
            if (const auto shape = node["Shape"])
            {
                Keys(shape, {"Type", "Radius", "HalfExtents", "Length"});
                const int type = shape["Type"].as<int>();
                Require(type >= 0 && type <= int(AudioSourceShape::Line), "Invalid audio source shape");
                c.Shape.Type = static_cast<AudioSourceShape>(type);
                if (shape["Radius"])
                    c.Shape.Radius = Number(shape["Radius"]);
                if (shape["Length"])
                    c.Shape.Length = Number(shape["Length"]);
                if (const auto extents = shape["HalfExtents"])
                {
                    Require(extents.IsSequence() && extents.size() == 3, "Expected three audio box half extents");
                    for (int axis = 0; axis < 3; ++axis)
                        c.Shape.HalfExtents[axis] = Number(extents[axis]);
                }
                Require(c.Shape.Radius >= 0 && c.Shape.Length >= 0 &&
                            glm::all(glm::greaterThanEqual(c.Shape.HalfExtents, glm::vec3(0))),
                        "Audio source shape dimensions must be nonnegative");
            }
            if (node["Bus"])
                c.Bus = Text(node["Bus"]);
            if (node["Priority"])
            {
                const auto priority = node["Priority"].as<int>();
                Require(priority >= 0 && priority <= 255, "Invalid audio voice priority");
                c.Priority = static_cast<uint8_t>(priority);
            }
            if (node["ConcurrencyGroup"])
                c.ConcurrencyGroup = Text(node["ConcurrencyGroup"]);
            c.Volume               = Number(node["Volume"]);
            c.Pitch                = Number(node["Pitch"]);
            c.PlayOnStart          = node["PlayOnStart"].as<bool>();
            c.Loop                 = node["Loop"].as<bool>();
            c.Spatial              = node["Spatial"].as<bool>();
            if (node["Spatializer"])
            {
                const auto mode = node["Spatializer"].as<int>();
                Require(mode == int(AudioSpatializer::Panning) || mode == int(AudioSpatializer::HRTF),
                        "Invalid audio source Spatializer");
                c.Spatializer = static_cast<AudioSpatializer>(mode);
            }
            if (const auto occlusion = node["AcousticOcclusion"])
                c.Occlusion = DecodeAudioOcclusion(occlusion);
            if (node["SpatialBlend"])
            {
                c.SpatialBlend = Number(node["SpatialBlend"]);
                Require(*c.SpatialBlend >= 0 && *c.SpatialBlend <= 1, "Invalid audio source SpatialBlend");
            }
            c.Pan                  = Number(node["Pan"]);
            if (node["ReverbZoneSend"])
                c.ReverbZoneSend = node["ReverbZoneSend"].as<bool>();
            if (node["PinToCenter"])
                c.PinToCenter = node["PinToCenter"].as<bool>();
            if (node["LfeSendDb"])
                c.LfeSendDb = node["LfeSendDb"].as<float>();
            Require(IsValidAudioBusLevel(c.LfeSendDb), "Invalid audio source LfeSendDb");
            const auto attenuation = node["Attenuation"].as<int>();
            Require(attenuation >= 0 && attenuation <= int(AudioAttenuationModel::Exponential),
                    "Invalid audio attenuation model");
            c.Attenuation    = static_cast<AudioAttenuationModel>(attenuation);
            c.MinDistance    = Number(node["MinDistance"]);
            c.MaxDistance    = Number(node["MaxDistance"]);
            c.Rolloff        = Number(node["Rolloff"]);
            c.DopplerFactor  = Number(node["DopplerFactor"]);
            c.ConeInnerAngle = Number(node["ConeInnerAngle"]);
            c.ConeOuterAngle = Number(node["ConeOuterAngle"]);
            c.ConeOuterGain  = Number(node["ConeOuterGain"]);
            Require(c.Volume >= 0 && c.Volume <= 4 && c.Pitch > 0 && c.Pitch <= 4 && c.Pan >= -1 && c.Pan <= 1 &&
                        c.MinDistance > 0 && c.MaxDistance >= c.MinDistance && c.Rolloff >= 0 && c.DopplerFactor >= 0 &&
                        c.ConeInnerAngle >= 0 && c.ConeInnerAngle <= c.ConeOuterAngle && c.ConeOuterAngle <= 360 &&
                        c.ConeOuterGain >= 0 && c.ConeOuterGain <= 1,
                    "Invalid audio source range");
            return c;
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
        template<typename T>
        YAML::Node Vector(T value, size_t count)
        {
            YAML::Node node;
            for (size_t i = 0; i < count; ++i)
            {
                Require(std::isfinite(value[i]), "Non-finite Scene vector");
                node.push_back(value[i]);
            }
            return node;
        }
#include "PoseDriverYaml.inl"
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
        YAML::Node  EncodeModel(const ProductModelComponent& component)
        {
            auto valid = ValidateProductModelComponent(component);
            if (auto error = std::get_if<AssetError>(&valid))
                throw std::runtime_error(error->Message);
            YAML::Node node;
            node["Model"]     = IdentityText(component.Model);
            node["Overrides"] = YAML::Node(YAML::NodeType::Sequence);
            for (const auto& item : component.Overrides)
            {
                YAML::Node value;
                value["Authored"]    = IdentityText(item.Authored);
                value["Replacement"] = IdentityText(item.Replacement);
                node["Overrides"].push_back(value);
            }
            return node;
        }
        ProductModelComponent DecodeModel(const YAML::Node& node)
        {
            // DrawUniforms was written by an earlier format and is ignored.
            Keys(node, {"Model", "Overrides", "DrawUniforms"});
            ProductModelComponent result;
            result.Model   = Identity(node["Model"]);
            auto overrides = node["Overrides"];
            Require(overrides.IsSequence() && overrides.size() <= 64, "Invalid Scene Material overrides");
            for (const auto& value : overrides)
            {
                Keys(value, {"Authored", "Replacement"});
                result.Overrides.push_back({Identity(value["Authored"]), Identity(value["Replacement"])});
            }
            auto valid = ValidateProductModelComponent(result);
            if (auto error = std::get_if<AssetError>(&valid))
                throw std::runtime_error(error->Message);
            return result;
        }
        Mobility DecodeMobility(const YAML::Node& value)
        {
            if (!value)
                return Mobility::Movable;
            const auto name = Text(value);
            Require(name == "Static" || name == "Movable", "Invalid mobility");
            return name == "Static" ? Mobility::Static : Mobility::Movable;
        }
        YAML::Node EncodeTransform(const TransformComponent& transform)
        {
            YAML::Node value;
            value["Position"] = Vector(transform.Position, 3);
            value["Rotation"] = Vector(transform.Rotation, 3);
            value["Scale"]    = Vector(transform.Scale, 3);
            if (transform.RenderLayers)
                value["RenderLayers"] = transform.RenderLayers;
            if (transform.CastWhenHidden)
                value["CastWhenHidden"] = true;
            if (transform.SortingLayer != 0)
                value["SortingLayer"] = transform.SortingLayer;
            if (transform.SortingOrder != 0)
                value["SortingOrder"] = transform.SortingOrder;
            if (transform.SortingGroup != false)
                value["SortingGroup"] = transform.SortingGroup;
            if (transform.SortByCentre != false)
                value["SortByCentre"] = transform.SortByCentre;
            if (transform.SortingOverride != 0)
                value["SortingOverride"] = transform.SortingOverride;
            if (transform.MaskInteraction != 0)
                value["MaskInteraction"] = transform.MaskInteraction;
            if (transform.SortingAxis != glm::vec3(0, 1, 0))
                value["SortingAxis"] = Vector(transform.SortingAxis, 3);
            if (transform.RenderMobility == Mobility::Static)
                value["Mobility"] = "Static";
            // Preserve an imported matrix without a TRS round trip.
            if (transform.ImportedMatrix)
            {
                const auto matrix = transform.GetTransform();
                for (size_t c = 0; c < 4; ++c)
                    for (size_t r = 0; r < 4; ++r)
                        value["Matrix"].push_back(matrix[c][r]);
            }
            return value;
        }
        TransformComponent DecodeTransform(const YAML::Node& value)
        {
            Keys(value,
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
            TransformComponent result {Vec3(value["Position"]), Vec3(value["Rotation"]), Vec3(value["Scale"])};
            result.RenderMobility = DecodeMobility(value["Mobility"]);
            result.RenderLayers   = value["RenderLayers"].as<uint32_t>(0);
            result.CastWhenHidden = value["CastWhenHidden"].as<bool>(false);
            result.SortingLayer    = value["SortingLayer"].as<uint32_t>(0);
            result.SortingOrder    = value["SortingOrder"].as<int>(0);
            result.SortingGroup    = value["SortingGroup"].as<bool>(false);
            result.SortByCentre    = value["SortByCentre"].as<bool>(false);
            result.SortingOverride = value["SortingOverride"].as<int>(0);
            result.MaskInteraction = value["MaskInteraction"].as<int>(0);
            if (value["SortingAxis"])
                result.SortingAxis = Vec3(value["SortingAxis"]);
            if (const auto matrix = value["Matrix"])
            {
                Require(matrix.IsSequence() && matrix.size() == 16, "Invalid transform matrix");
                glm::mat4 decoded;
                for (size_t c = 0; c < 4; ++c)
                    for (size_t r = 0; r < 4; ++r)
                        decoded[c][r] = Number(matrix[c * 4 + r]);
                result.ImportedMatrix   = decoded;
                result.ImportedPosition = result.Position;
                result.ImportedRotation = result.Rotation;
                result.ImportedScale    = result.Scale;
            }
            return result;
        }
        YAML::Node EncodeFog(const FogSettings& authored)
        {
            const auto f = authored.Validated();
            YAML::Node n;
            VisitFogFields([&](const char* key, auto member, const char*) {
                const auto& value = f.*member;
                using T = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<T, glm::vec3>)
                    n[key] = Vector(value, 3);
                else
                {
                    if constexpr (std::is_same_v<T, float>)
                        if (member == &FogSettings::StartDistance && value == 0)
                            return;
                    n[key] = value;
                }
            });
            return n;
        }
        FogSettings DecodeFog(const YAML::Node& n)
        {
            FogSettings f;
            f.GridPixelSize = 8;
            size_t count = 0;
            VisitFogFields([&](const char* key, auto member, const char*) {
                if (!n[key])
                    return;
                ++count;
                using T = std::decay_t<decltype(f.*member)>;
                if constexpr (std::is_same_v<T, glm::vec3>)
                    f.*member = Vec3(n[key]);
                else if constexpr (std::is_same_v<T, float>)
                    f.*member = Number(n[key]);
                else
                    f.*member = n[key].as<T>();
            });
            Require(n.IsMap() && n.size() == count, "Duplicate/unknown fog field");
            return f.Validated();
        }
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
        YAML::Node EncodeContactShadows(const ContactShadowSettings& settings)
        {
            auto       s = settings.Validated();
            YAML::Node n;
            n["Enabled"]   = s.Enabled;
            n["Length"]    = s.Length;
            n["Thickness"] = s.Thickness;
            return n;
        }
        ContactShadowSettings DecodeContactShadows(const YAML::Node& n)
        {
            ContactShadowSettings s;
            if (!n)
                return s;
            Keys(n, {"Enabled", "Length", "Thickness"});
            if (n["Enabled"])
                s.Enabled = n["Enabled"].as<bool>();
            if (n["Length"])
                s.Length = Number(n["Length"]);
            if (n["Thickness"])
                s.Thickness = Number(n["Thickness"]);
            return s.Validated();
        }
        std::string ReadMethod(const YAML::Node& node, const char* field,
                               std::initializer_list<const char*> choices)
        {
            const auto value = node.IsScalar() ? node.Scalar() : YAML::Dump(node);
            std::string allowed;
            for (auto choice : choices)
            {
                if (value == choice)
                    return value;
                if (!allowed.empty())
                    allowed += ", ";
                allowed += choice;
            }
            throw std::runtime_error(std::string(field) + ".Method '" + value + "' must be one of " + allowed);
        }

        YAML::Node EncodeShadows(const ShadowSettings& settings)
        {
            const auto s = settings.Validated();
            YAML::Node n;
            n["Enabled"]       = s.Enabled;
            n["Resolution"]    = s.Resolution;
            n["ConstantBias"]  = s.ConstantBias;
            n["SlopeBias"]     = s.SlopeBias;
            n["NormalOffset"]  = s.NormalOffset;
            n["Filter"]        = uint32_t(s.Filter);
            n["Method"] = s.Method == ShadowMethod::RayTraced ? "RayTraced" : "ShadowMap";
            n["AngularRadius"] = s.AngularRadius;
            n["SourceRadius"]  = s.SourceRadius;
            n["Cascades"]      = s.Cascades;
            n["Lambda"]        = s.Lambda;
            n["MaxDistance"]   = s.MaxDistance;
            n["Blend"]         = s.Blend;
            return n;
        }
        ShadowSettings DecodeShadows(const YAML::Node& n, ShadowSettings s = {})
        {
            s.Method = ShadowMethod::ShadowMap;
            if (!n)
                return s;
            Keys(n,
                 {"Enabled",
                  "Resolution",
                  "ConstantBias",
                  "SlopeBias",
                  "NormalOffset",
                  "Filter",
                  "Method",
                  "AngularRadius",
                  "SourceRadius",
                  "Cascades",
                  "Lambda",
                  "MaxDistance",
                  "Blend"});
            if (n["Enabled"])
                s.Enabled = n["Enabled"].as<bool>();
            if (n["Resolution"])
                s.Resolution = SceneIndex(n["Resolution"]);
            if (n["ConstantBias"])
                s.ConstantBias = Number(n["ConstantBias"]);
            if (n["SlopeBias"])
                s.SlopeBias = Number(n["SlopeBias"]);
            if (n["NormalOffset"])
                s.NormalOffset = Number(n["NormalOffset"]);
            if (n["Filter"])
                s.Filter = static_cast<ShadowFilter>(SceneIndex(n["Filter"]));
            if (n["Method"])
            {
                auto method = ReadMethod(n["Method"], "Shadows", {"ShadowMap", "RayTraced"});
                if (method == "RayTraced")
                    s.Method = ShadowMethod::RayTraced;
            }
            if (n["AngularRadius"])
                s.AngularRadius = Number(n["AngularRadius"]);
            if (n["SourceRadius"])
                s.SourceRadius = Number(n["SourceRadius"]);
            if (n["Cascades"])
                s.Cascades = SceneIndex(n["Cascades"]);
            if (n["Lambda"])
                s.Lambda = Number(n["Lambda"]);
            if (n["MaxDistance"])
                s.MaxDistance = Number(n["MaxDistance"]);
            if (n["Blend"])
                s.Blend = Number(n["Blend"]);
            return s.Validated();
        }
        YAML::Node EncodeText(const TextComponent& c)
        {
            YAML::Node n;
            if (c.SortingLayer)
                n["SortingLayer"] = c.SortingLayer;
            if (c.SortingOrder)
                n["SortingOrder"] = c.SortingOrder;
            if (c.Lighting != SpriteLighting::Material)
                n["Lighting"] = int(c.Lighting);
            if (c.MaskInteraction)
                n["MaskInteraction"] = c.MaskInteraction;
            n["Text"]           = c.Text;
            n["Font"]           = IdentityText(c.Font);
            n["Language"]       = c.Language;
            n["Size"]           = c.Size;
            n["Color"]          = Vector(c.Color, 4);
            n["Horizontal"]     = uint32_t(c.Alignment.Horizontal);
            n["Vertical"]       = uint32_t(c.Alignment.Vertical);
            n["WrapWidth"]      = c.WrapWidth;
            n["BoxHeight"]      = c.BoxHeight;
            n["LineSpacing"]    = c.LineSpacing;
            n["LetterSpacing"]  = c.LetterSpacing;
            n["Overflow"]       = uint32_t(c.Overflow);
            n["OutlineWidth"]   = c.Outline.Width;
            n["OutlineColor"]   = Vector(c.Outline.Color, 4);
            n["ShadowOffset"]   = Vector(c.Shadow.Offset, 2);
            n["ShadowSoftness"] = c.Shadow.Softness;
            n["ShadowColor"]    = Vector(c.Shadow.Color, 4);
            n["Billboard"]      = uint32_t(c.Billboard);
            n["AlwaysOnTop"]    = c.AlwaysOnTop;
            n["DoubleSided"]    = c.DoubleSided;
            n["CastShadows"]    = c.CastShadows;
            return n;
        }
        TextComponent DecodeText(const YAML::Node& n)
        {
            Keys(n,
                 {"SortingLayer",   "SortingOrder",  "MaskInteraction", "Lighting", "Text",         "Font",         "Language",
                  "Size",           "Color",         "Horizontal",      "Vertical",     "WrapWidth",    "BoxHeight",
                  "LineSpacing",    "LetterSpacing", "Overflow",        "OutlineWidth", "OutlineColor", "ShadowOffset",
                  "ShadowSoftness", "ShadowColor",   "Billboard",       "AlwaysOnTop",  "DoubleSided",  "CastShadows"});
            TextComponent c;
            c.SortingLayer    = n["SortingLayer"].as<uint32_t>(0);
            c.SortingOrder    = n["SortingOrder"].as<int>(0);
            c.MaskInteraction = n["MaskInteraction"].as<int>(0);
            c.Lighting = SpriteLighting(n["Lighting"].as<int>(0));
            Require(n["Text"].IsScalar(), "Missing text content");
            c.Text = n["Text"].as<std::string>();
            Require(c.Text.size() <= 1024 * 1024 && c.Text.find('\0') == std::string::npos, "Invalid text content");
            c.Font       = Identity(n["Font"]);
            c.Language   = Text(n["Language"]);
            c.Size       = Number(n["Size"]);
            c.Color      = Vec4(n["Color"]);
            const auto h = SceneIndex(n["Horizontal"]), v = SceneIndex(n["Vertical"]), o = SceneIndex(n["Overflow"]),
                       b = SceneIndex(n["Billboard"]);
            Require(h <= 2 && v <= 3 && o <= 3 && b <= 2, "Invalid text enum");
            c.Alignment.Horizontal = TextHorizontalAlignment(h);
            c.Alignment.Vertical   = TextPivotVertical(v);
            c.Overflow             = TextOverflow(o);
            c.Billboard            = TextBillboard(b);
            c.WrapWidth            = Number(n["WrapWidth"]);
            c.BoxHeight            = Number(n["BoxHeight"]);
            c.LineSpacing          = Number(n["LineSpacing"]);
            c.LetterSpacing        = Number(n["LetterSpacing"]);
            c.Outline.Width        = Number(n["OutlineWidth"]);
            c.Outline.Color        = Vec4(n["OutlineColor"]);
            Require(n["ShadowOffset"].IsSequence() && n["ShadowOffset"].size() == 2, "Invalid text shadow offset");
            c.Shadow.Offset   = {Number(n["ShadowOffset"][0]), Number(n["ShadowOffset"][1])};
            c.Shadow.Softness = Number(n["ShadowSoftness"]);
            c.Shadow.Color    = Vec4(n["ShadowColor"]);
            c.AlwaysOnTop     = n["AlwaysOnTop"].as<bool>();
            c.DoubleSided     = n["DoubleSided"].as<bool>();
            c.CastShadows     = n["CastShadows"].as<bool>();
            Require(c.Size > 0 && c.WrapWidth >= 0 && c.BoxHeight >= 0 && c.LineSpacing > 0 && c.Outline.Width >= 0 &&
                        c.Shadow.Softness >= 0,
                    "Invalid text dimensions");
            return c;
        }
        YAML::Node EncodeDeformation(const MeshDeformation& settings)
        {
            YAML::Node node(YAML::NodeType::Map);
            if (settings.Mode != SkinningMode::Linear)
                node["Mode"] = int(settings.Mode);
            if (settings.BlendTexture)
                node["BlendTexture"] = IdentityText(*settings.BlendTexture);
            if (settings.BlendChannel)
                node["BlendChannel"] = settings.BlendChannel;
            for (const auto& d : settings.Stack)
            {
                YAML::Node entry;
                entry["Type"] = int(d.Type);
                if (d.Space != DeformerSpace::Object)
                    entry["Space"] = int(d.Space);
                if (!d.Enabled)
                    entry["Enabled"] = false;
                if (d.MaskTexture)
                    entry["MaskTexture"] = IdentityText(*d.MaskTexture);
                if (d.RecomputeNormals)
                    entry["RecomputeNormals"] = *d.RecomputeNormals;
                if (d.PoseDriver)
                    entry["PoseDriver"] = true;
                if (d.Mask != -1)
                    entry["Mask"] = d.Mask;
                if (d.Weight != 1)
                    entry["Weight"] = d.Weight;
                if (d.Amount != .01f)
                    entry["Amount"] = d.Amount;
                if (d.Radius != .5f)
                    entry["Radius"] = d.Radius;
                if (d.HalfLength)
                    entry["HalfLength"] = d.HalfLength;
                if (d.Falloff)
                    entry["Falloff"] = d.Falloff;
                if (d.Entity)
                    entry["Entity"] = d.Entity;
                if (!d.Driver.empty())
                    entry["Driver"] = d.Driver;
                if (d.Shader.IsValid())
                    entry["Shader"] = IdentityText(d.Shader);
                for (int i = 0; i < 3; ++i)
                    if (d.Offset[i])
                        entry[std::string(1, "XYZ"[i])] = d.Offset[i];
                node["Stack"].push_back(entry);
            }
            return node;
        }
        MeshDeformation DecodeDeformation(const YAML::Node& node)
        {
            Keys(node, {"Mode", "BlendChannel", "BlendTexture", "Stack"});
            MeshDeformation settings;
            if (node["Mode"])
                settings.Mode = SkinningMode(node["Mode"].as<int>());
            if (node["BlendTexture"])
                settings.BlendTexture = Identity(node["BlendTexture"]);
            if (node["BlendChannel"])
                settings.BlendChannel = node["BlendChannel"].as<int>();
            Require(unsigned(settings.Mode) <= 2 && unsigned(settings.BlendChannel) < 4,
                    "Invalid skinning mode or channel");
            auto stack = node["Stack"];
            if (!stack)
                return settings;
            Require(stack.IsSequence() && stack.size() <= 256, "Invalid deformer stack");
            for (auto e : stack)
            {
                Keys(e,
                     {"Type",
                      "Space",
                      "Enabled",
                      "Mask",
                      "MaskTexture",
                      "RecomputeNormals",
                      "PoseDriver",
                      "Weight",
                      "Amount",
                      "Radius",
                      "HalfLength",
                      "Falloff",
                      "Driver",
                      "Entity",
                      "Shader",
                      "X",
                      "Y",
                      "Z"});
                auto& d = settings.Stack.emplace_back();
                d.Type  = DeformerType(e["Type"].as<int>());
                if (e["Space"])
                    d.Space = DeformerSpace(e["Space"].as<int>());
                if (e["Enabled"])
                    d.Enabled = e["Enabled"].as<bool>();
                if (e["MaskTexture"])
                    d.MaskTexture = Identity(e["MaskTexture"]);
                if (e["RecomputeNormals"])
                    d.RecomputeNormals = e["RecomputeNormals"].as<bool>();
                if (e["PoseDriver"])
                    d.PoseDriver = e["PoseDriver"].as<bool>();
                if (e["Mask"])
                    d.Mask = e["Mask"].as<int>();
                if (e["Entity"])
                    d.Entity = e["Entity"].as<uint64_t>();
                if (e["Driver"])
                    d.Driver = Text(e["Driver"]);
                if (e["Shader"])
                    d.Shader = Identity(e["Shader"]);
                auto scalar = [&](const char* key, float& value) {
                    if (e[key])
                        value = e[key].as<float>();
                    Require(std::isfinite(value), "Non-finite deformer parameter");
                };
                scalar("Weight", d.Weight);
                scalar("Amount", d.Amount);
                scalar("Radius", d.Radius);
                scalar("HalfLength", d.HalfLength);
                scalar("Falloff", d.Falloff);
                scalar("X", d.Offset.x);
                scalar("Y", d.Offset.y);
                scalar("Z", d.Offset.z);
                Require(unsigned(d.Type) <= 3 && unsigned(d.Space) <= 2 && d.Mask >= -1 && d.Mask <= 3 &&
                            d.Weight >= 0 && d.Weight <= 1 && d.Radius >= 0 && d.HalfLength >= 0 && d.Falloff >= 0,
                        "Invalid deformer");
            }
            return settings;
        }
        YAML::Node EncodeMesh(const MeshComponent& mesh)
        {
            YAML::Node value;
            if (mesh.SortingLayer)
                value["SortingLayer"] = mesh.SortingLayer;
            if (mesh.SortingOrder)
                value["SortingOrder"] = mesh.SortingOrder;
            value["Mesh"]        = IdentityText(mesh.Mesh);
            value["CastShadows"] = mesh.CastShadows;
            if (mesh.RenderCustomDepth)
                value["RenderCustomDepth"] = true;
            if (mesh.CustomStencil)
                value["CustomStencil"] = uint32_t(mesh.CustomStencil);
            value["ReceiveShadows"] = mesh.ReceiveShadows;
            if (mesh.Deformation != MeshDeformation {})
                value["Deformation"] = EncodeDeformation(mesh.Deformation);
            if (mesh.CullScreenSize > 0.f)
                value["CullScreenSize"] = mesh.CullScreenSize;
            value["Materials"]      = YAML::Node(YAML::NodeType::Sequence);
            Require(mesh.Materials.size() <= 65536, "Too many mesh materials");
            for (auto material : mesh.Materials)
                value["Materials"].push_back(IdentityText(material));
            if (mesh.Section)
                value["Section"] = *mesh.Section;
            return value;
        }
        MeshComponent DecodeMesh(const YAML::Node& value)
        {
            Keys(value,
                 {"SortingLayer",
                  "SortingOrder",
                  "Mesh",
                  "Materials",
                  "Section",
                  "CastShadows",
                  "ReceiveShadows",
                  "RenderCustomDepth",
                  "CustomStencil",
                  "Deformation",
                  "CullScreenSize"});
            MeshComponent mesh;
            mesh.SortingLayer = value["SortingLayer"].as<uint32_t>(0);
            mesh.SortingOrder = value["SortingOrder"].as<int>(0);
            mesh.Mesh = Identity(value["Mesh"]);
            if (value["Deformation"])
                mesh.Deformation = DecodeDeformation(value["Deformation"]);
            if (value["RenderCustomDepth"])
                mesh.RenderCustomDepth = value["RenderCustomDepth"].as<bool>();
            if (value["CustomStencil"])
            {
                const auto stencil = value["CustomStencil"].as<uint32_t>();
                Require(stencil <= 255, "Invalid custom stencil");
                mesh.CustomStencil = uint8_t(stencil);
            }
            if (value["CastShadows"])
                mesh.CastShadows = value["CastShadows"].as<bool>();
            if (value["ReceiveShadows"])
                mesh.ReceiveShadows = value["ReceiveShadows"].as<bool>();
            Require(value["Materials"].IsSequence() && value["Materials"].size() <= 65536, "Invalid mesh materials");
            for (const auto& material : value["Materials"])
                mesh.Materials.push_back(Identity(material));
            if (value["CullScreenSize"])
            {
                mesh.CullScreenSize = value["CullScreenSize"].as<float>();
                Require(std::isfinite(mesh.CullScreenSize) && mesh.CullScreenSize >= 0.f && mesh.CullScreenSize <= 1.f,
                        "Invalid mesh cull screen size");
            }
            if (value["Section"])
                mesh.Section = SceneIndex(value["Section"]);
            return mesh;
        }
        const char* ShapeNames[] =
            {"Cube", "Plane", "Sphere", "Cylinder", "Cone", "Torus", "Stairs", "Arch", "Pipe", "Prism"};
        const std::pair<const char*, float ShapeDesc::*> ShapeFloats[] = {{"Width", &ShapeDesc::Width},
                                                                          {"Depth", &ShapeDesc::Depth},
                                                                          {"Height", &ShapeDesc::Height},
                                                                          {"Radius", &ShapeDesc::Radius},
                                                                          {"MajorRadius", &ShapeDesc::MajorRadius},
                                                                          {"MinorRadius", &ShapeDesc::MinorRadius},
                                                                          {"OuterRadius", &ShapeDesc::OuterRadius},
                                                                          {"Thickness", &ShapeDesc::Thickness},
                                                                          {"Angle", &ShapeDesc::Angle}};
        const std::pair<const char*, int ShapeDesc::*>   ShapeInts[] = {{"Segments", &ShapeDesc::Segments},
                                                                        {"Rings", &ShapeDesc::Rings},
                                                                        {"Sides", &ShapeDesc::Sides},
                                                                        {"HeightSegments", &ShapeDesc::HeightSegments},
                                                                        {"Rows", &ShapeDesc::Rows},
                                                                        {"Columns", &ShapeDesc::Columns},
                                                                        {"Steps", &ShapeDesc::Steps}};
        YAML::Node                                       FlowVector(glm::vec2 v)
        {
            auto node = Vector(v, 2);
            node.SetStyle(YAML::EmitterStyle::Flow);
            return node;
        }
        YAML::Node EncodeShape(ShapeDesc d)
        {
            Sanitize(d);
            const ShapeDesc defaults;
            YAML::Node      node;
            node["Type"] = ShapeNames[int(d.Type)];
            if (d.Size != defaults.Size)
                node["Size"] = Vector(d.Size, 3);
            if (d.Subdivisions != defaults.Subdivisions)
                for (int i = 0; i < 3; ++i)
                    node["Subdivisions"].push_back(d.Subdivisions[i]);
            for (auto [name, member] : ShapeFloats)
                if (d.*member != defaults.*member)
                    node[name] = d.*member;
            for (auto [name, member] : ShapeInts)
                if (d.*member != defaults.*member)
                    node[name] = d.*member;
            if (!d.SideWalls)
                node["SideWalls"] = false;
            node.SetStyle(YAML::EmitterStyle::Flow);
            return node;
        }
        ShapeDesc DecodeShape(const YAML::Node& node)
        {
            Keys(node, {"Type",        "Size",           "Subdivisions", "Width",     "Depth", "Height",   "Radius",
                        "MajorRadius", "MinorRadius",    "OuterRadius",  "Thickness", "Angle", "Segments", "Rings",
                        "Sides",       "HeightSegments", "Rows",         "Columns",   "Steps", "SideWalls"});
            ShapeDesc d;
            auto      type = Text(node["Type"]);
            auto      it   = std::find(std::begin(ShapeNames), std::end(ShapeNames), type);
            Require(it != std::end(ShapeNames), "Unknown shape type");
            d.Type = ShapeType(it - std::begin(ShapeNames));
            if (node["Size"])
                d.Size = Vec3(node["Size"]);
            if (node["Subdivisions"])
            {
                auto values = node["Subdivisions"];
                Require(values.IsSequence() && values.size() == 3, "Invalid shape subdivisions");
                for (int i = 0; i < 3; ++i)
                    d.Subdivisions[i] = values[i].as<int>();
            }
            for (auto [name, member] : ShapeFloats)
                if (node[name])
                    d.*member = Number(node[name]);
            for (auto [name, member] : ShapeInts)
                if (node[name])
                    d.*member = node[name].as<int>();
            if (node["SideWalls"])
                d.SideWalls = node["SideWalls"].as<bool>();
            Sanitize(d);
            return d;
        }
        constexpr char Base64Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string    EncodeWords(const std::vector<uint32_t>& words)
        {
            std::string  text;
            const size_t bytes = words.size() * 4;
            text.reserve((bytes + 2) / 3 * 4);
            const auto byte = [&](size_t index) { return (words[index / 4] >> (8 * (index % 4))) & 255u; };
            for (size_t i = 0; i < bytes; i += 3)
            {
                uint32_t value = byte(i) << 16;
                if (i + 1 < bytes)
                    value |= byte(i + 1) << 8;
                if (i + 2 < bytes)
                    value |= byte(i + 2);
                text += Base64Alphabet[value >> 18];
                text += Base64Alphabet[(value >> 12) & 63];
                text += i + 1 < bytes ? Base64Alphabet[(value >> 6) & 63] : '=';
                text += i + 2 < bytes ? Base64Alphabet[value & 63] : '=';
            }
            return text;
        }
        uint64_t PackedBytes(const YAML::Node& node)
        {
            Require(node.IsScalar(), "Missing packed editable array");
            const auto& text = node.Scalar();
            Require(text.size() % 4 == 0 && text.size() <= (EditableBytes + 2) / 3 * 4,
                    "Invalid packed editable array size");
            uint64_t bytes = text.size() / 4 * 3;
            if (!text.empty() && text.back() == '=')
                --bytes;
            if (text.size() > 1 && text[text.size() - 2] == '=')
                --bytes;
            Require(bytes % 4 == 0, "Packed editable array is not a uint32 stream");
            return bytes;
        }
        std::vector<uint32_t> DecodeWords(const YAML::Node& node, uint64_t bytes)
        {
            static const auto table = [] {
                std::array<int, 256> values;
                values.fill(-1);
                for (int i = 0; i < 64; ++i)
                    values[uint8_t(Base64Alphabet[i])] = i;
                return values;
            }();
            const auto&           text = node.Scalar();
            std::vector<uint32_t> words(size_t(bytes / 4), 0);
            size_t                cursor = 0;
            for (size_t i = 0; i < text.size(); i += 4)
            {
                uint32_t value   = 0;
                int      padding = 0;
                for (int j = 0; j < 4; ++j)
                {
                    const auto c = uint8_t(text[i + j]);
                    if (c == '=')
                    {
                        Require(i + 4 == text.size() && j >= 2, "Invalid base64 padding");
                        ++padding;
                        value <<= 6;
                    }
                    else
                    {
                        Require(padding == 0 && table[c] >= 0, "Invalid base64 character");
                        value = (value << 6) | uint32_t(table[c]);
                    }
                }
                Require((padding != 1 || (value & 255) == 0) && (padding != 2 || (value & 65535) == 0),
                        "Noncanonical base64 padding bits");
                for (int j = 0; j < 3 - padding; ++j)
                {
                    Require(cursor < bytes, "Invalid packed editable length");
                    words[cursor / 4] |= ((value >> (16 - 8 * j)) & 255u) << (8 * (cursor % 4));
                    ++cursor;
                }
            }
            Require(cursor == bytes, "Invalid packed editable length");
            return words;
        }
        YAML::Node EncodeEditable(const EditableMeshComponent& c, bool referencesOnly)
        {
            auto error = c.Mesh.Validate();
            if (!error.empty())
                throw std::runtime_error(error);
            Require(c.Materials.size() <= 65536, "Too many editable mesh materials");
            YAML::Node            node;
            if (c.SortingLayer)
                node["SortingLayer"] = c.SortingLayer;
            if (c.SortingOrder)
                node["SortingOrder"] = c.SortingOrder;
            if (!referencesOnly && !GeneratedGeometry(c))
            {
                std::vector<uint32_t> positions, sizes, indices;
                positions.reserve(c.Mesh.Positions.size() * 3);
                sizes.reserve(c.Mesh.Faces.size());
                for (auto p : c.Mesh.Positions)
                    for (int axis = 0; axis < 3; ++axis)
                    {
                        uint32_t bits;
                        static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
                        std::memcpy(&bits, &p[axis], 4);
                        positions.push_back(bits);
                    }
                for (uint32_t f = 0; f < c.Mesh.Faces.size(); ++f)
                {
                    const auto& face = c.Mesh.Faces[f];
                    sizes.push_back(uint32_t(face.Indices.size()));
                    indices.insert(indices.end(), face.Indices.begin(), face.Indices.end());
                    if (!face.Material && !face.SmoothingGroup && face.UV == FaceUV {})
                        continue;
                    YAML::Node value;
                    value["Face"] = f;
                    if (face.Material)
                        value["Material"] = face.Material;
                    if (face.SmoothingGroup)
                        value["SmoothingGroup"] = face.SmoothingGroup;
                    if (face.UV.Scale != glm::vec2(1))
                        value["Scale"] = FlowVector(face.UV.Scale);
                    if (face.UV.Offset != glm::vec2(0))
                        value["Offset"] = FlowVector(face.UV.Offset);
                    if (face.UV.Rotation != 0)
                        value["Rotation"] = face.UV.Rotation;
                    value.SetStyle(YAML::EmitterStyle::Flow);
                    node["FaceAttributes"].push_back(value);
                }
                node["Positions"] = EncodeWords(positions);
                node["FaceSizes"] = EncodeWords(sizes);
                node["Indices"]   = EncodeWords(indices);
            }
            if (c.Shape)
                node["Shape"] = EncodeShape(*c.Shape);
            node["Materials"] = YAML::Node(YAML::NodeType::Sequence);
            for (auto material : c.Materials)
                node["Materials"].push_back(IdentityText(material));
            node["Materials"].SetStyle(YAML::EmitterStyle::Flow);
            if (c.RenderCustomDepth)
                node["RenderCustomDepth"] = true;
            if (c.CustomStencil)
                node["CustomStencil"] = uint32_t(c.CustomStencil);
            if (!c.CastShadows)
                node["CastShadows"] = false;
            if (!c.ReceiveShadows)
                node["ReceiveShadows"] = false;
            return node;
        }
        EditableMeshComponent DecodeEditable(const YAML::Node& node, SceneAllocationBudget& budget)
        {
            Keys(node,
                 {"SortingLayer",
                  "SortingOrder",
                  "Positions",
                  "FaceSizes",
                  "Indices",
                  "FaceAttributes",
                  "Shape",
                  "Materials",
                  "CastShadows",
                  "RenderCustomDepth",
                  "CustomStencil",
                  "ReceiveShadows"});
            const auto positions = node["Positions"], sizes = node["FaceSizes"], indices = node["Indices"],
                       attributes = node["FaceAttributes"], materials = node["Materials"];
            EditableMeshComponent c;
            c.SortingLayer = node["SortingLayer"].as<uint32_t>(0);
            c.SortingOrder = node["SortingOrder"].as<int>(0);
            if (node["Shape"])
                c.Shape = DecodeShape(node["Shape"]);
            if (c.Shape && !positions && !sizes && !indices && !attributes)
            {
                Require(materials.IsSequence() && materials.size() <= 65536, "Invalid primitive materials");
                RegenerateShape(c);
                budget.AddEditable(c, true, materials.size());
            }
            else
            {
                const auto positionBytes = PackedBytes(positions), sizeBytes = PackedBytes(sizes),
                           indexBytes = PackedBytes(indices);
                Require(positionBytes % 12 == 0 && sizeBytes / 4 <= indexBytes / 12 && materials.IsSequence() &&
                            materials.size() <= 65536 &&
                            (!attributes || (attributes.IsSequence() && attributes.size() <= sizeBytes / 4)),
                        "Invalid packed editable array counts");
                // Charge all decoded bytes before allocating any decoded arrays or polygon storage.
                budget.AddEditable(
                    positionBytes + sizeBytes + indexBytes, attributes ? attributes.size() : 0, materials.size());
                const auto faceSizes = DecodeWords(sizes, sizeBytes);
                uint64_t   corners   = 0;
                for (auto count : faceSizes)
                {
                    Require(count >= 3 && count <= indexBytes / 4 - corners, "Invalid packed face size");
                    corners += count;
                }
                Require(corners == indexBytes / 4, "Packed face sizes do not match indices");
                const auto            positionWords = DecodeWords(positions, positionBytes),
                                      indexWords    = DecodeWords(indices, indexBytes);
                c.Mesh.Positions.resize(size_t(positionBytes / 12));
                for (size_t i = 0; i < positionWords.size(); ++i)
                    std::memcpy(&c.Mesh.Positions[i / 3][i % 3], &positionWords[i], 4);
                for (auto index : indexWords)
                    Require(index < c.Mesh.Positions.size(), "Packed face index out of range");
                c.Mesh.Faces.resize(faceSizes.size());
                size_t cursor = 0;
                for (size_t f = 0; f < faceSizes.size(); ++f)
                {
                    c.Mesh.Faces[f].Indices.assign(indexWords.begin() + cursor, indexWords.begin() + cursor + faceSizes[f]);
                    cursor += faceSizes[f];
                }
                std::set<uint32_t> seen;
                if (attributes)
                    for (const auto& value : attributes)
                    {
                        Keys(value, {"Face", "Material", "SmoothingGroup", "Scale", "Offset", "Rotation"});
                        auto f = SceneIndex(value["Face"]);
                        Require(f < c.Mesh.Faces.size() && seen.insert(f).second, "Invalid/duplicate face attribute index");
                        auto& face = c.Mesh.Faces[f];
                        if (value["Material"])
                            face.Material = SceneIndex(value["Material"]);
                        if (value["SmoothingGroup"])
                            face.SmoothingGroup = SceneIndex(value["SmoothingGroup"]);
                        const auto vec2 = [&](const YAML::Node& v) {
                            Require(v.IsSequence() && v.size() == 2, "Invalid editable UV vector");
                            return glm::vec2(Number(v[0]), Number(v[1]));
                        };
                        if (value["Scale"])
                            face.UV.Scale = vec2(value["Scale"]);
                        if (value["Offset"])
                            face.UV.Offset = vec2(value["Offset"]);
                        if (value["Rotation"])
                            face.UV.Rotation = Number(value["Rotation"]);
                    }
            }
            for (const auto& material : materials)
                c.Materials.push_back(Identity(material));
            if (node["RenderCustomDepth"])
                c.RenderCustomDepth = node["RenderCustomDepth"].as<bool>();
            if (node["CustomStencil"])
            {
                const auto stencil = node["CustomStencil"].as<uint32_t>();
                Require(stencil <= 255, "Invalid custom stencil");
                c.CustomStencil = uint8_t(stencil);
            }
            if (node["CastShadows"])
                c.CastShadows = node["CastShadows"].as<bool>();
            if (node["ReceiveShadows"])
                c.ReceiveShadows = node["ReceiveShadows"].as<bool>();
            if (auto error = c.Mesh.Validate(); !error.empty())
                throw std::runtime_error(error);
            return c;
        }
        YAML::Node EncodeUIScreen(const UIScreenComponent& c)
        {
            YAML::Node n;
            n["UI"]        = IdentityText(c.UI);
            n["SortOrder"] = c.SortOrder;
            n["Visible"]   = c.Visible;
            if (c.Mode != UIScreenMode::Overlay)
                n["Mode"] = int(c.Mode);
            if (!c.InitialFocus.empty())
                n["InitialFocus"] = c.InitialFocus;
            if (!c.CloseOnBack)
                n["CloseOnBack"] = false;
            if (c.UseSafeArea)
                n["UseSafeArea"] = true;
            return n;
        }
        YAML::Node EncodeUIWorld(const UIWorldComponent& c)
        {
            Require(std::isfinite(c.WorldSize.x) && std::isfinite(c.WorldSize.y) && c.WorldSize.x > 0 &&
                        c.WorldSize.y > 0 && int(c.Billboard) >= 0 && int(c.Billboard) <= 2,
                    "Invalid world UI size/billboard");
            YAML::Node n;
            if (c.SortingLayer)
                n["SortingLayer"] = c.SortingLayer;
            if (c.SortingOrder)
                n["SortingOrder"] = c.SortingOrder;
            n["UI"]          = IdentityText(c.UI);
            n["WorldSize"]   = UIEncode(c.WorldSize);
            n["SortOrder"]   = c.SortOrder;
            n["Visible"]     = c.Visible;
            n["Billboard"]   = int(c.Billboard);
            n["AlwaysOnTop"] = c.AlwaysOnTop;
            n["DoubleSided"] = c.DoubleSided;
            return n;
        }
        UIScreenComponent DecodeUIScreen(const YAML::Node& n)
        {
            Keys(n, {"UI", "SortOrder", "Visible", "Mode", "InitialFocus", "CloseOnBack", "UseSafeArea"});
            UIScreenComponent c;
            if (n["Mode"])
            {
                int mode = n["Mode"].as<int>();
                Require(mode >= 0 && mode <= 2, "Invalid screen mode");
                c.Mode = UIScreenMode(mode);
            }
            if (n["InitialFocus"])
                c.InitialFocus = n["InitialFocus"].as<std::string>();
            if (n["CloseOnBack"])
                c.CloseOnBack = n["CloseOnBack"].as<bool>();
            if (n["UseSafeArea"])
                c.UseSafeArea = n["UseSafeArea"].as<bool>();
            c.UI        = Identity(n["UI"]);
            c.SortOrder = n["SortOrder"].as<int>(0);
            c.Visible   = n["Visible"].as<bool>(true);
            return c;
        }
        UIWorldComponent DecodeUIWorld(const YAML::Node& n)
        {
            Keys(n,
                 {"SortingLayer",
                  "SortingOrder",
                  "UI",
                  "WorldSize",
                  "Billboard",
                  "AlwaysOnTop",
                  "DoubleSided",
                  "SortOrder",
                  "Visible"});
            UIWorldComponent c;
            c.SortingLayer = n["SortingLayer"].as<uint32_t>(0);
            c.SortingOrder = n["SortingOrder"].as<int>(0);
            c.UI          = Identity(n["UI"]);
            c.WorldSize   = UIVec2(n["WorldSize"], c.WorldSize);
            c.SortOrder   = n["SortOrder"].as<int>(0);
            c.Visible     = n["Visible"].as<bool>(true);
            c.Billboard   = TextBillboard(n["Billboard"].as<int>(0));
            c.AlwaysOnTop = n["AlwaysOnTop"].as<bool>(false);
            c.DoubleSided = n["DoubleSided"].as<bool>(true);
            EncodeUIWorld(c);
            return c;
        }
        YAML::Node EncodeRegion(const VolumeComponent& p)
        {
            YAML::Node n;
            if (p.Profile.IsValid())
                n["Profile"] = p.Profile.ToString();
            n["Shape"] = int(p.Shape);
            if (p.CaptureOcclusion || p.CaptureResolution != 512 || p.CaptureDirection != glm::vec3(0,-1,0))
            {
                n["CaptureOcclusion"] = p.CaptureOcclusion;
                n["CaptureResolution"] = p.CaptureResolution;
                n["CaptureDirection"] = Vector(p.CaptureDirection, 3);
            }
            for (int i = 0; i < 3; ++i)
                n["HalfExtents"].push_back(p.HalfExtents[i]);
            n["Radius"] = p.Radius;
            n["BlendDistance"] = p.BlendDistance;
            n["Priority"] = p.Priority;
            n["Weight"] = p.Weight;
            n["Enabled"] = p.Enabled;
            return n;
        }

        VolumeComponent DecodeRegion(const YAML::Node& n)
        {
            Keys(n, {"Profile", "Shape", "HalfExtents", "Radius", "BlendDistance", "Priority", "Weight", "Enabled",
                     "CaptureOcclusion", "CaptureResolution", "CaptureDirection"});
            VolumeComponent p;
            p.CaptureOcclusion = n["CaptureOcclusion"].as<bool>(false);
            p.CaptureResolution = std::clamp(n["CaptureResolution"].as<int>(512), 16, 2048);
            if (n["CaptureDirection"])
                p.CaptureDirection = Vec3(n["CaptureDirection"]);
            if (n["Profile"])
                p.Profile = Identity(n["Profile"]);
            p.Shape = VolumeShape(n["Shape"].as<int>());
            Require(p.Shape >= VolumeShape::Global && p.Shape <= VolumeShape::Sphere, "Invalid volume shape");
            for (int i = 0; i < 3; ++i)
                p.HalfExtents[i] = Number(n["HalfExtents"][i]);
            p.Radius = Number(n["Radius"]);
            p.BlendDistance = Number(n["BlendDistance"]);
            p.Priority = Number(n["Priority"]);
            p.Weight = std::clamp(Number(n["Weight"]), 0.f, 1.f);
            p.Enabled = n["Enabled"].as<bool>();
            return p;
        }

        YAML::Node EncodeVolume(const IrradianceVolumeComponent& p)
        {
            YAML::Node value;
            value["Extents"] = Vector(p.Extents, 3);
            value["Mode"] = int(p.Mode);
            value["ProbeSpacing"] = p.ProbeSpacing;
            value["BlendDistance"] = p.BlendDistance;
            value["Importance"] = p.Importance;
            value["Intensity"] = p.Intensity;
            value["NormalBias"] = p.NormalBias;
            value["ViewBias"] = p.ViewBias;
            value["SHOrder"] = int(p.SHOrder);
            value["CaptureResolution"] = p.CaptureResolution;
            value["ValidityThreshold"] = p.ValidityThreshold;
            value["Baked"] = IdentityText(p.Baked);
            value["BakeSignature"] = p.BakeSignature;
            return value;
        }
        IrradianceVolumeComponent DecodeVolume(const YAML::Node& value)
        {
            Keys(value, {"Mode", "Extents", "ProbeSpacing", "BlendDistance", "Importance", "Intensity", "NormalBias", "ViewBias", "SHOrder", "CaptureResolution", "ValidityThreshold", "Baked", "BakeSignature"});
            IrradianceVolumeComponent p;
            p.Mode = IrradianceVolumeMode(value["Mode"].as<int>(0));
            Require(p.Mode == IrradianceVolumeMode::Baked || p.Mode == IrradianceVolumeMode::Realtime,
                    "Invalid irradiance volume mode");
            if (value["Extents"]) p.Extents = Vec3(value["Extents"]);
            if (value["ProbeSpacing"]) p.ProbeSpacing = Number(value["ProbeSpacing"]);
            if (value["BlendDistance"]) p.BlendDistance = Number(value["BlendDistance"]);
            if (value["Importance"]) p.Importance = value["Importance"].as<int>();
            if (value["Intensity"]) p.Intensity = Number(value["Intensity"]);
            if (value["NormalBias"]) p.NormalBias = Number(value["NormalBias"]);
            if (value["ViewBias"]) p.ViewBias = Number(value["ViewBias"]);
            if (value["SHOrder"]) p.SHOrder = IrradianceOrder(value["SHOrder"].as<int>());
            if (value["CaptureResolution"]) p.CaptureResolution = value["CaptureResolution"].as<uint32_t>();
            if (value["ValidityThreshold"]) p.ValidityThreshold = Number(value["ValidityThreshold"]);
            if (value["Baked"]) p.Baked = Identity(value["Baked"]);
            if (value["BakeSignature"]) p.BakeSignature = value["BakeSignature"].as<uint64_t>();
            Require(glm::all(glm::greaterThan(p.Extents, glm::vec3(0))) && p.ProbeSpacing > 0 &&
                    p.BlendDistance >= 0 && p.NormalBias >= 0 && p.ViewBias >= 0 && p.Intensity >= 0 &&
                    p.ValidityThreshold >= 0 && p.ValidityThreshold <= 1 &&
                    (p.SHOrder == IrradianceOrder::L1 || p.SHOrder == IrradianceOrder::L2) &&
                    (p.CaptureResolution == 16 || p.CaptureResolution == 32 || p.CaptureResolution == 64),
                    "Invalid irradiance volume");
            return p;
        }

        YAML::Node EncodeProbe(const ReflectionProbeComponent& p)
        {
            YAML::Node value;
            value["Mode"] = int(p.Mode);
            value["Shape"] = int(p.Shape);
            value["Extents"] = Vector(p.Extents, 3);
            value["Radius"] = p.Radius;
            value["BlendDistance"] = p.BlendDistance;
            value["BoxProjection"] = p.BoxProjection;
            value["SeparateProjection"] = p.SeparateProjection;
            value["ProjectionExtents"] = Vector(p.ProjectionExtents, 3);
            value["ProjectionOffset"] = Vector(p.ProjectionOffset, 3);
            value["CaptureOffset"] = Vector(p.CaptureOffset, 3);
            value["Importance"] = p.Importance;
            value["Intensity"] = p.Intensity;
            value["Resolution"] = p.Resolution;
            value["CaptureNearClip"] = p.CaptureNearClip;
            value["RefreshMode"] = int(p.RefreshMode);
            value["TimeSlicing"] = p.TimeSlicing;
            value["Custom"] = IdentityText(p.Custom);
            value["Baked"] = IdentityText(p.Baked);
            value["BakeSignature"] = p.BakeSignature;
            return value;
        }

        ReflectionProbeComponent DecodeProbe(const YAML::Node& value)
        {
            Keys(value, {"Mode", "Shape", "Extents", "Radius", "BlendDistance", "BoxProjection", "SeparateProjection", "ProjectionExtents", "ProjectionOffset", "CaptureOffset", "Importance", "Intensity", "Resolution", "CaptureNearClip", "RefreshMode", "TimeSlicing", "Custom", "Baked", "BakeSignature"});
            ReflectionProbeComponent p;
            if (value["Mode"]) p.Mode = ReflectionProbeMode(value["Mode"].as<int>());
            if (value["Shape"]) p.Shape = ReflectionProbeShape(value["Shape"].as<int>());
            if (value["Extents"]) p.Extents = Vec3(value["Extents"]);
            if (value["Radius"]) p.Radius = Number(value["Radius"]);
            if (value["BlendDistance"]) p.BlendDistance = Number(value["BlendDistance"]);
            if (value["BoxProjection"]) p.BoxProjection = value["BoxProjection"].as<bool>();
            if (value["SeparateProjection"]) p.SeparateProjection = value["SeparateProjection"].as<bool>();
            if (value["ProjectionExtents"]) p.ProjectionExtents = Vec3(value["ProjectionExtents"]);
            if (value["ProjectionOffset"]) p.ProjectionOffset = Vec3(value["ProjectionOffset"]);
            if (value["CaptureOffset"]) p.CaptureOffset = Vec3(value["CaptureOffset"]);
            if (value["Importance"]) p.Importance = value["Importance"].as<int>();
            if (value["Intensity"]) p.Intensity = Number(value["Intensity"]);
            if (value["Resolution"]) p.Resolution = value["Resolution"].as<uint32_t>();
            if (value["CaptureNearClip"]) p.CaptureNearClip = Number(value["CaptureNearClip"]);
            if (value["RefreshMode"]) p.RefreshMode = ProbeRefreshMode(value["RefreshMode"].as<int>());
            if (value["TimeSlicing"]) p.TimeSlicing = value["TimeSlicing"].as<bool>();
            if (value["Custom"]) p.Custom = Identity(value["Custom"]);
            if (value["Baked"]) p.Baked = Identity(value["Baked"]);
            if (value["BakeSignature"]) p.BakeSignature = value["BakeSignature"].as<uint64_t>();
            Require(unsigned(p.Mode) <= 2 && unsigned(p.Shape) <= 1 && unsigned(p.RefreshMode) <= 2 &&
                    p.Radius > 0 && p.BlendDistance >= 0 && p.CaptureNearClip > 0 &&
                    glm::all(glm::greaterThan(p.Extents, glm::vec3(0))) &&
                    glm::all(glm::greaterThan(p.ProjectionExtents, glm::vec3(0))) &&
                    (p.Resolution == 64 || p.Resolution == 128 || p.Resolution == 256 || p.Resolution == 512),
                    "Invalid reflection probe");
            return p;
        }

        // A YAML tag keeps the original scalar format readable by older projects.
        void
        WritePluginComponent(YAML::Node row, const std::string& name, const std::string& owner, const std::string& text)
        {
            YAML::Node value(text);
            if (!owner.empty())
                value.SetTag("kans:" + owner);
            // Keep the scalar format unless two different owners use the same component name.
            auto slot = row["PluginComponents"][name];
            if (!slot)
                slot = value;
            else
            {
                if (slot.IsScalar())
                {
                    auto previous = YAML::Clone(slot);
                    slot = YAML::Node(YAML::NodeType::Sequence);
                    slot.push_back(previous);
                }
                slot.push_back(value);
            }
        }

        // Use the ordinary entity codec so component fields and validation stay identical.
        YAML::Node EncodePartComponents(const EntitySnapshot& edits, Ref<Scene>& scratch)
        {
            if (!scratch)
                scratch = CreateRef<Scene>();
            auto part = scratch->CreateEntity("Part");
            VisitPrefabComponents([&](const char*, auto member) {
                const auto& slot = edits.*member;
                using T = typename std::decay_t<decltype(slot)>::value_type;
                if (slot)
                    part.AddComponent<T>(*slot);
            });
            if (edits.MissingPlugins)
                part.AddComponent<MissingPluginComponents>(*edits.MissingPlugins);
            auto row = SceneSerializer::SerializeRow(part);
            // DestroyEntity stops playback, which a copied Timeline player can share with the source.
            if (part.HasComponent<TimelinePlayerComponent>())
                part.GetComponent<TimelinePlayerComponent>().Player.reset();
            scratch->DestroyEntity(part);
            row.remove("Entity");
            row.remove("TagComponent");
            row.remove("TransformComponent");
            const auto& entries = ComponentRegistry::Runtime().Entries();
            for (const auto& [name, text] : edits.PluginComponents)
            {
                auto it = std::find_if(
                    entries.begin(), entries.end(), [&name = name](const auto& entry) { return entry.Name == name; });
                if (it != entries.end() && !it->SceneKey.empty())
                    row[it->SceneKey] = YAML::Load(text);
                else
                    WritePluginComponent(row, name, it == entries.end() ? "" : it->PluginModule, text);
            }
            return row;
        }

        bool PartComponentKey(const std::string& key)
        {
            bool known = false;
            VisitPrefabComponents([&](const char* name, auto) { known |= key == name; });
            for (const auto& entry : ComponentRegistry::Runtime().Entries())
                known |= !entry.SceneKey.empty() && entry.SceneKey == key;
            return known;
        }

        using PartDecoder = std::function<std::shared_ptr<const EntitySnapshot>(const YAML::Node&)>;

        YAML::Node PartDocument(const YAML::Node& fields)
        {
            Require(fields.IsMap(), "Invalid part components");
            YAML::Node row;
            row["Entity"] = 1;
            row["TagComponent"]["Tag"] = "Part";
            row["TransformComponent"] = EncodeTransform(TransformComponent {});
            for (const auto& pair : fields)
            {
                const auto key = Text(pair.first);
                Require(PartComponentKey(key) || key == "PluginComponents", "Unknown part component");
                // Keep the scratch row independent of the full document's YAML arena.
                row[key] = YAML::Clone(pair.second);
            }
            YAML::Node document;
            document["Version"] = 1;
            document["Scene"] = "Part";
            document["Entities"].push_back(row);
            document["PostProcess"] = YAML::Node(YAML::NodeType::Map);
            return document;
        }

        using OverrideMap = std::map<std::string, PrefabNodeOverride>;
        YAML::Node EncodeOverrides(const OverrideMap& overrides, unsigned depth, Ref<Scene>& scratch)
        {
            Require(depth <= 64 && overrides.size() <= 65536, "Too many or too deeply nested prefab overrides");
            YAML::Node list(YAML::NodeType::Sequence);
            for (const auto& [key, change] : overrides)
            {
                Require(!key.empty() && key.size() <= 4096, "Invalid prefab node key");
                if (change.Empty())
                    continue;
                YAML::Node item;
                item["Node"]    = key;
                item["Removed"] = change.Removed;
                for (const auto& field : change.Fields)
                {
                    YAML::Node edit;
                    edit["Path"] = field.Path;
                    if (field.Value.empty())
                        edit["Erase"] = true;
                    else
                        edit["Value"] = YAML::Load(field.Value);
                    if (field.Added)
                        edit["Added"] = true;
                    item["Fields"].push_back(edit);
                }
                if (change.Components)
                    item["Components"] = EncodePartComponents(*change.Components, scratch);
                if (!change.RemovedComponents.empty())
                    item["RemovedComponents"] = change.RemovedComponents;
                if (change.RemovedScripts)
                    item["RemovedScripts"] = *change.RemovedScripts;
                if (!change.Nested.empty())
                    item["Nested"] = EncodeOverrides(change.Nested, depth + 1, scratch);
                if (change.RenderCustomDepth)
                    item["RenderCustomDepth"] = *change.RenderCustomDepth;
                if (change.CustomStencil)
                    item["CustomStencil"] = uint32_t(*change.CustomStencil);
                if (change.Deformation)
                    item["Deformation"] = EncodeDeformation(*change.Deformation);
                if (change.CullScreenSize)
                    item["CullScreenSize"] = *change.CullScreenSize;
                if (change.RigidBody)
                    item["RigidBodyComponent"] = PhysicsYaml::Encode(*change.RigidBody);
                if (change.BoxCollider)
                    item["BoxColliderComponent"] = PhysicsYaml::Encode(*change.BoxCollider);
                if (change.SphereCollider)
                    item["SphereColliderComponent"] = PhysicsYaml::Encode(*change.SphereCollider);
                if (change.CapsuleCollider)
                    item["CapsuleColliderComponent"] = PhysicsYaml::Encode(*change.CapsuleCollider);
                if (change.MeshCollider)
                    item["MeshColliderComponent"] = PhysicsYaml::Encode(*change.MeshCollider);
                if (change.CharacterController)
                    item["CharacterControllerComponent"] = PhysicsYaml::Encode(*change.CharacterController);
                if (change.Joint)
                    item["JointComponent"] = PhysicsYaml::Encode(*change.Joint);
                if (change.ReflectionProbe)
                    item["ReflectionProbeComponent"] = EncodeProbe(*change.ReflectionProbe);
                if (change.Volume)
                    item["VolumeComponent"] = EncodeRegion(*change.Volume);
                if (change.IrradianceVolume)
                    item["IrradianceVolumeComponent"] = EncodeVolume(*change.IrradianceVolume);
                if (change.GlobalWind)
                    item["WindZoneComponent"] = PhysicsYaml::Encode(*change.GlobalWind);
                if (change.Scripts)
                    item["ScriptComponent"] = EncodeScripts(*change.Scripts);
                if (change.MusicSet)
                    item["MusicSetPlayerComponent"] = EncodeMusicSet(*change.MusicSet);
                if (change.AudioSource)
                    item["AudioSourceComponent"] = EncodeAudioSource(*change.AudioSource);
                if (change.AudioReverbZone)
                    item["AudioReverbZoneComponent"] = EncodeAudioReverbZone(*change.AudioReverbZone);
                if (change.ForceField)
                    item["ForceFieldComponent"] = PhysicsYaml::Encode(*change.ForceField);
                if (change.Ragdoll)
                    item["RagdollComponent"] = PhysicsYaml::Encode(*change.Ragdoll);
                if (change.Particles)
                    item["ParticleSystemComponent"] = EncodeParticleSystem(*change.Particles);
                if (change.Vehicle)
                    item["VehicleComponent"] = PhysicsYaml::Encode(*change.Vehicle);
                if (change.MotionCollider)
                    item["MotionColliderComponent"] = PhysicsYaml::Encode(*change.MotionCollider);
                if (change.AimConstraint)
                    item["AimConstraintComponent"] = EncodeAimConstraint(*change.AimConstraint);
                if (change.MultiParentConstraint)
                    item["MultiParentConstraintComponent"] = EncodeMultiParentConstraint(*change.MultiParentConstraint);
                if (change.SurfaceAnchor)
                    item["SurfaceAnchorComponent"] = EncodeSurfaceAnchor(*change.SurfaceAnchor);
                if (change.IK)
                    item["IKComponent"] = EncodeIKComponent(*change.IK);
                if (change.PoseDrivers)
                    item["PoseDriverComponent"] = EncodePose(*change.PoseDrivers);
                if (change.SpringBone)
                    item["SpringBoneComponent"] = PhysicsYaml::Encode(*change.SpringBone);
                if (change.GeometryCache)
                    item["GeometryCacheComponent"] = EncodeGeometry(*change.GeometryCache);
                if (change.Cloth)
                    item["ClothComponent"] = PhysicsYaml::Encode(*change.Cloth);
                if (change.UIScreen)
                    item["UIScreen"] = EncodeUIScreen(*change.UIScreen);
                if (change.UIWorld)
                    item["UIWorld"] = EncodeUIWorld(*change.UIWorld);
                if (change.LocalTransform)
                    item["Transform"] = EncodeTransform(*change.LocalTransform);
                item["Materials"] = YAML::Node(YAML::NodeType::Sequence);
                for (const auto& [slot, material] : change.Materials)
                {
                    Require(slot < 65536, "Prefab material slot limit");
                    YAML::Node binding;
                    binding["Slot"]     = slot;
                    binding["Material"] = IdentityText(material);
                    item["Materials"].push_back(binding);
                }
                list.push_back(item);
            }
            return list;
        }
        YAML::Node EncodePrefab(const PrefabInstanceComponent& prefab, Ref<Scene>& scratch)
        {
            YAML::Node value;
            if (prefab.Authored)
                value["Kind"] = "Authored";
            value["Prefab"]    = IdentityText(prefab.Prefab);
            value["DrawOrder"] = prefab.SubmissionOrder;
            if (prefab.SceneryMobility == Mobility::Static)
                value["SceneryMobility"] = "Static";
            value["Overrides"] = EncodeOverrides(prefab.Overrides, 0, scratch);
            if (prefab.LegacyPending)
                value["LegacyPending"] = EncodeModel(*prefab.LegacyPending);
            return value;
        }
        OverrideMap DecodeOverrides(const YAML::Node& overrides, unsigned depth, const PartDecoder& decodePart)
        {
            OverrideMap result;
            Require(depth <= 64 && overrides.IsSequence() && overrides.size() <= 65536, "Invalid prefab overrides");
            for (const auto& item : overrides)
            {
                Keys(item,
                     {"Node",
                      "Removed", "Fields", "Components", "RemovedComponents", "RemovedScripts", "Nested",
                      "Transform",
                      "Materials",
                      "RenderCustomDepth",
                      "CustomStencil",
                      "Deformation",
                      "CullScreenSize",
                      "RigidBodyComponent",
                      "BoxColliderComponent",
                      "SphereColliderComponent",
                      "CapsuleColliderComponent",
                      "MeshColliderComponent",
                      "ReflectionProbeComponent",
                      "VolumeComponent",
                      "IrradianceVolumeComponent",
                      "WindZoneComponent",
                      "AudioSourceComponent",
                      "ScriptComponent",
                      "MusicSetPlayerComponent",
                      "AudioReverbZoneComponent",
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
                      "IKComponent",
                      "PoseDriverComponent",
                      "CharacterControllerComponent",
                      "JointComponent",
                      "UIScreen",
                      "UIWorld"});
                const auto key = Text(item["Node"]);
                Require(!key.empty() && !result.count(key), "Duplicate/empty prefab override key");
                auto& change = result[key];
                if (const YAML::Node edits = item["Fields"])
                {
                    Require(edits.IsSequence() && edits.size() <= 65536, "Invalid prefab field list");
                    std::set<std::vector<std::string>> seen;
                    for (const YAML::Node edit : edits)
                    {
                        Keys(edit, {"Path", "Value", "Erase", "Added"});
                        auto path = edit["Path"].as<std::vector<std::string>>();
                        Require(!path.empty() && path.size() <= 256 && seen.insert(path).second,
                                "Repeated or invalid prefab field path");
                        const bool erase = edit["Erase"].as<bool>(false);
                        const bool added = edit["Added"].as<bool>(false);
                        Require(erase != bool(edit["Value"]) && !(erase && added), "Invalid prefab edit");
                        Require(path.front() != "Entity" && path.front() != "Parent" &&
                                    path.front() != "PrefabInstanceComponent" &&
                                    path.front() != "PrefabOwnedComponent" && path.front() != "PrefabParent",
                                "Cannot change prefab ownership");
                        change.Fields.push_back(
                            {std::move(path), erase ? std::string() : YAML::Dump(edit["Value"]), added});
                    }
                }
                if (item["Components"])
                    change.Components = decodePart(item["Components"]);
                if (item["RemovedComponents"])
                {
                    change.RemovedComponents = item["RemovedComponents"].as<std::vector<std::string>>();
                    for (const auto& name : change.RemovedComponents)
                        Require(PartComponentKey(name), "Unknown removed component");
                }
                if (item["RemovedScripts"])
                    change.RemovedScripts = item["RemovedScripts"].as<std::vector<uint64_t>>();
                if (item["Nested"])
                    change.Nested = DecodeOverrides(item["Nested"], depth + 1, decodePart);
                change.Removed = item["Removed"].as<bool>();
                if (item["RigidBodyComponent"])
                {
                    RigidBodyComponent c;
                    PhysicsYaml::Decode(item["RigidBodyComponent"], c);
                    change.RigidBody = c;
                }
                if (item["BoxColliderComponent"])
                {
                    BoxColliderComponent c;
                    PhysicsYaml::Decode(item["BoxColliderComponent"], c);
                    change.BoxCollider = c;
                }
                if (item["SphereColliderComponent"])
                {
                    SphereColliderComponent c;
                    PhysicsYaml::Decode(item["SphereColliderComponent"], c);
                    change.SphereCollider = c;
                }
                if (item["CapsuleColliderComponent"])
                {
                    CapsuleColliderComponent c;
                    PhysicsYaml::Decode(item["CapsuleColliderComponent"], c);
                    change.CapsuleCollider = c;
                }
                if (item["MeshColliderComponent"])
                {
                    MeshColliderComponent c;
                    PhysicsYaml::Decode(item["MeshColliderComponent"], c);
                    change.MeshCollider = c;
                }
                if (item["CharacterControllerComponent"])
                {
                    CharacterControllerComponent c;
                    PhysicsYaml::Decode(item["CharacterControllerComponent"], c);
                    change.CharacterController = c;
                }
                if (item["JointComponent"])
                {
                    JointComponent c;
                    PhysicsYaml::Decode(item["JointComponent"], c);
                    change.Joint = c;
                }
                if (item["ReflectionProbeComponent"])
                    change.ReflectionProbe = DecodeProbe(item["ReflectionProbeComponent"]);
                if (item["VolumeComponent"])
                    change.Volume = DecodeRegion(item["VolumeComponent"]);
                if (item["IrradianceVolumeComponent"])
                    change.IrradianceVolume = DecodeVolume(item["IrradianceVolumeComponent"]);
                if (item["WindZoneComponent"])
                {
                    WindZoneComponent c;
                    PhysicsYaml::Decode(item["WindZoneComponent"], c);
                    change.GlobalWind = c;
                }
                if (item["ScriptComponent"])
                    change.Scripts = DecodeScripts(item["ScriptComponent"]);
                if (item["MusicSetPlayerComponent"])
                    change.MusicSet = DecodeMusicSet(item["MusicSetPlayerComponent"]);
                if (item["AudioSourceComponent"])
                    change.AudioSource = DecodeAudioSource(item["AudioSourceComponent"]);
                if (item["AudioReverbZoneComponent"])
                    change.AudioReverbZone = DecodeAudioReverbZone(item["AudioReverbZoneComponent"]);
                if (item["ForceFieldComponent"])
                {
                    ForceFieldComponent c;
                    PhysicsYaml::Decode(item["ForceFieldComponent"], c);
                    change.ForceField = c;
                }
                if (item["RagdollComponent"])
                {
                    RagdollComponent c;
                    PhysicsYaml::Decode(item["RagdollComponent"], c);
                    change.Ragdoll = c;
                }
                if (item["ParticleSystemComponent"])
                    change.Particles = DecodeParticleSystem(item["ParticleSystemComponent"]);
                if (item["VehicleComponent"])
                {
                    VehicleComponent c;
                    PhysicsYaml::Decode(item["VehicleComponent"], c);
                    change.Vehicle = c;
                }
                if (item["MotionColliderComponent"])
                {
                    MotionColliderComponent c;
                    PhysicsYaml::Decode(item["MotionColliderComponent"], c);
                    change.MotionCollider = c;
                }
                if (item["AimConstraintComponent"])
                    change.AimConstraint = DecodeAimConstraint(item["AimConstraintComponent"]);
                if (item["MultiParentConstraintComponent"])
                    change.MultiParentConstraint = DecodeMultiParentConstraint(item["MultiParentConstraintComponent"]);
                if (item["SurfaceAnchorComponent"])
                    change.SurfaceAnchor = DecodeSurfaceAnchor(item["SurfaceAnchorComponent"]);
                if (item["IKComponent"])
                    change.IK = DecodeIKComponent(item["IKComponent"]);
                if (item["PoseDriverComponent"])
                    change.PoseDrivers = DecodePose(item["PoseDriverComponent"]);
                if (item["SpringBoneComponent"])
                {
                    SpringBoneComponent c;
                    PhysicsYaml::Decode(item["SpringBoneComponent"], c);
                    change.SpringBone = c;
                }
                if (item["GeometryCacheComponent"])
                {
                    GeometryCacheComponent c;
                    DecodeGeometry(item["GeometryCacheComponent"], c);
                    change.GeometryCache = c;
                }
                if (item["ClothComponent"])
                {
                    ClothComponent c;
                    PhysicsYaml::Decode(item["ClothComponent"], c);
                    change.Cloth = c;
                }
                if (item["UIScreen"])
                    change.UIScreen = DecodeUIScreen(item["UIScreen"]);
                if (item["UIWorld"])
                    change.UIWorld = DecodeUIWorld(item["UIWorld"]);
                if (item["RenderCustomDepth"])
                    change.RenderCustomDepth = item["RenderCustomDepth"].as<bool>();
                if (item["CustomStencil"])
                {
                    const auto stencil = item["CustomStencil"].as<uint32_t>();
                    Require(stencil <= 255, "Invalid prefab custom stencil");
                    change.CustomStencil = uint8_t(stencil);
                }
                if (item["Deformation"])
                    change.Deformation = DecodeDeformation(item["Deformation"]);
                if (item["CullScreenSize"])
                {
                    const float size = item["CullScreenSize"].as<float>();
                    Require(std::isfinite(size) && size >= 0.f && size <= 1.f, "Invalid mesh cull screen size");
                    change.CullScreenSize = size;
                }
                if (item["Transform"])
                    change.LocalTransform = DecodeTransform(item["Transform"]);
                Require(item["Materials"].IsSequence() && item["Materials"].size() <= 65536,
                        "Invalid prefab slot overrides");
                for (const auto& binding : item["Materials"])
                {
                    Keys(binding, {"Slot", "Material"});
                    const auto slot = SceneIndex(binding["Slot"]);
                    Require(slot < 65536 && !change.Materials.count(slot), "Invalid/duplicate prefab slot");
                    change.Materials[slot] = Identity(binding["Material"]);
                }
            }
            return result;
        }
        PrefabInstanceComponent DecodePrefab(const YAML::Node& value, const PartDecoder& decodePart)
        {
            Keys(value, {"Kind", "Prefab", "DrawOrder", "Overrides", "LegacyPending", "SceneryMobility"});
            PrefabInstanceComponent prefab;
            prefab.Prefab    = Identity(value["Prefab"]);
            prefab.SceneryMobility = DecodeMobility(value["SceneryMobility"]);
            if (value["Kind"])
            {
                const auto kind = Text(value["Kind"]);
                Require(kind == "Model" || kind == "Authored", "Unknown prefab kind");
                prefab.Authored = kind == "Authored";
            }
            prefab.SubmissionOrder = UInt(value["DrawOrder"]);
            Require(prefab.SubmissionOrder < UINT64_MAX, "Invalid prefab draw order");
            prefab.Overrides = DecodeOverrides(value["Overrides"], 0, decodePart);
            if (value["LegacyPending"])
                prefab.LegacyPending = DecodeModel(value["LegacyPending"]);
            return prefab;
        }
        YAML::Node EncodeBloom(const BloomSettings& settings)
        {
            // Validate before clamping so a corrupt camera cannot silently persist NaNs.
            Require(std::isfinite(settings.Threshold) && std::isfinite(settings.Knee) &&
                        std::isfinite(settings.Clamp) && std::isfinite(settings.Intensity) &&
                        std::isfinite(settings.Scatter) && std::isfinite(settings.DirtIntensity),
                    "Non-finite Scene bloom");
            Vector(settings.Tint, 3);
            const auto b = settings.Validated();
            YAML::Node node;
            node["Enabled"]              = b.Enabled;
            node["Threshold"]            = b.Threshold;
            node["Knee"]                 = b.Knee;
            node["Clamp"]                = b.Clamp;
            node["Intensity"]            = b.Intensity;
            node["Scatter"]              = b.Scatter;
            node["Tint"]                 = Vector(b.Tint, 3);
            node["HighQualityFiltering"] = b.HighQualityFiltering;
            node["Mode"]                 = b.Mode == BloomSettings::EnergyConserving ? "EnergyConserving" : "Additive";
            node["DirtTexture"]          = IdentityText(b.DirtTexture);
            if (b.AnamorphicRatio != 0)
                node["AnamorphicRatio"] = b.AnamorphicRatio;
            node["DirtIntensity"] = b.DirtIntensity;
            return node;
        }
        BloomSettings DecodeBloom(const YAML::Node& node)
        {
            Keys(node,
                 {"Enabled",
                  "Threshold",
                  "Knee",
                  "Clamp",
                  "Intensity",
                  "Scatter",
                  "Tint",
                  "HighQualityFiltering",
                  "Mode",
                  "DirtTexture",
                  "AnamorphicRatio",
                  "DirtIntensity"});
            BloomSettings b;
            if (node["AnamorphicRatio"])
                b.AnamorphicRatio = Number(node["AnamorphicRatio"]);
            if (node["Enabled"])
                b.Enabled = node["Enabled"].as<bool>();
            if (node["Threshold"])
                b.Threshold = Number(node["Threshold"]);
            if (node["Knee"])
                b.Knee = Number(node["Knee"]);
            if (node["Clamp"])
                b.Clamp = Number(node["Clamp"]);
            if (node["Intensity"])
                b.Intensity = Number(node["Intensity"]);
            if (node["Scatter"])
                b.Scatter = Number(node["Scatter"]);
            if (node["Tint"])
                b.Tint = Vec3(node["Tint"]);
            if (node["HighQualityFiltering"])
                b.HighQualityFiltering = node["HighQualityFiltering"].as<bool>();
            if (node["Mode"])
            {
                auto mode = Text(node["Mode"]);
                Require(mode == "Additive" || mode == "EnergyConserving", "Invalid Scene bloom mode");
                b.Mode = mode == "Additive" ? BloomSettings::Additive : BloomSettings::EnergyConserving;
            }
            if (node["DirtTexture"])
                b.DirtTexture = Identity(node["DirtTexture"]);
            if (node["DirtIntensity"])
                b.DirtIntensity = Number(node["DirtIntensity"]);
            return b.Validated();
        }
        YAML::Node EncodePostProcess(const PostProcessSettings& input, bool expanded = false)
        {
            const auto settings = input.Validated();
            Require(std::isfinite(input.Exposure) && std::isfinite(input.FilterSize) &&
                        uint32_t(input.ToneMapping) <= uint32_t(ToneMappingMode::AgXGolden),
                    "Invalid post-process settings");
            YAML::Node node;
            node["Exposure"]["Mode"] = settings.Exposure.Mode == ExposureMode::Manual         ? "Manual" :
                                       settings.Exposure.Mode == ExposureMode::PhysicalCamera ? "PhysicalCamera" :
                                                                                                "Automatic";
            node["Exposure"]["ManualEV100"]    = settings.Exposure.ManualEV100;
            node["Exposure"]["Compensation"]   = settings.Exposure.Compensation;
            node["Exposure"]["Aperture"]       = settings.Exposure.Camera.Aperture;
            node["Exposure"]["FocalLengthMm"]  = settings.Exposure.Camera.FocalLengthMm;
            node["Exposure"]["SensorHeightMm"] = settings.Exposure.Camera.SensorHeightMm;
            if (expanded || !(settings.DepthOfField == DepthOfFieldSettings {}))
            {
                const auto& d      = settings.DepthOfField;
                auto        n      = node["DepthOfField"];
                n["Mode"]          = d.Mode == DepthOfFieldMode::Off      ? "Off" :
                                     d.Mode == DepthOfFieldMode::Physical ? "Physical" :
                                                                            "Manual";
                n["FocusTarget"]   = d.FocusTarget;
                n["FocusDistance"] = d.FocusDistance;
                n["NearFocus"]     = d.NearFocus;
                n["FarFocus"]      = d.FarFocus;
                n["NearBlend"]     = d.NearBlend;
                n["FarBlend"]      = d.FarBlend;
                n["MaxCoCPercent"] = d.MaxCoCPercent;
                n["BokehStrength"] = d.BokehStrength;
                n["Samples"]       = d.Samples;
            }
            node["Exposure"]["ShutterSeconds"] = settings.Exposure.Camera.ShutterSeconds;
            node["Exposure"]["ISO"]            = settings.Exposure.Camera.ISO;
            if (expanded || settings.Exposure.Mode == ExposureMode::Automatic ||
                !(settings.Exposure.Automatic == AutoExposureSettings {}))
            {
                node["Exposure"]["Automatic"]["HistogramMinEV"] = settings.Exposure.Automatic.HistogramMinEV;
                node["Exposure"]["Automatic"]["HistogramMaxEV"] = settings.Exposure.Automatic.HistogramMaxEV;
                node["Exposure"]["Automatic"]["LowPercentile"]  = settings.Exposure.Automatic.LowPercentile;
                node["Exposure"]["Automatic"]["HighPercentile"] = settings.Exposure.Automatic.HighPercentile;
                node["Exposure"]["Automatic"]["CentreWeight"]   = settings.Exposure.Automatic.CentreWeight;
                node["Exposure"]["Automatic"]["MinEV"]          = settings.Exposure.Automatic.MinEV;
                node["Exposure"]["Automatic"]["MaxEV"]          = settings.Exposure.Automatic.MaxEV;
                node["Exposure"]["Automatic"]["SpeedUp"]        = settings.Exposure.Automatic.SpeedUp;
                node["Exposure"]["Automatic"]["SpeedDown"]      = settings.Exposure.Automatic.SpeedDown;
            }
            for (const auto& entry : settings.Materials)
            {
                YAML::Node material;
                material["Material"] = IdentityText(entry.Material);
                if (!entry.Enabled)
                    material["Enabled"] = false;
                node["Materials"].push_back(material);
            }
            if (expanded || !(settings.Temporal == TemporalReconstructionSettings {}))
            {
                node["Temporal"]["Sharpness"]           = settings.Temporal.Sharpness;
                node["Temporal"]["ReactiveScale"]       = settings.Temporal.ReactiveScale;
                node["Temporal"]["ReactiveThreshold"]   = settings.Temporal.ReactiveThreshold;
                node["Temporal"]["ReactiveBinaryValue"] = settings.Temporal.ReactiveBinaryValue;
            }
            if (expanded || !(settings.ColorGrading == ColorGradingSettings {}))
            {
                auto        g    = node["ColorGrading"];
                const auto& c    = settings.ColorGrading;
                g["Temperature"] = c.Temperature;
                g["Tint"]        = c.Tint;
                g["Contrast"]    = c.Contrast;
                g["Saturation"]  = c.Saturation;
                for (int i = 0; i < 3; ++i)
                {
                    g["Lift"].push_back(c.Lift[i]);
                    g["Gamma"].push_back(c.Gamma[i]);
                    g["Gain"].push_back(c.Gain[i]);
                }
                if (expanded || c.LUT.IsValid())
                    g["LUT"] = IdentityText(c.LUT);
                g["Contribution"] = c.Contribution;
            }
            const LensSettings defaults;
            if (expanded || settings.Lens.Vignette.Intensity != defaults.Vignette.Intensity)
                node["Lens"]["Vignette"]["Intensity"] = settings.Lens.Vignette.Intensity;
            if (expanded || settings.Lens.Vignette.Smoothness != defaults.Vignette.Smoothness)
                node["Lens"]["Vignette"]["Smoothness"] = settings.Lens.Vignette.Smoothness;
            if (expanded || settings.Lens.Vignette.Roundness != defaults.Vignette.Roundness)
                node["Lens"]["Vignette"]["Roundness"] = settings.Lens.Vignette.Roundness;
            if (expanded || settings.Lens.Vignette.Center != defaults.Vignette.Center)
                node["Lens"]["Vignette"]["Center"] = Vector(settings.Lens.Vignette.Center, 2);
            if (expanded || settings.Lens.Vignette.Color != defaults.Vignette.Color)
                node["Lens"]["Vignette"]["Color"] = Vector(settings.Lens.Vignette.Color, 3);
            if (expanded || settings.Lens.ChromaticAberration.Intensity != defaults.ChromaticAberration.Intensity)
                node["Lens"]["ChromaticAberration"]["Intensity"] = settings.Lens.ChromaticAberration.Intensity;
            if (expanded || settings.Lens.ChromaticAberration.Samples != defaults.ChromaticAberration.Samples)
                node["Lens"]["ChromaticAberration"]["Samples"] = settings.Lens.ChromaticAberration.Samples;
            if (expanded || settings.Lens.FilmGrain.Intensity != defaults.FilmGrain.Intensity)
                node["Lens"]["FilmGrain"]["Intensity"] = settings.Lens.FilmGrain.Intensity;
            if (expanded || settings.Lens.FilmGrain.Response != defaults.FilmGrain.Response)
                node["Lens"]["FilmGrain"]["Response"] = settings.Lens.FilmGrain.Response;
            if (expanded || settings.Lens.FilmGrain.Size != defaults.FilmGrain.Size)
                node["Lens"]["FilmGrain"]["Size"] = settings.Lens.FilmGrain.Size;
            if (expanded || settings.Lens.Halation.Intensity != defaults.Halation.Intensity)
                node["Lens"]["Halation"]["Intensity"] = settings.Lens.Halation.Intensity;
            if (expanded || settings.Lens.Halation.Threshold != defaults.Halation.Threshold)
                node["Lens"]["Halation"]["Threshold"] = settings.Lens.Halation.Threshold;
            if (expanded || settings.Lens.Halation.Radius != defaults.Halation.Radius)
                node["Lens"]["Halation"]["Radius"] = settings.Lens.Halation.Radius;
            if (expanded || settings.Lens.Halation.Tint != defaults.Halation.Tint)
                node["Lens"]["Halation"]["Tint"] = Vector(settings.Lens.Halation.Tint, 3);
            node["Bloom"]       = EncodeBloom(input.Bloom);
            const char* modes[] = {"ACES", "Standard", "AgX", "PBRNeutral", "AgXPunchy", "AgXGolden"};
            node["Tonemapping"] = modes[uint32_t(settings.ToneMapping)];
            if (expanded || settings.FilterSize != 0)
                node["FilterSize"] = settings.FilterSize;
            return node;
        }
        PostProcessSettings DecodePostProcess(const YAML::Node& node)
        {
            Keys(node,
                 {"Exposure",
                  "Lens",
                  "Bloom",
                  "Tonemapping",
                  "FilterSize",
                  "Materials",
                  "Temporal",
                  "ColorGrading",
                  "DepthOfField"});
            PostProcessSettings settings;
            if (auto lens = node["Lens"])
            {
                Keys(lens, {"Vignette", "ChromaticAberration", "FilmGrain", "Halation"});
                if (auto n = lens["Vignette"])
                {
                    Keys(n, {"Intensity", "Smoothness", "Roundness", "Center", "Color"});
                    if (n["Intensity"])
                        settings.Lens.Vignette.Intensity = Number(n["Intensity"]);
                    if (n["Smoothness"])
                        settings.Lens.Vignette.Smoothness = Number(n["Smoothness"]);
                    if (n["Roundness"])
                        settings.Lens.Vignette.Roundness = Number(n["Roundness"]);
                    if (n["Center"])
                        settings.Lens.Vignette.Center = UIVec2(n["Center"], settings.Lens.Vignette.Center);
                    if (n["Color"])
                        settings.Lens.Vignette.Color = Vec3(n["Color"]);
                }
                if (auto n = lens["ChromaticAberration"])
                {
                    Keys(n, {"Intensity", "Samples"});
                    if (n["Intensity"])
                        settings.Lens.ChromaticAberration.Intensity = Number(n["Intensity"]);
                    if (n["Samples"])
                        settings.Lens.ChromaticAberration.Samples = n["Samples"].as<int>();
                }
                if (auto n = lens["FilmGrain"])
                {
                    Keys(n, {"Intensity", "Response", "Size"});
                    if (n["Intensity"])
                        settings.Lens.FilmGrain.Intensity = Number(n["Intensity"]);
                    if (n["Response"])
                        settings.Lens.FilmGrain.Response = Number(n["Response"]);
                    if (n["Size"])
                        settings.Lens.FilmGrain.Size = Number(n["Size"]);
                }
                if (auto n = lens["Halation"])
                {
                    Keys(n, {"Intensity", "Threshold", "Radius", "Tint"});
                    if (n["Intensity"])
                        settings.Lens.Halation.Intensity = Number(n["Intensity"]);
                    if (n["Threshold"])
                        settings.Lens.Halation.Threshold = Number(n["Threshold"]);
                    if (n["Radius"])
                        settings.Lens.Halation.Radius = Number(n["Radius"]);
                    if (n["Tint"])
                        settings.Lens.Halation.Tint = Vec3(n["Tint"]);
                }
            }
            if (auto n = node["DepthOfField"])
            {
                Keys(n,
                     {"Mode",
                      "FocusTarget",
                      "FocusDistance",
                      "NearFocus",
                      "FarFocus",
                      "NearBlend",
                      "FarBlend",
                      "MaxCoCPercent",
                      "BokehStrength",
                      "Samples"});
                auto& d = settings.DepthOfField;
                if (n["Mode"])
                {
                    auto mode = n["Mode"].as<std::string>();
                    Require(mode == "Off" || mode == "Physical" || mode == "Manual", "Invalid DoF mode");
                    d.Mode = mode == "Off"      ? DepthOfFieldMode::Off :
                             mode == "Physical" ? DepthOfFieldMode::Physical :
                                                  DepthOfFieldMode::Manual;
                }
                if (n["FocusTarget"])
                    d.FocusTarget = n["FocusTarget"].as<uint64_t>();
                if (n["Samples"])
                {
                    d.Samples = n["Samples"].as<uint32_t>();
                    Require(d.Samples == 32 || d.Samples == 64, "Invalid DoF samples");
                }
                if (n["FocusDistance"])
                    d.FocusDistance = Number(n["FocusDistance"]);
                if (n["NearFocus"])
                    d.NearFocus = Number(n["NearFocus"]);
                if (n["FarFocus"])
                    d.FarFocus = Number(n["FarFocus"]);
                if (n["NearBlend"])
                    d.NearBlend = Number(n["NearBlend"]);
                if (n["FarBlend"])
                    d.FarBlend = Number(n["FarBlend"]);
                if (n["MaxCoCPercent"])
                    d.MaxCoCPercent = Number(n["MaxCoCPercent"]);
                if (n["BokehStrength"])
                    d.BokehStrength = Number(n["BokehStrength"]);
            }
            if (node["Materials"])
            {
                const auto entries = node["Materials"];
                Require(entries.IsSequence() && entries.size() <= 65536, "Invalid post materials");
                for (const auto& entry : entries)
                {
                    Keys(entry, {"Material", "Enabled"});
                    const auto id = Identity(entry["Material"]);
                    Require(id.IsValid(), "Invalid post material identity");
                    settings.Materials.push_back({id, entry["Enabled"] ? entry["Enabled"].as<bool>() : true});
                }
            }
            if (const auto temporal = node["Temporal"])
            {
                Keys(temporal, {"Sharpness", "ReactiveScale", "ReactiveThreshold", "ReactiveBinaryValue"});
                if (temporal["Sharpness"])
                    settings.Temporal.Sharpness = Number(temporal["Sharpness"]);
                if (temporal["ReactiveScale"])
                    settings.Temporal.ReactiveScale = Number(temporal["ReactiveScale"]);
                if (temporal["ReactiveThreshold"])
                    settings.Temporal.ReactiveThreshold = Number(temporal["ReactiveThreshold"]);
                if (temporal["ReactiveBinaryValue"])
                    settings.Temporal.ReactiveBinaryValue = Number(temporal["ReactiveBinaryValue"]);
            }
            if (const auto g = node["ColorGrading"])
            {
                Keys(g,
                     {"Temperature", "Tint", "Contrast", "Saturation", "Lift", "Gamma", "Gain", "LUT", "Contribution"});
                auto& c = settings.ColorGrading;
                if (g["Temperature"])
                    c.Temperature = Number(g["Temperature"]);
                if (g["Tint"])
                    c.Tint = Number(g["Tint"]);
                if (g["Contrast"])
                    c.Contrast = Number(g["Contrast"]);
                if (g["Saturation"])
                    c.Saturation = Number(g["Saturation"]);
                if (g["Contribution"])
                    c.Contribution = Number(g["Contribution"]);
                for (auto pair : {std::make_pair("Lift", &c.Lift),
                                  std::make_pair("Gamma", &c.Gamma),
                                  std::make_pair("Gain", &c.Gain)})
                    if (const auto v = g[pair.first])
                    {
                        Require(v.IsSequence() && v.size() == 3, "Invalid grading wheel");
                        for (int i = 0; i < 3; ++i)
                            (*pair.second)[i] = Number(v[i]);
                    }
                if (g["LUT"])
                    c.LUT = Identity(g["LUT"]);
            }
            if (const auto exposure = node["Exposure"])
            {
                if (exposure.IsScalar())
                {
                    const auto legacy = Number(exposure);
                    settings.Exposure = std::clamp(legacy, .001f, 128.f);
                }
                else
                {
                    Keys(exposure,
                         {"Mode",
                          "ManualEV100",
                          "Compensation",
                          "Aperture",
                          "ShutterSeconds",
                          "ISO",
                          "Automatic",
                          "FocalLengthMm",
                          "SensorHeightMm"});
                    if (exposure["Mode"])
                    {
                        const auto mode = Text(exposure["Mode"]);
                        Require(mode == "Manual" || mode == "PhysicalCamera" || mode == "Automatic",
                                "Invalid exposure mode");
                        settings.Exposure.Mode = mode == "Manual"         ? ExposureMode::Manual :
                                                 mode == "PhysicalCamera" ? ExposureMode::PhysicalCamera :
                                                                            ExposureMode::Automatic;
                    }
                    if (const auto a = exposure["Automatic"])
                    {
                        Keys(a,
                             {"HistogramMinEV",
                              "HistogramMaxEV",
                              "LowPercentile",
                              "HighPercentile",
                              "CentreWeight",
                              "MinEV",
                              "MaxEV",
                              "SpeedUp",
                              "SpeedDown"});
                        if (a["HistogramMinEV"])
                            settings.Exposure.Automatic.HistogramMinEV = Number(a["HistogramMinEV"]);
                        if (a["HistogramMaxEV"])
                            settings.Exposure.Automatic.HistogramMaxEV = Number(a["HistogramMaxEV"]);
                        if (a["LowPercentile"])
                            settings.Exposure.Automatic.LowPercentile = Number(a["LowPercentile"]);
                        if (a["HighPercentile"])
                            settings.Exposure.Automatic.HighPercentile = Number(a["HighPercentile"]);
                        if (a["CentreWeight"])
                            settings.Exposure.Automatic.CentreWeight = Number(a["CentreWeight"]);
                        if (a["MinEV"])
                            settings.Exposure.Automatic.MinEV = Number(a["MinEV"]);
                        if (a["MaxEV"])
                            settings.Exposure.Automatic.MaxEV = Number(a["MaxEV"]);
                        if (a["SpeedUp"])
                            settings.Exposure.Automatic.SpeedUp = Number(a["SpeedUp"]);
                        if (a["SpeedDown"])
                            settings.Exposure.Automatic.SpeedDown = Number(a["SpeedDown"]);
                    }
                    if (exposure["ManualEV100"])
                        settings.Exposure.ManualEV100 = Number(exposure["ManualEV100"]);
                    if (exposure["Compensation"])
                        settings.Exposure.Compensation = Number(exposure["Compensation"]);
                    if (exposure["FocalLengthMm"])
                        settings.Exposure.Camera.FocalLengthMm = Number(exposure["FocalLengthMm"]);
                    if (exposure["SensorHeightMm"])
                        settings.Exposure.Camera.SensorHeightMm = Number(exposure["SensorHeightMm"]);
                    if (exposure["Aperture"])
                        settings.Exposure.Camera.Aperture = Number(exposure["Aperture"]);
                    if (exposure["ShutterSeconds"])
                        settings.Exposure.Camera.ShutterSeconds = Number(exposure["ShutterSeconds"]);
                    if (exposure["ISO"])
                        settings.Exposure.Camera.ISO = Number(exposure["ISO"]);
                }
            }
            if (node["Bloom"])
                settings.Bloom = DecodeBloom(node["Bloom"]);
            if (node["FilterSize"])
                settings.FilterSize = Number(node["FilterSize"]);
            if (node["Tonemapping"])
            {
                const auto mode = node["Tonemapping"].as<std::string>();
                Require(mode == "ACES" || mode == "Standard" || mode == "AgX" || mode == "PBRNeutral" ||
                            mode == "AgXPunchy" || mode == "AgXGolden",
                        "Invalid tonemapping mode");
                settings.ToneMapping = mode == "ACES"       ? ToneMappingMode::ACES :
                                       mode == "Standard"   ? ToneMappingMode::Standard :
                                       mode == "AgX"        ? ToneMappingMode::AgX :
                                       mode == "PBRNeutral" ? ToneMappingMode::PBRNeutral :
                                       mode == "AgXPunchy"  ? ToneMappingMode::AgXPunchy :
                                                              ToneMappingMode::AgXGolden;
            }
            return settings.Validated();
        }

        void ValidateCamera(SceneCamera& camera)
        {
            Require(std::isfinite(static_cast<const Camera&>(camera).GetExposure()),
                    "Invalid CameraComponent.Exposure");
            Require(std::isfinite(camera.GetAspectRatio()) && camera.GetAspectRatio() > 0,
                    "Invalid CameraComponent.AspectRatio");
            Require(std::isfinite(camera.GetPerspectiveVerticalFOV()) && camera.GetPerspectiveVerticalFOV() > 0 &&
                        camera.GetPerspectiveVerticalFOV() < 180,
                    "Invalid CameraComponent.PerspectiveFOV");
            Require(std::isfinite(camera.GetPerspectiveNearClip()) && camera.GetPerspectiveNearClip() > 0,
                    "Invalid CameraComponent.PerspectiveNearClip");
            Require(std::isfinite(camera.GetPerspectiveFarClip()) &&
                        camera.GetPerspectiveFarClip() > camera.GetPerspectiveNearClip(),
                    "CameraComponent.PerspectiveFarClip must exceed PerspectiveNearClip");
            Require(std::isfinite(camera.GetOrthographicSize()) && camera.GetOrthographicSize() > 0,
                    "Invalid CameraComponent.OrthographicSize");
            Require(std::isfinite(camera.GetOrthographicNearClip()), "Invalid CameraComponent.OrthographicNearClip");
            Require(std::isfinite(camera.GetOrthographicFarClip()) &&
                        camera.GetOrthographicFarClip() > camera.GetOrthographicNearClip(),
                    "CameraComponent.OrthographicFarClip must exceed OrthographicNearClip");
            Require(camera.GetProjectionType() == SceneCamera::ProjectionType::Perspective ||
                        camera.GetProjectionType() == SceneCamera::ProjectionType::Orthographic,
                    "Invalid CameraComponent.ProjectionType");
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

    void ReadPluginComponents(Entity entity, const YAML::Node& plugins)
    {
        if (entity.HasComponent<MissingPluginComponents>())
            entity.RemoveComponent<MissingPluginComponents>();
        if (!plugins)
            return;
        Require(plugins.IsMap(), "PluginComponents must be a mapping");
        std::set<std::string> names;
        for (const auto& pair : plugins)
        {
            const auto name = pair.first.as<std::string>();
            Require(names.insert(name).second, ("Duplicate plugin component " + name).c_str());
            std::set<std::string> owners;
            const auto            read = [&](const YAML::Node& value) {
                const auto tag   = value.Tag();
                const auto owner = tag.rfind("kans:", 0) == 0 ? tag.substr(5) : std::string {};
                Require(owners.insert(owner).second, "Duplicate plugin component owner");
                const auto  text    = value.as<std::string>();
                const auto& entries = ComponentRegistry::Runtime().Entries();
                const auto  found   = std::find_if(entries.begin(), entries.end(), [&](const ComponentEntry& entry) {
                    return entry.SceneKey.empty() && entry.Name == name && entry.Deserialize &&
                           (owner.empty() || owner == entry.PluginModule);
                });
                if (found != entries.end())
                    found->Deserialize(entity, text);
                else
                {
                    if (!entity.HasComponent<MissingPluginComponents>())
                        entity.AddComponent<MissingPluginComponents>();
                    auto& values = entity.GetComponent<MissingPluginComponents>().Values;
                    // Multiple missing owners must also survive snapshots and clipboard copies.
                    const auto key = values.count(name) ? name + '\0' + owner : name;
                    values[key]    = {owner, text};
                    if (Log::GetCoreLogger())
                        CORE_WARN("Missing plugin {} for component {}. Its data was kept.",
                                  owner.empty() ? name : owner,
                                  name);
                }
            };
            if (pair.second.IsSequence())
                for (const auto& value : pair.second)
                    read(value);
            else
                read(pair.second);
        }
    }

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
    bool operator==(const PoseDriverComponent& a, const PoseDriverComponent& b)
    {
        return YAML::Dump(EncodePose(a)) == YAML::Dump(EncodePose(b));
    }
} // namespace Kans
