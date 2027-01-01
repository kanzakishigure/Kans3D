#include "SceneOperations.h"
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <type_traits>
#include <utility>
#include "Kans3D/Renderer/View/Sorting.h"
#include "Kans3D/Tiles/Tilemap.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include <algorithm>
#include <cfloat>
#include <charconv>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Animation/AnimationData.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/MaterialBindings.h"
#include "Kans3D/Asset/Runtime/TextureData.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Core/Utilities/YamlFields.h"
#include "Kans3D/Physics/PhysicsSerialization.h"
#include "Kans3D/Scene/Prefab/AuthoredPrefab.h"
#include "Kans3D/Scene/Components/SortingOrder.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Environment/FogFields.h"
#include "Kans3D/Scene/Environment/LightFields.h"
#include "Kans3D/Scene/Serialization/SceneAssetReferences.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"
#include "Kans3D/Physics/TwoD/PhysicsComponents2D.h"
#include "Kans3D/Scene/Environment/VolumeProfile.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#include "KansEditorCore/Physics/ColliderFields.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "EntityCreation.h"
#include "KansEditorCore/Script/GeneratedScriptFields.h"
#include "KansEditorCore/Physics/PhysicsEditing.h"
#include "SceneFieldTypes.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#include "SceneComponentCommands.h"

namespace Kans
{
    using namespace SceneCommand;

    namespace
    {
        template<class T>
        void RegisterType(CommandMap& types)
        {
            // Ownership and identity are maintained by Scene. Generated and imported data
            // require their source asset rather than a default-constructed component.
            using Special = ComponentGroup<IDComponent,
                                           TagComponent,
                                           TransformComponent,
                                           NativeScriptComponent,
                                           PrefabOwnedComponent,
                                           PrefabAttachmentComponent,
                                           BoundsComponent>;
            if constexpr (!Special::Contains<T>)
            {
                auto qualified = entt::type_name<T>::value();
                auto key       = std::string(qualified.substr(qualified.rfind(':') + 1));
                auto commands  = Component<T>();
                commands.Type  = typeid(T);

                if constexpr (std::is_same_v<T, VehicleComponent>)
                {
                    commands.Add   = AddEditorVehicle;
                    commands.Reset = ResetEditorVehicle;
                }
                if constexpr (std::is_same_v<T, TextComponent>)
                {
                    commands.Add   = AddEditorText;
                    commands.Reset = ResetEditorText;
                }
                if constexpr (std::is_same_v<T, EditableMeshComponent>)
                    commands.Add = AddEditorMesh;
                if constexpr (std::is_same_v<T, PrefabInstanceComponent>)
                    commands.Reset = ResetEditorPrefab;
                if constexpr (std::is_same_v<T, SpriteRendererComponent>)
                {
                    commands.Add   = AddEditorSprite;
                    commands.Reset = ResetEditorSprite;
                }
                if constexpr (std::is_same_v<T, VideoPlayerComponent>)
                    commands.Reset = ResetEditorVideo;
                if constexpr (std::is_same_v<T, EditableMeshComponent> || std::is_same_v<T, MeshComponent> ||
                              std::is_same_v<T, ScriptComponent>)
                    commands.Reset = nullptr;
                types.emplace(key, commands);
            }
        }
        template<class... T>
        CommandMap BuildTypes(ComponentGroup<T...>)
        {
            CommandMap result;
            (RegisterType<T>(result), ...);
            RegisterType<TilemapComponent>(result);
            ForPhysics2D([&](auto* type) { RegisterType<std::remove_pointer_t<decltype(type)>>(result); });
            return result;
        }
    } // namespace

    namespace SceneCommand
    {
        const CommandMap& Types()
        {
            static const auto types = BuildTypes(AllComponents {});
            return types;
        }
        std::string Id(Entity e) { return std::to_string(uint64_t(e.GetUUID())); }

        const Commands& Lookup(const std::string& key)
        {
            static const auto transform = Component<TransformComponent>(), tag = Component<TagComponent>();
            if (key == "TagComponent")
                return tag;
            if (key == "TransformComponent")
                return transform;
            auto it = Types().find(key);
            if (it == Types().end())
            {
                std::string best;
                size_t      score = SIZE_MAX;
                for (auto& entry : Types())
                {
                    auto candidate =
                        entry.first == "DirLightComponent" ? std::string("DirectionalLightComponent") : entry.first;
                    auto d = Distance(key.substr(0, 128), candidate);
                    if (entry.first == "DirLightComponent" && d > Distance(key.substr(0, 128), entry.first))
                        d = Distance(key.substr(0, 128), entry.first);
                    if (d < score)
                    {
                        best  = entry.first;
                        score = d;
                    }
                }
                throw std::invalid_argument("Unknown component " + key + ". Did you mean " + best + "?");
            }
            return it->second;
        }
        std::string IndexedPath(std::string path)
        {
            for (size_t i = 0; (i = path.find('[', i)) != std::string::npos; ++i)
            {
                auto end = path.find(']', i);
                Require(end != std::string::npos && end > i + 1 && path.find_first_not_of("0123456789", i + 1) == end &&
                            (end + 1 == path.size() || path[end + 1] == '.' || path[end + 1] == '['),
                        "Expected a zero-based index like Wheels[0] in " + path);
                path[i] = '.';
                path.erase(end, 1);
            }
            return path;
        }
        std::string Pattern(std::string path)
        {
            if (path.find("CameraComponent.PostProcessOverride.") == 0)
                path = "PostProcess" + path.substr(35);
            std::string        result;
            std::istringstream parts(IndexedPath(path));
            for (std::string part; std::getline(parts, part, '.');)
            {
                if (result == "ShapeKeysComponent.Weights" || result == "TimelinePlayerComponent.Bindings" ||
                    result == "MusicSetPlayerComponent.Parameters" || result == "AnimatorComponent.Parameters" ||
                    result == "ParticleSystemComponent.UserParameters" ||
                    result == "ScriptComponent.Entries.*.Fields" ||
                    part.find_first_not_of("0123456789") == std::string::npos)
                    part = "*";
                result += (result.empty() ? "" : ".") + part;
            }
            return result;
        }
        std::string Kind(const std::string& path)
        {
            if (path.find("Curve.Keys.*.") != std::string::npos)
            {
                auto key = path.substr(path.rfind('.') + 1);
                if (key == "Interpolation")
                    return "integer";
                if (key == "Time" || key == "*")
                    return "number";
                return "vector";
            }
            auto it = SceneFields::Types.find(path);
            if (it != SceneFields::Types.end())
                return it->second;
            if (path.size() > 2 && path.substr(path.size() - 2) == ".*")
            {
                auto parent = path.substr(0, path.size() - 2);
                if (parent == "RigidBodyComponent.LockAngular" || parent == "RigidBodyComponent.LockLinear")
                    return "boolean";
                auto p = SceneFields::Types.find(parent);
                if (p != SceneFields::Types.end() && p->second != "text" && p->second != "entity")
                    return "number";
            }
            return "text";
        }
        int Base(const std::string& path)
        {
            return path == "IrradianceVolumeComponent.SHOrder" || path == "ForceFieldComponent.Type" ? 1 : 0;
        }
        // A managed field is a JSON envelope inside a YAML string. Legacy values without
        // a codec are opaque text, including strings that happen to be valid JSON.
        J ScriptEnvelope(const Node& node, const std::string& pattern)
        {
            if (pattern != "ScriptComponent.Entries.*.Fields.*" || !node.IsScalar())
                return nullptr;
            auto data = J::parse(node.Scalar(), nullptr, false);
            if (!data.is_object() || !data.contains("value") || !data.contains("type") || !data.at("type").is_string())
                return nullptr;
            return data;
        }
        J ScriptValue(J value)
        {
            if (value.is_object() && value.contains("$entity") && value.value("slot", uint64_t(0)) == 0)
                return value.at("$entity").dump();
            if (value.is_array())
                for (auto& item : value)
                    item = ScriptValue(std::move(item));
            return value;
        }
        static J ManagedFields(const std::string& name)
        {
            auto rows = J::parse(ScriptEngine::Fields(0, 0, name), nullptr, false);
            return rows.is_array() ? rows : J::array();
        }
        bool IsSortingLayer(const std::string& path)
        {
            if (path == "TilemapComponent.SortingLayer")
                return true;
            if (path == "MeshComponent.SortingLayer")
                return true;
            if (path == "EditableMeshComponent.SortingLayer")
                return true;
            if (path == "TextComponent.SortingLayer")
                return true;
            if (path == "UIWorldComponent.SortingLayer")
                return true;
            if (path == "ParticleSystemComponent.SortingLayer")
                return true;
            return path == "TransformComponent.SortingLayer" || path == "SpriteRendererComponent.SortingLayer" ||
                   path == "SortingGroupComponent.SortingLayer" || path == "LineComponent.SortingLayer" ||
                   path == "TrailComponent.SortingLayer" || path == "SpriteMaskComponent.MaskFrom" ||
                   path == "SpriteMaskComponent.MaskTo" || path == "SpriteRendererComponent.MaskFrom" ||
                   path == "SpriteRendererComponent.MaskTo";
        }
        J Value(const Node& n, const std::string& path = "")
        {
            if (!n || n.IsNull())
                return nullptr;
            if (n.IsMap())
            {
                J result = J::object();
                for (auto pair : n)
                {
                    auto k    = pair.first.Scalar();
                    result[k] = Value(pair.second, path.empty() ? k : path + "." + k);
                }
                return result;
            }
            if (n.IsSequence())
            {
                J result = J::array();
                for (auto item : n)
                    result.push_back(Value(item, path + ".*"));
                return result;
            }
            if (IsSortingLayer(path))
            {
                const auto& sorting = KansFileSystem::Sorting();
                return sorting.Layers[sorting.Rank(n.as<uint32_t>())].Name;
            }
            auto pattern = Pattern(path), kind = Kind(pattern);
            if (auto envelope = ScriptEnvelope(n, pattern); !envelope.is_null())
                return ScriptValue(envelope.at("value"));
            if (kind == "boolean")
                return n.as<bool>();
            if (kind == "number" || kind == "integer" || kind == "layer mask")
            {
                auto it = SceneFields::Choices.find(pattern);
                if (it != SceneFields::Choices.end())
                    return it->second.at(n.as<int>() - Base(pattern));
                if (kind == "number")
                {
                    const double value = n.as<double>();
                    if (pattern == "AudioSourceComponent.LfeSendDb" && value == AudioSendOffDb)
                        return nullptr;
                    return value;
                }
                if (n.Scalar().front() == '-')
                    return n.as<int64_t>();
                return n.as<uint64_t>();
            }
            return n.Scalar();
        }
        Node Encode(const J& j)
        {
            if (j.is_object())
            {
                Node n(YAML::NodeType::Map);
                for (auto& [key, v] : j.items())
                    n[key] = Encode(v);
                return n;
            }
            if (j.is_array())
            {
                Node n(YAML::NodeType::Sequence);
                for (auto& v : j)
                    n.push_back(Encode(v));
                return n;
            }
            if (j.is_null())
                return Node();
            return Node(j.is_string() ? j.get<std::string>() : j.dump());
        }
        Node Field(Node n, const std::string& path)
        {
            std::istringstream parts(path);
            std::string        key;
            while (std::getline(parts, key, '.'))
            {
                if (n.IsSequence() && !key.empty() && key.find_first_not_of("0123456789") == std::string::npos &&
                    std::stoull(key) < n.size())
                    n.reset(n[std::stoull(key)]);
                else if (n.IsMap() && n[key])
                    n.reset(n[key]);
                else
                {
                    std::vector<std::pair<size_t, std::string>> options;
                    if (n.IsMap())
                        for (auto item : n)
                        {
                            auto candidate = item.first.Scalar();
                            options.emplace_back(Distance(key.substr(0, 128), candidate.substr(0, 128)), candidate);
                        }
                    std::sort(options.begin(), options.end());
                    std::string choices;
                    for (auto& option : options)
                        choices += " " + option.second;
                    throw std::invalid_argument(path + ": unknown field " + key + "; closest first:" + choices);
                }
            }
            return n;
        }

        static Node ExpandedRow(Node row)
        {
            auto fill = [&](const char* component, const char* key, auto value) {
                if (row[component] && !row[component][key])
                    row[component][key] = value;
            };
            fill("LineComponent", "SortingLayer", 0);
            fill("LineComponent", "MaskInteraction", 0);
            fill("TrailComponent", "SortingLayer", 0);
            fill("TrailComponent", "MaskInteraction", 0);
            fill("MeshComponent", "SortingLayer", 0);
            fill("MeshComponent", "SortingOrder", 0);
            fill("EditableMeshComponent", "SortingLayer", 0);
            fill("EditableMeshComponent", "SortingOrder", 0);
            fill("TilemapComponent", "Lighting", 0);
            fill("TilemapComponent", "SortingLayer", 0);
            fill("TilemapComponent", "SortingOrder", 0);
            fill("TilemapComponent", "MaskInteraction", 0);
            fill("TextComponent", "Lighting", 0);
            fill("ParticleSystemComponent", "Lighting", 0);
            fill("TextComponent", "SortingLayer", 0);
            fill("TextComponent", "SortingOrder", 0);
            fill("TextComponent", "MaskInteraction", 0);
            fill("UIWorldComponent", "SortingLayer", 0);
            fill("UIWorldComponent", "SortingOrder", 0);
            fill("ParticleSystemComponent", "SortingLayer", 0);
            fill("ParticleSystemComponent", "SortingOrder", 0);
            fill("ParticleSystemComponent", "MaskInteraction", 0);
            fill("SpriteRendererComponent", "PivotOffset", std::vector<float> {0, 0, 0});
            fill("SpriteRendererComponent", "Lighting", 0);
            fill("ShadowCaster2DComponent", "Colliders", false);
            fill("Light2DComponent", "Sprite", AssetID {}.ToString());
            fill("Light2DComponent", "Layers", YAML::Node(YAML::NodeType::Sequence));
            fill("Light2DComponent", "ShadowLayers", YAML::Node(YAML::NodeType::Sequence));
            fill("SpriteRendererComponent", "SortingLayer", 0u);
            fill("SpriteRendererComponent", "MaskInteraction", 0);
            fill("SpriteRendererComponent", "SortByCentre", false);
            fill("SpriteRendererComponent", "SpriteMask", false);
            fill("SpriteRendererComponent", "Material", AssetID {}.ToString());
            fill("SpriteRendererComponent", "CastShadows", true);
            fill("SpriteRendererComponent", "ReceiveShadows", true);
            if (const auto sprite = row["SpriteRendererComponent"])
                fill("SpriteRendererComponent",
                     "BothSides",
                     sprite["CastShadows"].as<bool>(true) && !sprite["ShadowOnly"].as<bool>(false));
            fill("SpriteRendererComponent", "ShadowOnly", false);
            fill("SpriteRendererComponent", "ShadowFacesLight", false);
            fill("SpriteRendererComponent", "FixedNormal", false);
            fill("SpriteRendererComponent", "Normal", std::vector<float> {0, 1, 0});
            for (const char* picture : {"SpriteRendererComponent", "SpriteMaskComponent"})
            {
                fill(picture, "Sprite", AssetID {}.ToString());
                fill(picture, "Billboard", "Off");
                fill(picture, "DrawMode", "Simple");
                fill(picture, "Size", std::vector<float> {1, 1});
                fill(picture, "Repeat", false);
                fill(picture, "LimitMask", false);
                fill(picture, "MaskThreshold", .5f);
                fill(picture, "MaskFrom", 0u);
                fill(picture, "MaskTo", 0u);
            }
            fill("TransformComponent", "Mobility", "Movable");
            fill("TransformComponent", "RenderLayers", 0u);
            fill("TransformComponent", "CastWhenHidden", false);
            fill("TransformComponent", "SortingLayer", 0);
            fill("TransformComponent", "SortingOrder", 0);
            fill("TransformComponent", "SortingGroup", false);
            fill("TransformComponent", "SortByCentre", false);
            fill("TransformComponent", "SortingOverride", 0);
            fill("TransformComponent", "SortingAxis", std::vector<float> {0, 1, 0});
            fill("TransformComponent", "MaskInteraction", 0);
            for (const char* component : {"DirLightComponent",
                                          "SpotLightComponent",
                                          "PointLightComponent",
                                          "AreaLightComponent",
                                          "CameraComponent"})
                fill(component, "RenderLayers", UINT32_MAX);
            if (const YAML::Node camera = row["CameraComponent"])
                fill("CameraComponent", "Draw", camera["Primary"].as<bool>(false) || bool(camera["Output"]));
            fill("CameraComponent", "Order", 0);
            fill("CameraComponent", "Clear", 0);
            fill("CameraComponent", "ClearColour", std::vector<float> {0, 0, 0, 0});
            fill("CameraComponent", "Rectangle", std::vector<float> {0, 0, 1, 1});
            fill("CameraComponent", "Output", "");
            fill("CameraComponent", "PostEffects", true);
            fill("CameraComponent", "FullQuality", false);
            fill("AnimatorComponent", "RetargetProfile", AssetID {}.ToString());
            fill("AnimatorComponent", "ClockSource", "Game");
            fill("AnimatorComponent", "ClockEntity", 0);
            fill("UIScreenComponent", "Mode", 0);
            fill("UIScreenComponent", "InitialFocus", "");
            fill("UIScreenComponent", "CloseOnBack", true);
            fill("UIScreenComponent", "UseSafeArea", false);
            if (row["GeometryCacheComponent"] && !row["GeometryCacheComponent"]["Payload"])
                fill("GeometryCacheComponent", "Asset", AssetID {}.ToString());
            fill("PrefabInstanceComponent", "SceneryMobility", "Movable");
            fill("VolumeComponent", "Profile", "");
            fill("MusicSetPlayerComponent", "Asset", AssetID {}.ToString());
            fill("TimelinePlayerComponent", "ClockSource", "Timeline");
            fill("TimelinePlayerComponent", "AudioClockTrack", 0);
            fill("TimelinePlayerComponent", "AudioOffset", 0);
            fill("CameraComponent", "AntiAliasing", uint32_t(AntiAliasing::None));
            if (row["CameraComponent"] && !row["CameraComponent"]["Upscaling"])
            {
                UpscalingSettings d;
                row["CameraComponent"]["Upscaling"]["Mode"]        = uint32_t(d.Mode);
                row["CameraComponent"]["Upscaling"]["CustomRatio"] = d.CustomRatio;
            }
            if (row["AudioSourceComponent"])
            {
                AudioSourceComponent d;
                fill("AudioSourceComponent", "Kind", row["AudioSourceComponent"]["Event"] ?
                         int(AudioSourceKind::Event) : int(AudioSourceKind::Clip));
                fill("AudioSourceComponent", "Bus", d.Bus);
                fill("AudioSourceComponent", "Priority", unsigned(d.Priority));
                fill("AudioSourceComponent", "ConcurrencyGroup", d.ConcurrencyGroup);
                fill("AudioSourceComponent", "PinToCenter", d.PinToCenter);
                fill("AudioSourceComponent", "LfeSendDb", d.LfeSendDb);
                fill("AudioSourceComponent", "ReverbZoneSend", d.ReverbZoneSend);
                fill("AudioSourceComponent", "Event", d.Event.ToString());
                fill("AudioSourceComponent", "AttenuationAsset", d.AttenuationAsset.ToString());
                fill("AudioSourceComponent", "GeneratorChannels", unsigned(d.Generator.Channels));
                fill("AudioSourceComponent", "GeneratorSampleRate", d.Generator.SampleRate);
                if (!row["AudioSourceComponent"]["Shape"])
                {
                    auto shape      = row["AudioSourceComponent"]["Shape"];
                    shape["Type"]   = int(d.Shape.Type);
                    shape["Radius"] = d.Shape.Radius;
                    shape["Length"] = d.Shape.Length;
                    for (int i = 0; i < 3; ++i)
                        shape["HalfExtents"].push_back(d.Shape.HalfExtents[i]);
                }
            }
            MultiParentConstraintComponent defaults;
            fill("MultiParentConstraintComponent", "Weight", defaults.Weight);
            fill("MultiParentConstraintComponent", "Active", defaults.Active);
            fill("MultiParentConstraintComponent", "MaintainOffset", defaults.MaintainOffset);
            fill("MultiParentConstraintComponent", "Sources", Node(YAML::NodeType::Sequence));
            return row;
        }
        // Keep the compact representation on disk. Editing needs the complete parameter set,
        // including parameters whose value is still the default.
        static Node ShapeParameters(const ShapeDesc& d)
        {
            Node n;
            n["Type"] = ComponentEditors::ShapeName(d.Type);
            if (d.Type == ShapeType::Cube || d.Type == ShapeType::Prism)
                for (int i = 0; i < 3; ++i)
                    n["Size"].push_back(d.Size[i]);
            if (d.Type == ShapeType::Cube || d.Type == ShapeType::Plane)
                for (int i = 0; i < 3; ++i)
                    n["Subdivisions"].push_back(d.Subdivisions[i]);
            switch (d.Type)
            {
                case ShapeType::Cube:
                case ShapeType::Prism:
                    break;
                case ShapeType::Stairs:
                    n["Height"]    = d.Height;
                    n["Steps"]     = d.Steps;
                    n["SideWalls"] = d.SideWalls;
                    [[fallthrough]];
                case ShapeType::Plane:
                    n["Width"] = d.Width;
                    n["Depth"] = d.Depth;
                    break;
                case ShapeType::Sphere:
                    n["Radius"]   = d.Radius;
                    n["Segments"] = d.Segments;
                    n["Rings"]    = d.Rings;
                    break;
                case ShapeType::Pipe:
                    n["Thickness"] = d.Thickness;
                    [[fallthrough]];
                case ShapeType::Cylinder:
                    n["HeightSegments"] = d.HeightSegments;
                    [[fallthrough]];
                case ShapeType::Cone:
                    n["Radius"]   = d.Radius;
                    n["Height"]   = d.Height;
                    n["Segments"] = d.Sides;
                    break;
                case ShapeType::Arch:
                    n["OuterRadius"] = d.OuterRadius;
                    n["Thickness"]   = d.Thickness;
                    n["Depth"]       = d.Depth;
                    n["Sides"]       = d.Sides;
                    n["Angle"]       = d.Angle;
                    break;
                case ShapeType::Torus:
                    n["MajorRadius"] = d.MajorRadius;
                    n["MinorRadius"] = d.MinorRadius;
                    n["Rows"]        = d.Rows;
                    n["Columns"]     = d.Columns;
                    break;
            }
            return n;
        }
        Node Row(Entity e)
        {
            auto row = SceneSerializer::SerializeRow(e);
            // Prefabs omit a generated animator until its first override. Expose the same fields
            // as a standalone animator without changing the prefab or its serialized defaults.
            if (e.HasComponent<AnimatorComponent>() && !row["AnimatorComponent"])
            {
                Scene scratch;
                auto  actor = scratch.CreateEntity();
                actor.AddComponent<AnimatorComponent>(e.GetComponent<AnimatorComponent>());
                row["AnimatorComponent"] = SceneSerializer::SerializeRow(actor)["AnimatorComponent"];
            }
            row.reset(ExpandedRow(row));
            if (e.HasComponent<EditableMeshComponent>())
            {
                auto        mesh = row["EditableMeshComponent"];
                const auto& c    = e.GetComponent<EditableMeshComponent>();
                if (c.Shape)
                    mesh["Shape"] = ShapeParameters(*c.Shape);
                mesh["CastShadows"]       = c.CastShadows;
                mesh["ReceiveShadows"]    = c.ReceiveShadows;
                mesh["RenderCustomDepth"] = c.RenderCustomDepth;
                mesh["CustomStencil"]     = uint32_t(c.CustomStencil);
            }
            return row;
        }
        Node Settings(Scene& scene)
        {
            auto root = SceneSerializer::SerializeNode(scene, false, true);
            if (!root["Environment"])
            {
                auto sample = CreateRef<Scene>();
                sample->SetEnvironmentSettings(EnvironmentSettings {});
                root["Environment"] = SceneSerializer::SerializeNode(*sample, false, true)["Environment"];
            }
            auto env = root["Environment"];
            if (!env["Fog"]["StartDistance"])
                env["Fog"]["StartDistance"] = FogSettings {}.StartDistance;
            auto ao = env["AmbientOcclusion"];
            if (!ao["Method"])
                ao["Method"] = "ScreenSpace";
            if (!root["PostProcess"]["Bloom"]["AnamorphicRatio"])
                root["PostProcess"]["Bloom"]["AnamorphicRatio"] = 0;
            if (!ao["RayRadius"])
                ao["RayRadius"] = 1.5;
            if (!ao["RayCount"])
                ao["RayCount"] = 1;
            if (!ao["DenoiserStrength"])
                ao["DenoiserStrength"] = 1;
            if (!root["MaterialParameterCollections"])
                root["MaterialParameterCollections"] = Node(YAML::NodeType::Sequence);
            if (!root["PostProcess"]["Materials"])
                root["PostProcess"]["Materials"] = Node(YAML::NodeType::Sequence);
            for (YAML::Node entry : root["PostProcess"]["Materials"])
                if (!entry["Enabled"])
                    entry["Enabled"] = true;
            return root;
        }

        J Describe(const J& v, std::string path = "")
        {
            J result = J::object();
            if (v.is_object())
            {
                for (auto& [k, x] : v.items())
                    result[k] = Describe(x, path + "." + k);
                return result;
            }

            auto pattern = Pattern(path.substr(1));
            auto kind    = Kind(pattern);
            result       = {{"type", kind}, {"default", v}};
            if (kind.find("asset:") == 0)
            {
                result["type"]      = "asset";
                result["assetType"] = kind.substr(6);
            }
            if (kind == "vector" || kind == "colour")
                result["length"] = v.size();
            if (kind == "list" && Kind(pattern + ".*").find("asset:") == 0)
                result["assetType"] = Kind(pattern + ".*").substr(6);
            if (kind == "entity")
                result["component"] = pattern.find("JointComponent.") == 0     ? "RigidBodyComponent" :
                                      pattern == "SurfaceAnchorComponent.Mesh" ? "MeshComponent" :
                                                                                 "TransformComponent";
            if (IsSortingLayer(pattern))
            {
                result["type"] = "choice";
                for (const auto& layer : KansFileSystem::Sorting().Layers)
                    result["choices"].push_back(layer.Name);
            }
            if (auto it = SceneFields::Choices.find(pattern); it != SceneFields::Choices.end())
            {
                result["type"]    = "choice";
                result["choices"] = it->second;
                if (kind != "text")
                    result["firstIndex"] = Base(pattern);
            }
            auto range = [&](double lower, double upper, std::string unit = "", std::string note = "") {
                result["minimum"] = lower;
                result["maximum"] = upper;
                if (!unit.empty())
                    result["unit"] = unit;
                if (!note.empty())
                    result["comment"] = note;
            };

            if (pattern.find("PostProcess.") == 0 || pattern.find("Environment.") == 0)
            {
                for (auto& parameter : VolumeParameters())
                {
                    std::string id = parameter.ID;
                    if (id == "PostProcess.ToneMapping")
                        id = "PostProcess.Tonemapping";
                    if (id.find("PostProcess.Exposure.Camera.") == 0)
                        id.erase(21, 7);
                    if (id != pattern)
                        continue;
                    result["label"] = parameter.Label;
                    if (parameter.Lower < parameter.Upper)
                    {
                        std::string format = parameter.Format;
                        auto        split  = format.find(' ');
                        range(parameter.Lower,
                              parameter.Upper,
                              split == std::string::npos ? "" : format.substr(split + 1));
                    }
                    break;
                }
            }
            using namespace SceneFields;
            auto collider = pattern.find("ColliderComponent.");
            if (collider != std::string::npos)
                for (auto& field : ColliderLimits)
                    if (pattern.substr(collider + sizeof("ColliderComponent.") - 1) == field.Path)
                    {
                        range(field.Lower, field.Upper, field.Unit);
                        result["label"] = field.Label;
                        if (pattern.find(".Material.Values.") != std::string::npos)
                            result["comment"] = MaterialOverride;
                    }
            for (auto& field : Limits)
                if (pattern == field.Path)
                {
                    range(field.Lower, field.Upper, field.Unit);
                    result["label"] = field.Label;
                }
            if (pattern == "AimConstraintComponent.AimAxis" || pattern == "AimConstraintComponent.UpAxis")
                result["comment"] = "AimAxis and UpAxis must be perpendicular.";
            if (pattern == "Environment.Rotation")
                result["unit"] = "degrees";
            if (pattern == "VehicleComponent.Steer")
                range(-1, 1, "", "Positive turns toward local +X, left when driving along +Z.");
            if (pattern == "CameraComponent.PerspectiveNearClip")
                range(.001, 1000, "m");
            if (pattern == "CameraComponent.PerspectiveFarClip")
                range(.01, 100000, "m");
            if (pattern == "CameraComponent.PerspectiveFOV")
                range(FovLower, FovUpper, "degrees", "Vertical field of view.");
            if (pattern == "SpotLightComponent.Beam.Samples")
                range(SamplesLower, SamplesUpper);
            if (pattern == "SpotLightComponent.Beam.Length")
                range(0, RangeUpper, "m", "Zero uses the light range.");
            if (pattern == "SpotLightComponent.InnerConeAngle")
                range(0, 89, "degrees", "Full intensity inside this angle. Must not exceed OuterConeAngle.");
            if (pattern == "SpotLightComponent.OuterConeAngle")
                range(.01, 89, "degrees", "Light fades to zero here. Must be at least InnerConeAngle.");
            if (pattern.find("LightComponent.Range") != std::string::npos)
                range(0, RangeUpper, "m", "Local light cutoff distance.");
            if (pattern.find("LightComponent.Unit") != std::string::npos)
                result["comment"] = "Photometric unit for this light's Intensity.";
            if (pattern == "TextComponent.WrapWidth")
                range(0, WrapUpper, "m", "Zero disables width-based wrapping.");
            if (pattern == "TextComponent.BoxHeight")
                range(0, 1000, "m", "Zero leaves the height unrestricted.");
            auto visible = [&](const std::string& field, J expected) {
                result["visibleWhen"] = {{"path", field}, {"equals", std::move(expected)}};
            };
            if (pattern.rfind("CameraComponent.Perspective", 0) == 0)
                visible("CameraComponent.ProjectionType", "Perspective");
            if (pattern.rfind("CameraComponent.Orthographic", 0) == 0)
                visible("CameraComponent.ProjectionType", "Orthographic");
            if (pattern == "CameraComponent.AspectRatio")
                visible("CameraComponent.FixedAspectRatio", true);
            if (pattern == "CameraComponent.Primary")
                result["comment"] = "Active camera used by Play and game captures.";
            if (pattern == "RigidBodyComponent.AutoMass")
                result["comment"] = "Calculate mass from collider shapes and densities.";
            if (pattern == "AimConstraintComponent.MinRotation" || pattern == "AimConstraintComponent.MaxRotation")
                visible("AimConstraintComponent.LimitsEnabled", true);
            if (pattern.find("LightComponent.Temperature") != std::string::npos)
                visible(pattern.substr(0, pattern.find('.')) + ".UseTemperature", true);
            if (pattern.find("ColliderComponent.Material.Values.") != std::string::npos)
                visible(pattern.substr(0, pattern.find('.')) + ".Material.UseDefault", false);
            if (pattern == "RigidBodyComponent.Mass")
            {
                visible("RigidBodyComponent.AutoMass", false);
                result["unit"]    = "kg";
                result["comment"] = "Positive mass used when AutoMass is off.";
            }
            if (pattern == "RigidBodyComponent.InitialLinearVelocity")
                result["unit"] = "m/s";
            if (pattern == "RigidBodyComponent.InitialAngularVelocity")
                result["unit"] = "rad/s";
            if (pattern.find("CameraComponent.") == 0 && pattern.find("Clip") != std::string::npos)
            {
                result["unit"]    = "m";
                result["comment"] = "Far clip must exceed near clip. Perspective near clip must be positive.";
            }
            if (pattern == "CameraComponent.OrthographicSize")
                result["unit"] = "m";
            if (pattern == "CameraComponent.Clear")
                range(0, uint32_t(CameraClear::Nothing));
            if (kind == "layer mask")
                range(0, UINT32_MAX);
            if (pattern.size() > 6 && pattern.substr(pattern.size() - 6) == ".Layer")
                range(0, 31);
            if (pattern == "AudioSourceComponent.Pan")
            {
                range(-1, 1, "", "Balance from left to right for non-spatial playback.");
                visible("AudioSourceComponent.Spatial", false);
            }
            if (pattern == "AudioSourceComponent.Kind")
                result["comment"] = "Choose a clip, event or audio frames supplied by script.";
            if (pattern == "AudioSourceComponent.Clip" || pattern == "AudioSourceComponent.Event")
                visible("AudioSourceComponent.Kind", pattern.substr(pattern.find('.') + 1));
            if (pattern == "AudioSourceComponent.GeneratorChannels" || pattern == "AudioSourceComponent.GeneratorSampleRate")
            {
                visible("AudioSourceComponent.Kind", "Generator");
                if (pattern == "AudioSourceComponent.GeneratorChannels")
                    range(1, 8, "", "Number of interleaved channels supplied by script.");
                else
                    range(8000, 192000, "Hz", "Frames per second supplied by script.");
            }
            if (pattern == "TextComponent.Text")
                result["comment"] = "Text shown in the scene.";
            if (pattern == "TextComponent.Size")
                result["comment"] = "Character size before applying the entity scale.";
            if (pattern == "ScriptComponent.Entries")
                result["comment"] = "Attached project scripts and their saved fields.";
            if (pattern == "TransformComponent.Position")
                result["comment"] = "Position relative to the parent in metres.";
            if (pattern == "TransformComponent.Scale")
                result["comment"] = "Scale along each local axis.";
            if (pattern == "AudioSourceComponent.ConeOuterGain")
                range(0, 1);
            if (pattern == "AudioSourceComponent.ConeInnerAngle" || pattern == "AudioSourceComponent.ConeOuterAngle")
                range(0, 360, "degrees");
            if (pattern == "PostProcess.Exposure.ShutterSeconds")
                result["unit"] = "s";
            if (pattern == "PostProcess.Exposure.FocalLengthMm" || pattern == "PostProcess.Exposure.SensorHeightMm")
                result["unit"] = "mm";

            for (const auto& f : EmissionFields)
                if (path.find(std::string("LightComponent.") + f.Name) != std::string::npos)
                {
                    result["minimum"] = f.Lower;
                    result["maximum"] = f.Upper;
                    result["unit"]    = f.Unit;
                    result["comment"] = f.Comment;
                }
            if (path == ".TransformComponent.Position")
                result["unit"] = "m";
            if (path == ".TransformComponent.Rotation")
                result["unit"] = "rad";
            if (path.find(".Environment.Fog.") == 0)
                VisitFogFields([&](const char* name, auto member, const char* unit) {
                    if (path != std::string(".Environment.Fog.") + name)
                        return;
                    if (*unit)
                        result["unit"] = unit;
                    FogSettings lower, upper;
                    using T = std::decay_t<decltype(lower.*member)>;
                    if constexpr (std::is_same_v<T, float> || std::is_same_v<T, uint32_t>)
                    {
                        if constexpr (std::is_same_v<T, float>)
                        {
                            lower.*member = -FLT_MAX;
                            upper.*member = FLT_MAX;
                        }
                        else
                        {
                            result["type"] = "integer";
                            lower.*member  = 0;
                            upper.*member  = UINT32_MAX;
                        }
                        result["minimum"] = lower.Validated().*member;
                        result["maximum"] = upper.Validated().*member;
                    }
                });
            return result;
        }

        J ScriptFields(const fs::path& root, const J& args)
        {
            auto name     = args.at("script").get<std::string>();
            auto rows     = ReadGeneratedScriptFields(GeneratedScriptFieldsPath(root), name);
            // Asking the host for defaults constructs a sample script. Keep cinematic discovery offline.
            if (!ScriptEngine::GetSceneContext() &&
                std::any_of(rows.begin(), rows.end(), [](const J& row) { return row.value("cinematic", false); }))
                return {{"fields", std::move(rows)}};
            auto metadata = ManagedFields(name);
            for (auto& row : rows)
                for (const auto& field : metadata)
                    if (field.at("name") == row.at("name"))
                        row["default"] = ScriptValue(field.at("default").at("value"));
            return {{"fields", std::move(rows)}};
        }
    } // namespace SceneCommand

    bool SceneOperations::EntityReference(const std::string& path)
    {
        return FieldKind(path) == "entity";
    }
    std::string SceneOperations::FieldKind(const std::string& path)
    {
        auto field = path;
        for (auto pos = field.find('['); pos != std::string::npos; pos = field.find('['))
        {
            auto end = field.find(']', pos);
            if (end == std::string::npos)
                break;
            field.replace(pos, end - pos + 1, ".*");
        }
        const auto pattern = Pattern(field);
        if (IsSortingLayer(pattern) || pattern == "Light2DComponent.Layers.*" ||
            pattern == "Light2DComponent.ShadowLayers.*" || pattern == "Light2DComponent.GlowLayer")
            return "sorting layer";
        return Kind(pattern);
    }
    SceneOperations::Json SceneOperations::ToJson(const YAML::Node& node, const std::string& path)
    {
        return Value(node, path);
    }

    std::string SceneOperations::ComponentKey(std::type_index type)
    {
        if (type == typeid(TransformComponent))
            return "TransformComponent";
        for (auto& [key, commands] : Types())
            if (commands.Type == type)
                return key;
        return {};
    }

    Entity ResolveToolEntity(Scene& scene, const std::string& ref)
    {
        uint64_t number = 0;
        auto     parsed = std::from_chars(ref.data(), ref.data() + ref.size(), number);
        if (parsed.ec == std::errc {} && parsed.ptr == ref.data() + ref.size() && number)
        {
            auto item = scene.GetEntityByUUID(UUID(number));
            if (item)
                return item;
        }
        Entity match;
        int    count = 0;
        WalkEntities(scene, [&](Entity e, const std::string& full) {
            if (ref == Id(e) || ref == full || ref == e.GetComponent<TagComponent>().Tag)
            {
                match = e;
                ++count;
            }
        });
        Require(count <= 1, "Ambiguous entity " + ref + ". Use its ID or full hierarchy path");
        if (!count)
        {
            J names = J::array();
            WalkEntities(scene, [&](Entity entity, const std::string& full) {
                names.push_back(!ref.empty() && ref.front() == '/' ? full : entity.GetComponent<TagComponent>().Tag);
            });
            throw std::invalid_argument("Unknown entity " + ref + ". Use an ID, name or hierarchy path" +
                                        (names.empty() ? "" : Suggest(ref, names)));
        }
        return match;
    }
} // namespace Kans
