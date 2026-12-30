#include "SceneOperations.h"
#include "Kans3D/Tiles/Tilemap.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <charconv>
#include <cmath>
#include <fstream>
#include <future>
#include <set>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Animation/AnimationData.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Asset/Runtime/MaterialBindings.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Asset/Runtime/TextureData.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Audio/AudioEngine.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Core/Utilities/YamlFields.h"
#include "Kans3D/Physics/PhysicsSerialization.h"
#include "Kans3D/Project/ProjectFile.h"
#include "Kans3D/Project/SourceTransaction.h"
#include "Kans3D/Scene/Prefab/AuthoredPrefab.h"
#include "Kans3D/Scene/Components/SortingOrder.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Environment/FogFields.h"
#include "Kans3D/Scene/Environment/LightFields.h"
#include "Kans3D/Scene/Prefab/PrefabReferences.h"
#include "Kans3D/Scene/Serialization/SceneAssetReferences.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"
#include "Kans3D/Physics/TwoD/PhysicsComponents2D.h"
#include "Kans3D/Scene/Runtime/ScriptedInput.h"
#include "Kans3D/Scene/Environment/VolumeProfile.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "Kans3D/Text/FontAsset.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#include "Kans3D/UI/StringTable.h"
#include "Kans3D/UI/UIAsset.h"
#include "Kans3D/UI/UIInstance.h"
#include "KansEditorCore/Audio/OfflineLevels.h"
#include "KansEditorCore/Physics/ColliderFields.h"
#include "KansEditorCore/Animation/ControllerEditing.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Agent/EditorLink.h"
#include "EntityCreation.h"
#include "KansEditorCore/Export/ExportService.h"
#include "KansEditorCore/Script/GeneratedScriptFields.h"
#include "KansEditorCore/Physics/PhysicsEditing.h"
#include "SceneFieldTypes.h"
#include "KansEditorCore/Script/ScriptTools.h"
#include "KansEditorCore/Assets/SourceEditing.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#endif
namespace Kans
{
    namespace ComponentEditors
    {
        const char* ShapeName(ShapeType);
        void        CreateShape(Entity, ShapeType);
    } // namespace ComponentEditors
    namespace
    {
        using J      = nlohmann::json;
        namespace fs = std::filesystem;
        using Node   = YAML::Node;
        void Require(bool ok, std::string message)
        {
            if (!ok)
                throw std::invalid_argument(message);
        }

        using Change  = std::function<void(Scene&)>;
        using Journal = std::vector<Change>;
        struct Commands
        {
            void (*Add)(Entity);
            void (*Remove)(Entity);
            bool (*Has)(Entity);
            void (*Copy)(Entity, Entity);
            Change (*Remember)(Entity);
            void (*Reset)(Entity);
            std::type_index Type = typeid(void);
        };
        template<class T>
        void ApplyAuthored(Entity dst, const T& value)
        {
            if constexpr (std::is_same_v<T, MaterialParameterDriversComponent>)
            {
                // Both the copy constructor and assignment intentionally discard live overrides.
                dst.PatchComponent<T>([&](T& drivers) { drivers.Bindings = value.Bindings; });
            }
            else
                dst.SetComponent<T>(value);
        }
        template<class T>
        Commands Component()
        {
            return {[](Entity e) { e.AddComponent<T>(); },
                    [](Entity e) { e.RemoveComponent<T>(); },
                    [](Entity e) { return e.HasComponent<T>(); },
                    [](Entity dst, Entity src) { ApplyAuthored(dst, src.GetComponent<T>()); },
                    [](Entity e) -> Change {
                        std::optional<T> value;
                        if (e.HasComponent<T>())
                            value = e.GetComponent<T>();
                        return [id = e.GetUUID(), value = std::move(value)](Scene& scene) mutable {
                            auto             item = scene.GetEntityByUUID(id);
                            std::optional<T> current;
                            if (item.HasComponent<T>())
                                current = item.GetComponent<T>();
                            if (value)
                            {
                                if (current)
                                    ApplyAuthored(item, *value);
                                else
                                    item.AddComponent<T>(*value);
                            }
                            else if (current)
                                item.RemoveComponent<T>();
                            value = std::move(current);
                        };
                    },
                    [](Entity e) { e.SetComponent(T {}); }};
        }
        using CommandMap = std::map<std::string, Commands>;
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
        const CommandMap& Types()
        {
            static const auto types = BuildTypes(AllComponents {});
            return types;
        }
        std::string Id(Entity e) { return std::to_string(uint64_t(e.GetUUID())); }

        using YamlFields::Distance;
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
        J ManagedFields(const std::string& name)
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

        Node ExpandedRow(Node row)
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
        Node ShapeParameters(const ShapeDesc& d)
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
        template<class T>
        T Checked(std::variant<T, AssetError> result)
        {
            if (auto error = std::get_if<AssetError>(&result))
                throw std::invalid_argument(error->Message);
            return std::get<T>(std::move(result));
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
        std::string Contents(const fs::path& path)
        {
            std::ifstream in(path, std::ios::binary);
            Require(in.good() && fs::file_size(path) <= 67108864, "Cannot read scene");
            return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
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

        bool ProjectPath(const std::string& op, const J& args)
        {
            return (op == "read" || op == "write") && !args.contains("entity") &&
                   args.value("path", "").rfind("Project.", 0) == 0;
        }

        J ProjectValue(ProjectFile& file, const std::string& path, const J* value = nullptr)
        {
            auto& render    = file.MeshLod;
            auto& streaming = file.TextureStreaming;
            auto& physics   = file.Physics;
            J     result;
            auto  field = [&](const char* key, auto& target, double lowest, double highest) {
                if (path != key)
                    return;
                using T = std::decay_t<decltype(target)>;
                result  = target;
                if (!value)
                    return;
                if constexpr (std::is_same_v<T, bool>)
                    Require(value->is_boolean(), "Expected boolean");
                else
                    Require((std::is_integral_v<T> ? value->is_number_integer() : value->is_number()) &&
                                *value >= lowest && *value <= highest,
                            "Out of range for " + path);
                target = value->get<T>();
            };
            field("Project.Render.ClusterThreshold", render.ClusterThreshold, 1, 65536);
            field("Project.Render.MaxShadowedSpotLights", render.MaxShadowedSpotLights, 0, 32);
            field("Project.Render.HalfRateSpotShadows", render.HalfRateSpotShadows, 0, 1);
            field("Project.Render.MeshLodBias", render.Bias, -4, 4);
            field("Project.Render.ShadowLodBias", render.ShadowBias, -3, 3);
            field("Project.Render.TexturePoolMiB", streaming.PoolMiB, 0, 65536);
            field("Project.Render.TextureUploadKiB", streaming.UploadKiB, 1, 65536);
            field("Project.Physics.FixedTimeStep", physics.FixedTimeStep, 1e-6, 1);
            field("Project.Physics.MaxSubStepsPerFrame", physics.MaxSubStepsPerFrame, 1, UINT32_MAX);
            field("Project.Physics.SolverPositionIterations", physics.SolverPositionIterations, 1, 255);
            field("Project.Physics.SolverVelocityIterations", physics.SolverVelocityIterations, 1, 255);
            field("Project.Physics.BounceThreshold", physics.BounceThreshold, 0, FLT_MAX);
            field("Project.Physics.SleepThreshold", physics.SleepThreshold, 0, FLT_MAX);
            field("Project.Physics.WorkerThreads", physics.WorkerThreads, 0, 64);
            field("Project.Physics.QueriesHitTriggers", physics.QueriesHitTriggers, 0, 1);
            field("Project.Physics.EnableKinematicPairs", physics.EnableKinematicPairs, 0, 1);
            field("Project.Physics.MaxContactsPerPair", physics.MaxContactsPerPair, 1, 4096);
            if (path == "Project.Render.ClusterCulling")
            {
                result = ClusterModes[int(render.ClusterCulling)];
                if (value)
                {
                    int i = 0;
                    while (i < 3 && *value != ClusterModes[i])
                        ++i;
                    Require(i < 3, "Unknown cluster mode");
                    render.ClusterCulling = ClusterMode(i);
                }
            }
            if (path == "Project.Export.AlwaysInclude")
            {
                result = J::array();
                for (const auto& row : file.AlwaysInclude)
                    result.push_back({{row.Kind, row.Value}});
                if (value)
                {
                    Require(value->is_array(), "Always include must be a list");
                    std::vector<ExportRoot> rows;
                    for (const auto& row : *value)
                    {
                        Require(row.is_object() && row.size() == 1 && row.begin().value().is_string(),
                                "Expected one scene, asset or folder per row");
                        rows.push_back({row.begin().key(), row.begin().value().get<std::string>()});
                    }
                    file.AlwaysInclude = std::move(rows);
                }
            }
            field("Project.Physics2D.XZ", file.Physics2D.XZ, 0, 1);
            if (path == "Project.Physics2D.Gravity")
            {
                result = {file.Physics2D.Gravity.x, file.Physics2D.Gravity.y};
                if (value)
                {
                    Require(value->is_array() && value->size() == 2, "Expected two gravity values");
                    file.Physics2D.Gravity = {value->at(0).get<float>(), value->at(1).get<float>()};
                }
            }
            if (path == "Project.Physics.Gravity")
            {
                result = {physics.Gravity.x, physics.Gravity.y, physics.Gravity.z};
                if (value)
                {
                    Require(value->is_array() && value->size() == 3, "Expected gravity vector");
                    for (int i = 0; i < 3; ++i)
                        physics.Gravity[i] = value->at(i).get<float>();
                }
            }
            Require(!result.is_null(), "Unknown setting " + path);
            if (value)
                physics.Validate();
            return result;
        }

        struct ProjectEdits
        {
            fs::path                 File;
            std::string              Baseline;
            ProjectFile              Settings;
            std::map<std::string, J> Original;

            explicit ProjectEdits(const fs::path& root)
            {
                auto found = FindProjectFile(root);
                if (auto* error = std::get_if<AssetError>(&found))
                    throw std::invalid_argument(error->Message);
                File        = std::get<fs::path>(found);
                Baseline    = Contents(File);
                auto loaded = LoadProjectFile(File);
                if (auto* error = std::get_if<AssetError>(&loaded))
                    throw std::invalid_argument(error->Message);
                Settings = std::get<ProjectFile>(loaded);
            }

            J Edit(const std::string& op, const J& input)
            {
                auto path = input.at("path").get<std::string>();
                auto old  = ProjectValue(Settings, path, op == "write" ? &input.at("value") : nullptr);
                if (op == "read")
                    return {{"value", old}};
                Original.try_emplace(path, old);
                return {{"old", old}, {"new", ProjectValue(Settings, path)}};
            }

            void Commit(Journal& changes)
            {
                std::map<std::string, J> expected;
                for (auto& [path, old] : Original)
                    if (auto value = ProjectValue(Settings, path); value != old)
                        expected[path] = value;
                if (expected.empty())
                    return;
                auto save = [file = File](const ProjectFile& settings, const std::string& baseline) {
                    Require(Contents(file) == baseline, "Project changed on disk");
                    if (auto error = SaveProjectFile(file, settings))
                        throw std::invalid_argument(error->Message);
                    KansFileSystem::SetProjectPhysicsSettings(settings.Physics);
                    KansFileSystem::Physics2D() = settings.Physics2D;
                    KansFileSystem::SetProjectMeshLodSettings(settings.MeshLod);
                    KansFileSystem::SetProjectTextureStreamingSettings(settings.TextureStreaming);
                };
                SceneHistory::FieldChange swap {[file = File, save, values = Original, expected](Scene&) mutable {
                    auto baseline = Contents(file);
                    auto loaded   = LoadProjectFile(file);
                    if (auto* error = std::get_if<AssetError>(&loaded))
                        throw std::invalid_argument(error->Message);
                    auto& settings = std::get<ProjectFile>(loaded);
                    auto  next     = expected;
                    for (auto& [path, value] : expected)
                    {
                        Require(ProjectValue(settings, path) == value, path + " changed on disk");
                        next[path] = values.at(path);
                        ProjectValue(settings, path, &next[path]);
                    }
                    save(settings, baseline);
                    values   = std::move(expected);
                    expected = std::move(next);
                }};
                changes.emplace_back(std::move(swap));
                try
                {
                    save(Settings, Baseline);
                }
                catch (...)
                {
                    changes.pop_back();
                    throw;
                }
            }
        };

        J Page(const J& args, const std::string& key, J items)
        {
            size_t total = items.size(), offset = std::clamp<size_t>(args.value("offset", size_t(0)), 0, total);
            size_t end = std::clamp<size_t>(offset + args.value("limit", total), 0, total);
            if (offset || end < total)
                items = J(items.begin() + offset, items.begin() + end);
            return {{key, std::move(items)}, {"count", total}, {"offset", offset}, {"more", end < total}};
        }
        std::string Suggest(const std::string& word, const J& names)
        {
            std::string best;
            size_t      score = SIZE_MAX;
            for (auto& v : names)
            {
                auto candidate = v.get<std::string>();
                auto d         = Distance(word.substr(0, 128), candidate);
                if (d < score)
                {
                    score = d;
                    best  = candidate;
                }
            }
            return ". Did you mean " + best + "?";
        }
        J Check(const std::string& name, const J& args, OperationAccess level)
        {
            J names = J::array();
            for (auto& op : SceneOperations::Catalog())
            {
                names.push_back(op["name"]);
                if (op["name"] != name)
                    continue;
                Require(level != OperationAccess::Read || op["access"] == "read", "Editing disabled by --access read");
                Require(level >= OperationAccess::Run || op["access"] != "run", "Operation requires --access run");
                Require(level == OperationAccess::All || op["access"] != "all", "Running code requires --access all");
                Require(args.is_object(), "Expected object");
                auto& schema = op["schema"];
                const auto& required = schema.contains("anyOf") && !AssetDocuments::Handles(name, args) ?
                                           schema.at("anyOf").front().at("required") : schema.at("required");
                for (auto& key : required)
                    Require(args.contains(key.get<std::string>()), "Missing " + key.dump());
                for (auto& [key, v] : args.items())
                {
                    if (!schema["properties"].contains(key))
                    {
                        J keys = J::array();
                        for (auto& [k, x] : schema.at("properties").items())
                            keys.push_back(k);
                        if (name == "assets" && (key == "text" || key == "query"))
                            throw std::invalid_argument("Unknown argument " + key + " for assets. Did you mean name?");
                        throw std::invalid_argument("Unknown argument " + key + " for " + name + Suggest(key, keys));
                    }
                    auto type = schema["properties"][key].value("type", "");
                    Require(type.empty() || type == v.type_name() ||
                                (type == "integer" && v.is_number_integer() && v >= 0 &&
                                 v <= ((key == "offset" || key == "limit" || key == "since") ? 67108864u :
                                       (name == "export_run" && key == "frames")             ? UINT32_MAX :
                                                                                               65535u)),
                            key + " expects " + type);
                }
                return op;
            }
            throw std::invalid_argument("Unknown operation " + name + Suggest(name, names));
        }

        bool Equivalent(const J& actual, const J& requested)
        {
            if (actual == requested)
                return true;
            if (actual.is_number() && requested.is_number() &&
                !(actual.is_number_integer() && requested.is_number_integer()))
            {
                const double x = actual.get<double>(), y = requested.get<double>();
                return std::isfinite(x) && std::isfinite(y) &&
                       std::abs(x - y) <= 2 * FLT_EPSILON * std::max(std::abs(x), std::abs(y));
            }
            if (actual.type() != requested.type() || actual.size() != requested.size())
                return false;
            if (actual.is_array())
            {
                for (size_t i = 0; i < actual.size(); ++i)
                    if (!Equivalent(actual[i], requested[i]))
                        return false;
                return true;
            }
            if (actual.is_object())
            {
                for (auto& [k, v] : requested.items())
                    if (!actual.contains(k) || !Equivalent(actual.at(k), v))
                        return false;
                return true;
            }
            return false;
        }

        struct Location
        {
            UUID               Parent = 0, Before = 0;
            TransformComponent Transform;
            std::optional<PrefabAttachmentComponent> Attachment;
            Location(Scene& scene, Entity e) : Transform(e.GetComponent<TransformComponent>())
            {
                if (e.HasComponent<PrefabAttachmentComponent>())
                    Attachment = e.GetComponent<PrefabAttachmentComponent>();
                auto parent = scene.GetParent(e);
                if (parent)
                    Parent = parent.GetUUID();
                const auto& siblings =
                    parent ? parent.GetComponent<RelationshipComponent>().Children : scene.RootOrder();
                if (!siblings.empty() && siblings.back() != e.GetUUID())
                {
                    auto it = std::find(siblings.begin(), siblings.end(), e.GetUUID());
                    if (it != siblings.end() && ++it != siblings.end())
                        Before = *it;
                }
            }
            void Restore(Scene& scene, Entity item) const
            {
                auto parent = scene.GetEntityByUUID(Parent);
                if (Attachment)
                {
                    parent = scene.GetEntityByUUID(Scene::PrefabEntityUUID(Attachment->Instance, Attachment->NodeKey));
                    if (!parent)
                        parent = scene.PendingPrefabParent(*Attachment);
                }
                Require((!Parent || parent) && scene.SetParent(item, parent, scene.GetEntityByUUID(Before), false),
                        "Cannot restore the previous parent");
                if (Attachment)
                {
                    if (item.HasComponent<PrefabAttachmentComponent>())
                        item.SetComponent(*Attachment);
                    else
                        item.AddComponent<PrefabAttachmentComponent>(*Attachment);
                }
            }
        };
        Change RememberMove(Scene& scene, Entity e)
        {
            return [id = e.GetUUID(), location = Location(scene, e)](Scene& current) mutable {
                auto     item = current.GetEntityByUUID(id);
                Location other(current, item);
                location.Restore(current, item);
                item.SetComponent(location.Transform);
                location = other;
            };
        }
        // The same change removes a live branch or puts back its authored entities.
        Change RememberBranch(Scene& scene, Entity root, std::vector<UUID>& ids, bool deleting)
        {
            auto parent = scene.GetParent(root);
            if (parent)
                ids.push_back(parent.GetUUID());
            auto collect = [](Scene& source, Entity first, SceneSnapshot* saved, std::vector<UUID>* touched) {
                auto visit = [&](auto&& self, Entity item) -> void {
                    if (!item.HasComponent<PrefabOwnedComponent>())
                    {
                        if (touched)
                            touched->push_back(item.GetUUID());
                        if (saved)
                            saved->Entities.push_back(CaptureEntity(source, item.GetUUID()));
                    }
                    for (auto child : source.GetChildren(item))
                        self(self, child);
                };
                visit(visit, first);
            };
            SceneSnapshot branch;
            collect(scene, root, deleting ? &branch : nullptr, &ids);
            auto id = root.GetUUID();
            return [id, where = Location(scene, root), branch = std::move(branch), collect](Scene& current) mutable {
                if (auto live = current.GetEntityByUUID(id))
                {
                    where = Location(current, live);
                    branch.Entities.clear();
                    collect(current, live, &branch, nullptr);
                    current.DestroyEntity(live);
                    return;
                }
                branch.Name                         = current.GetName();
                branch.PictureOverride              = current.PictureOverride;
                branch.PostProcess                  = current.GetPostProcessSettings();
                branch.MaterialParameterCollections = current.GetMaterialParameterCollections();
                branch.Environment.reset();
                if (current.HasEnvironmentSettings())
                    branch.Environment = current.GetEnvironmentSettings();
                branch.RootOrder                            = {id};
                branch.Entities.front().Relationship.Parent = UUID(0);
                current.AppendSnapshot(branch);
                auto live = current.GetEntityByUUID(id);
                if (where.Parent || where.Before)
                    where.Restore(current, live);
                branch.Entities.clear();
            };
        }
        bool UsesAsset(const Node& n, const std::string& path, const std::string& id)
        {
            if (n.IsMap())
            {
                for (auto entry : n)
                {
                    auto k = entry.first.Scalar();
                    if (UsesAsset(entry.second, path.empty() ? k : path + "." + k, id))
                        return true;
                }
            }
            else if (n.IsSequence())
            {
                for (auto item : n)
                    if (UsesAsset(item, path + ".*", id))
                        return true;
            }
            else if (n.IsScalar() && n.Scalar() == id)
                return Kind(Pattern(path)).find("asset:") == 0;
            return false;
        }
        template<class Visitor>
        void WalkEntities(Scene& scene, Visitor fn)
        {
            auto visit = [&](auto&& self, Entity e, const std::string& prefix) -> void {
                const auto full = prefix + "/" + e.GetComponent<TagComponent>().Tag;
                fn(e, full);
                for (auto child : scene.GetChildren(e))
                    self(self, child, full);
            };
            for (auto root : scene.GetRootEntities())
                visit(visit, root, "");
        }

#include "PrefabOperations.inl"

        J Execute(Scene&                                    scene,
                  const std::string&                        op,
                  const J&                                  a,
                  Journal*                                  journal   = nullptr,
                  std::vector<UUID>*                        touched   = nullptr,
                  const std::map<std::string, std::string>* aliases   = nullptr,
                  const std::function<J()>&                 assetRows = {},
                  const AssetDocuments*                     documents = nullptr,
                  PrefabWrites*                             writes = nullptr)
        {
            std::string path = a.value("path", ""), component = a.value("component", ""), name = a.value("name", "");
            if (op == "read" && !component.empty())
            {
                Require(path.empty() && !a.contains("paths"), "Specify component, path or paths");
                path = component;
            }
            if (op == "read" || op == "write" || op == "insert" || op == "erase" || op == "reorder")
                path = IndexedPath(path);
            if (op == "attach_script")
                component = "ScriptComponent";
            if (op == "add_sound")
                component = "AudioSourceComponent";
            if (op == "history")
                throw std::invalid_argument("history outside batch only");
            if (op == "components")
            {
                J shapes = J::array(), types = J::array();
                for (int i = 0; i <= int(ShapeType::Prism); ++i)
                    shapes.push_back(ComponentEditors::ShapeName(ShapeType(i)));
                for (auto& item : Types())
                    types.push_back(item.first);
                J presets = J::array();
                for (auto& preset : CreationPresets())
                    presets.push_back(preset.Name);
                static const J descriptions = {
                    {"ActiveComponent", "Enable or disable an entity."},
                    {"AnimatorComponent",
                     "Assign a skeleton and controller. In Play wait for AnimatorComponent.Ready, then read "
                     "AnimatorComponent.Playback or AnimatorComponent.Events for the last frame."},
                    {"AimConstraintComponent", "Rotate toward weighted targets."},
                    {"Light2DComponent", "Light selected sorting layers."},
                    {"ShadowCaster2DComponent", "Block 2D lights with a sprite, polygon or 2D colliders."},
                    {"AreaLightComponent", "Emit light from a rectangle or disc."},
                    {"AudioListenerComponent", "Receive spatial sound."},
                    {"AudioReverbZoneComponent", "Blend reverb inside a box or sphere."},
                    {"AudioSourceComponent", "Play a clip, event or generated sound."},
                    {"RigidBody2DComponent", "Simulate a rigid body on the project plane."},
                    {"BoxCollider2DComponent", "Collide using a rectangle."},
                    {"CircleCollider2DComponent", "Collide using a circle."},
                    {"CapsuleCollider2DComponent", "Collide using a flat capsule."},
                    {"PolygonCollider2DComponent", "Collide using an outline."},
                    {"EdgeCollider2DComponent", "Join edges into a smooth chain."},
                    {"Area2DComponent", "Apply forces inside a trigger."},
                    {"Joint2DComponent", "Connect two flat bodies."},
                    {"CharacterController2DComponent", "Move a character along a path."},
                    {"BoxColliderComponent", "Collide using a box."},
                    {"CameraComponent", "Project a scene into a view."},
                    {"CapsuleColliderComponent", "Collide using a capsule aligned to an axis."},
                    {"CharacterControllerComponent", "Move a character against obstacles."},
                    {"ClothComponent", "Simulate a deformable mesh section."},
                    {"DirLightComponent", "Illuminate the scene with parallel rays, like sunlight."},
                    {"EditableMeshComponent", "Edit vertices and faces or generate a primitive."},
                    {"FogVolumeComponent", "Add local fog in a box or sphere."},
                    {"ForceFieldComponent", "Apply forces inside a region."},
                    {"GeometryCacheComponent", "Play a recorded deformation on a mesh. Add MeshComponent first."},
                    {"IKComponent", "Solve inverse kinematics on a skeleton."},
                    {"IrradianceVolumeComponent", "Sample diffuse indirect lighting on a probe grid."},
                    {"JointComponent", "Constrain two rigid bodies or a body and the world."},
                    {"MaterialParameterDriversComponent", "Drive material parameters from entity transforms."},
                    {"MeshColliderComponent", "Collide using mesh geometry."},
                    {"MeshComponent", "Draw a mesh asset with material slots."},
                    {"MotionColliderComponent", "Constrain secondary motion particles."},
                    {"MultiParentConstraintComponent", "Blend transforms from multiple source entities."},
                    {"MusicSetPlayerComponent", "Play an adaptive music set."},
                    {"ParticleSystemComponent", "Play a visual effects system."},
                    {"PointLightComponent", "Emit local light in all directions."},
                    {"PoseDriverComponent", "Drive values from a skeletal pose."},
                    {"PrefabInstanceComponent", "Link a model and store instance overrides."},
                    {"RagdollComponent", "Simulate a skeleton as connected rigid bodies."},
                    {"ReflectionProbeComponent", "Capture local specular reflections."},
                    {"RigidBodyComponent", "Control static, dynamic or kinematic physics motion."},
                    {"ScriptComponent", "Attach managed script instances and serialized fields."},
                    {"SphereColliderComponent", "Collide using a sphere."},
                    {"ShapeKeysComponent", "Set named morph weights on a mesh and bind expressions."},
                    {"SpotLightComponent", "Emit light inside a cone."},
                    {"SpringBoneComponent", "Simulate secondary bone motion."},
                    {"SortingGroupComponent", "Sort the renderers in this hierarchy as a group."},
                    {"SpriteMaskComponent", "Clip renderers using the alpha of a sprite."},
                    {"LineComponent", "Draw a line through points."},
                    {"TrailComponent", "Leave a fading trail as the object moves."},
                    {"TilemapComponent", "Paint cells from a tile set."},
                    {"SpriteAnimatorComponent", "Play named sprite animations."},
                    {"SpriteRendererComponent", "Draw a textured quad."},
                    {"SurfaceAnchorComponent", "Follow a triangle on a mesh."},
                    {"TextComponent", "Draw styled text in world space."},
                    {"TimelinePlayerComponent", "Play a timeline and bind its tracks to entities."},
                    {"UIScreenComponent", "Draw a UI document on screen."},
                    {"UIWorldComponent", "Draw a UI document in world space."},
                    {"VehicleComponent", "Simulate wheels, suspension and drivetrain."},
                    {"VideoPlayerComponent", "Play a video clip into a texture."},
                    {"VolumeComponent", "Blend environment and post-processing overrides."},
                    {"WindZoneComponent", "Apply wind to affected simulation layers."}};
                return {
                    {"descriptions", descriptions}, {"components", types}, {"shapes", shapes}, {"presets", presets}};
            }
            if (op == "fields")
            {
                auto sample = CreateRef<Scene>();
                sample->SetEnvironmentSettings(EnvironmentSettings {});
                if (component.empty())
                {
                    auto root = Value(Settings(*sample));
                    root.erase("Entities");
                    root.erase("Version");
                    root.erase("Scene");
                    return Describe(root);
                }
                auto e = sample->CreateEntity("Entity");
                if (component != "TagComponent" && component != "TransformComponent")
                {
                    Lookup(component);
                    if (component == "EditableMeshComponent")
                    {
                        auto kind = a.value("kind", "Cube");
                        for (int i = 0; i <= int(ShapeType::Prism); ++i)
                            if (kind == ComponentEditors::ShapeName(ShapeType(i)))
                                ComponentEditors::CreateShape(e, ShapeType(i));
                        Require(e.HasComponent<EditableMeshComponent>(),
                                "Unknown shape " + kind + ". See components.shapes");
                    }
                    else
                        Types().at(component).Add(e);
                }
                auto row = Row(e);
                if (component == "EditableMeshComponent")
                    for (auto key : {"Positions", "Indices", "FaceSizes", "FaceAttributes"})
                        row[component].remove(key);
                return Describe(Value(Field(row, component), component), "." + component);
            }

            auto resolve = [&](std::string ref) {
                if (aliases && aliases->count(ref))
                    ref = aliases->at(ref);
                return ResolveToolEntity(scene, ref);
            };
            auto optional = [&](const char* key) {
                return a.contains(key) ? resolve(a.at(key).get<std::string>()) : Entity {};
            };
            if (touched)
            {
                if (auto target = optional("entity"))
                {
                    touched->push_back(target.GetUUID());
                    if (target.HasComponent<PrefabOwnedComponent>())
                        touched->push_back(target.GetComponent<PrefabOwnedComponent>().Instance);
                }
                else if (op != "create" && op != "place")
                    touched->push_back(UUID(0));
                if (auto parent = optional("parent"))
                    touched->push_back(parent.GetUUID());
            }
            if (op == "find")
            {
                J    rows  = J::array();
                auto lower = [](std::string v) {
                    for (char& c : v)
                        c = char(std::tolower((unsigned char)c));
                    return v;
                };
                auto filter = component.empty() ? nullptr : &Lookup(component);
                name        = lower(name);
                WalkEntities(scene, [&](Entity e, const std::string& full) {
                    auto tag = e.GetComponent<TagComponent>().Tag;
                    if (tag.find(a.value("tag", "")) == std::string::npos ||
                        (!path.empty() && full != path))
                        return;
                    J matches = J::array();
                    if (!name.empty())
                    {
                        if (lower(tag).find(name) != std::string::npos)
                            matches.push_back("name");
                        for (const auto& item : Types())
                            if (lower(item.first).find(name) != std::string::npos && item.second.Has(e))
                                matches.push_back(item.first);
                        if (matches.empty())
                            return;
                    }
                    if (filter && !filter->Has(e))
                        return;
                    if (a.contains("asset") && !UsesAsset(Row(e), "", a.at("asset").get<std::string>()))
                        return;
                    auto pos = e.GetComponent<TransformComponent>().Position;
                    for (int i = 0; i < 3; i++)
                        if ((a.contains("lower") && pos[i] < a["lower"].at(i).get<float>()) ||
                            (a.contains("upper") && pos[i] > a["upper"].at(i).get<float>()))
                            return;
                    rows.push_back({{"id", Id(e)}, {"name", tag}, {"path", full}});
                    if (!matches.empty())
                        rows.back()["matched"] = std::move(matches);
                });
                return Page(a, "entities", std::move(rows));
            }
            if (op == "create")
            {
                Require(name.size() <= 4096 && name.find('\0') == std::string::npos, "Invalid name");
                auto parent = optional("parent");
                auto e      = scene.CreateEntity(name);
                if (journal)
                    journal->push_back(RememberBranch(scene, e, *touched, false));
                if (parent)
                    Require(scene.SetParent(e, parent, {}, false), "Invalid parent");
                auto kind = a.value("kind", "");
                const bool firstCamera = (kind == "Camera" || kind == "CameraComponent") && !scene.GetCameraEntity();
                if (!kind.empty())
                {
                    if (Types().count(kind))
                    {
                        if (kind == "GeometryCacheComponent")
                            e.AddComponent<MeshComponent>();
                        Types().at(kind).Add(e);
                    }
                    else
                    {
                        bool found = false;
                        for (auto& preset : CreationPresets())
                            if (preset.Name == kind)
                            {
                                preset.Create(e);
                                found = true;
                                break;
                            }
                        for (int i = 0; i <= int(ShapeType::Prism); ++i)
                            if (kind == ComponentEditors::ShapeName(ShapeType(i)))
                            {
                                ComponentEditors::CreateShape(e, ShapeType(i));
                                if (parent)
                                    e.PatchComponent<TransformComponent>([](TransformComponent& t) { t.Position = {}; });
                                found = true;
                                break;
                            }
                        if (!found)
                        {
                            auto list    = Execute(scene, "components", J::object());
                            J    options = J::array();
                            for (auto k : {"components", "presets", "shapes"})
                                for (auto& item : list[k])
                                    options.push_back(item);
                            throw std::invalid_argument("Unknown kind " + kind + Suggest(kind, options));
                        }
                    }
                }
                if (kind == "Camera" || kind == "CameraComponent")
                    e.PatchComponent<CameraComponent>([&](CameraComponent& c) {
                        c.Primary = firstCamera;
                        c.Draw    = true;
                    });
                return {{"id", Id(e)}, {"old", nullptr}, {"new", {{"name", name}, {"kind", kind}}}};
            }
            if (op == "place")
            {
                auto id = AssetID::FromString(a.at("asset").get<std::string>());
                Require(id.IsValid(), "Expected prefab product id");
                auto parent   = optional("parent");
                auto instance = scene.GetAssetManager() ?
                                    Checked(InstantiatePrefabChecked(scene, id, parent ? uint64_t(parent.GetUUID()) : 0)) :
                                    scene.InstantiatePrefab(id, {}, parent ? parent.GetUUID() : UUID(0));
                Require(bool(instance), "Could not instantiate prefab");
                if (journal)
                    journal->push_back(RememberBranch(scene, instance, *touched, false));
                return {{"id", Id(instance)}, {"old", nullptr}, {"new", id.ToString()}};
            }
            if (op == "uses")
            {
                auto id    = a.at("asset").get<std::string>();
                J    paths = J::array();
                scene.CapturePrefabOverrides();
                std::set<std::string> seen;
                VisitSceneReferences(SceneSerializer::SerializeNode(scene), [&](const SceneReference& ref) {
                    if (ref.ID.ToString() != id)
                        return;
                    const auto path = (ref.Owner().empty() ? "scene" : ref.Owner()) + "." +
                                      (ref.StoredPath.empty() ? ref.Field : ref.StoredPath);
                    if (seen.insert(path).second)
                        paths.push_back(path);
                });
                return {{"references", paths}};
            }
            auto e = optional("entity");
            if (op == "prefab_unpack")
            {
                const bool complete = a.value("complete", false);
                const auto reason   = SceneOperations::UnpackReason(scene, e, complete);
                Require(reason.empty(), reason);
                scene.CapturePrefabOverrides();
                auto unpack = [&](auto&& self, Entity part) -> void {
                    if (part.HasComponent<PrefabInstanceComponent>())
                        UnpackInstance(scene, part);
                    if (complete)
                        for (auto child : scene.GetChildren(part))
                            self(self, child);
                };
                unpack(unpack, e);
                return {{"id", Id(e)}};
            }
            if (op == "prefab_create" || op == "prefab_apply" || op == "prefab_revert")
                return EditPrefab(scene, e, op, a, documents, writes);
            if (op == "read" && a.contains("paths"))
            {
                Require(path.empty(), "Specify path or paths");
                J    fields  = J::object();
                auto request = a;
                request.erase("paths");
                for (const auto& p : a.at("paths"))
                {
                    const auto key  = p.get<std::string>();
                    request["path"] = key;
                    fields[key]     = Execute(scene, op, request, nullptr, nullptr, aliases).at("value");
                }
                return {{"value", fields}};
            }
            if (op == "read" && (path == "AnimatorComponent.Playback" || path == "AnimatorComponent.Ready" ||
                                 path == "AnimatorComponent.Events"))
            {
                Require(e && e.HasComponent<AnimatorComponent>(), "Choose an entity with an AnimatorComponent");
                const auto& animator = e.GetComponent<AnimatorComponent>();
                if (path == "AnimatorComponent.Ready" && !animator.LastError)
                    return {{"value", bool(animator.Player && animator.ControllerSource)}};
                Require(animator.Player && animator.ControllerSource,
                        animator.LastError ?
                            animator.LastError->Message :
                            "Animator is not ready. Assign a skeleton and controller and advance Play");
                if (path == "AnimatorComponent.Events")
                {
                    J events = J::array();
                    for (const auto& event : animator.Events)
                        if (event.Event)
                            events.push_back(ControllerEvent(event));
                    return {{"value", std::move(events)}};
                }
                return {{"value", ControllerLayers(*animator.Player, animator.ControllerSource->GetData())}};
            }
            const std::string prefix = "ScriptComponent.Entries.";
            auto scriptStorage       = [&](const std::string& script, const std::string& key, J envelope, J& value) {
                auto type = envelope.at("type").get<std::string>();
                auto data = value;
                if (type.find("ref:") != std::string::npos)
                {
                    auto encodeRef = [&](J& ref) {
                        if (ref.is_null())
                            return;
                        if (ref.is_object())
                        {
                            Require(ref.contains("$entity") && ref.at("$entity").is_number_unsigned() &&
                                        (!ref.contains("slot") || ref.at("slot").is_number_unsigned()),
                                    path + " expects an entity reference");
                            return;
                        }
                        if (ref.is_number_integer())
                            ref = ref.dump();
                        Require(ref.is_string(), path + " expects an entity id");
                        ref = J {{"$entity", uint64_t(resolve(ref.get<std::string>()).GetUUID())}, {"slot", 0}};
                    };
                    if (data.is_array())
                        for (auto& item : data)
                            encodeRef(item);
                    else
                        encodeRef(data);
                }
                if (!script.empty())
                {
                    const auto payload = J {{"$validate", {{"name", key}, {"value", data}}}}.dump();
                    auto       result  = J::parse(ScriptEngine::Fields(0, 0, script, payload.c_str()), nullptr, false);
                    Require(result.is_object() && result.value("valid", false),
                            path + " expects " + type + " for " + key +
                                (result.is_object() ? " " + result.value("error", "") : ""));
                }
                value             = ScriptValue(data);
                envelope["value"] = data;
                return envelope.dump();
            };
            if ((op == "read" || op == "write") && path.rfind(prefix, 0) == 0 &&
                ScriptEngine::GetSceneContext() == &scene && e && e.HasComponent<ScriptComponent>())
            {
                auto dot = path.find(".Fields.", prefix.size());
                if (dot != std::string::npos)
                {
                    auto index = path.substr(prefix.size(), dot - prefix.size());
                    Require(!index.empty() && index.find_first_not_of("0123456789") == std::string::npos,
                            "Use a script entry index starting at 0");
                    const auto& entry = e.GetComponent<ScriptComponent>().Entries.at(std::stoul(index));
                    const auto key = path.substr(dot + 8);
                    auto data = [&]() {
                        auto rows = J::parse(ScriptEngine::Fields(e.GetUUID(), entry.InstanceID, entry.ClassName),
                                             nullptr, false);
                        J names = J::array();
                        for (const auto& field : rows)
                        {
                            names.push_back(field.at("name"));
                            if (field.at("name") == key)
                            {
                                Require(field.contains("live"), "Script instance unavailable");
                                return field.at("live");
                            }
                        }
                        throw std::invalid_argument("Unknown script field " + key + Suggest(key, names));
                    };
                    auto envelope = data();
                    J    old      = ScriptValue(envelope.at("value"));
                    if (op == "read")
                        return {{"value", old}};
                    auto value = a.at("value");
                    auto payload = J {{key, scriptStorage(entry.ClassName, key, envelope, value)}}.dump();
                    ScriptEngine::Fields(e.GetUUID(), entry.InstanceID, entry.ClassName, payload.c_str());
                    return {{"old", old}, {"new", ScriptValue(data().at("value"))}, {"saved", false}};
                }
            }
            if (op == "overrides" || op == "revert_override")
            {
                scene.CapturePrefabOverrides();
                if (e && e.HasComponent<PrefabOwnedComponent>() && !e.HasComponent<PrefabInstanceComponent>())
                    e = scene.GetPrefabInstanceRoot(e);
                Require(e && e.HasComponent<PrefabInstanceComponent>(), "Expected prefab instance root");
                auto values = [e]() {
                    return Value(Row(e)["PrefabInstanceComponent"]["Overrides"], "PrefabInstanceComponent.Overrides");
                };
                auto previous = values();
                if (op == "overrides")
                    return {{"overrides", previous}};
                auto nodeKey = a.at("key").get<std::string>();
                while (e.GetComponent<PrefabInstanceComponent>().Authored && nodeKey.find('/') != std::string::npos)
                {
                    const auto split = nodeKey.find('/');
                    e = scene.GetEntityByUUID(Scene::PrefabEntityUUID(e.GetUUID(), nodeKey.substr(0, split)));
                    Require(e && e.HasComponent<PrefabInstanceComponent>(), "Unknown nested prefab");
                    nodeKey.erase(0, split + 1);
                }
                Require(e.GetComponent<PrefabInstanceComponent>().Overrides.count(nodeKey) != 0,
                        "Unknown override key");
                const auto  field = a.value("field", "");
                const auto& link  = e.GetComponent<PrefabInstanceComponent>();
                if (field.empty())
                {
                    scene.ClearPrefabOverride(e, nodeKey);
                    Require(!link.Overrides.count(nodeKey), "Cannot restore this part. Another entity uses its ID.");
                }
                else
                {
                    Require(!link.Authored, "Use Revert to Prefab for an authored field");
                    const auto& edit = link.Overrides.at(nodeKey);
                    if (field.rfind("MeshComponent.Materials.", 0) == 0)
                    {
                        const auto index  = field.substr(std::string("MeshComponent.Materials.").size());
                        uint32_t   slot   = 0;
                        const auto end    = index.data() + index.size();
                        const auto result = std::from_chars(index.data(), end, slot);
                        Require(result.ec == std::errc {} && result.ptr == end && edit.Materials.count(slot),
                                "Choose a changed material slot");
                        scene.SetPrefabMaterialOverride(e, nodeKey, slot, {});
                    }
                    else
                    {
                        Require(edit.LocalTransform && link.Nodes.count(nodeKey), "Choose a changed transform");
                        auto        transform = *edit.LocalTransform;
                        const auto& base      = link.Nodes.at(nodeKey).BaseTransform;
                        if (field == "TransformComponent.Position")
                            transform.Position = base.Position;
                        else if (field == "TransformComponent.Rotation")
                            transform.Rotation = base.Rotation;
                        else if (field == "TransformComponent.Scale")
                            transform.Scale = base.Scale;
                        else
                        {
                            Require(field == "TransformComponent", "Choose position, rotation or scale");
                            transform = base;
                        }
                        scene.SetPrefabTransformOverride(e, nodeKey, transform);
                    }
                }
                return {{"old", previous}, {"new", values()}};
            }
            if (op == "read" || op == "write" || op == "insert" || op == "erase" || op == "reorder")
            {
                if (e && path == "TransformComponent.SortingGroup" && (op == "read" || op == "write"))
                {
                    const bool old =
                        e.HasComponent<SortingGroupComponent>() || e.GetComponent<TransformComponent>().SortingGroup;
                    if (op == "read")
                        return {{"value", old}};
                    const bool enabled = a.at("value").get<bool>();
                    if (old != enabled)
                    {
                        if (journal)
                        {
                            journal->push_back(Component<SortingGroupComponent>().Remember(e));
                            const auto& t = e.GetComponent<TransformComponent>();
                            if (t.SortingGroup || (enabled && (t.SortingOrder || t.SortingLayer)))
                                journal->push_back(Component<TransformComponent>().Remember(e));
                        }
                        SetSortingGroup(e, enabled);
                    }
                    return {{"old", old}, {"new", enabled}};
                }
                if (e && (path == "TransformComponent.SortingLayer" || path == "TransformComponent.SortingOrder" ||
                          path == "TransformComponent.MaskInteraction" || path == "TransformComponent.SortByCentre"))
                {
                    const auto field = path.substr(path.find('.'));
                    const bool key   = field == ".SortingLayer" || field == ".SortingOrder";
                    if (key && e.HasComponent<SortingGroupComponent>())
                        path = "SortingGroupComponent" + field;
                    else if (e.HasComponent<SpriteRendererComponent>())
                        path = "SpriteRendererComponent" + field;
                    else if (field != ".SortByCentre" && e.HasComponent<TilemapComponent>())
                        path = "TilemapComponent" + field;
                    else if (key && e.HasComponent<MeshComponent>())
                        path = "MeshComponent" + field;
                    else if (key && e.HasComponent<EditableMeshComponent>())
                        path = "EditableMeshComponent" + field;
                    else if (field != ".SortByCentre" && e.HasComponent<TextComponent>())
                        path = "TextComponent" + field;
                    else if (key && e.HasComponent<UIWorldComponent>())
                        path = "UIWorldComponent" + field;
                    else if (field != ".SortByCentre" && e.HasComponent<ParticleSystemComponent>())
                        path = "ParticleSystemComponent" + field;
                    else if (field != ".SortByCentre" && e.HasComponent<LineComponent>())
                        path = "LineComponent" + field;
                    else if (field != ".SortByCentre" && e.HasComponent<TrailComponent>())
                        path = "TrailComponent" + field;
                }
                auto        row    = e ? Row(e) : Settings(scene);
                J           codecs = J::object();
                std::string script, fieldKey;
                size_t      scriptIndex = 0;
                bool        cleanup     = false;
                const auto  target      = Pattern(path);
                if (e &&
                    (target == "ScriptComponent.Entries.*.Fields" || target == "ScriptComponent.Entries.*.Fields.*"))
                {
                    auto end            = path.find(".Fields", prefix.size());
                    auto entry = Field(row, path.substr(0, end));
                    scriptIndex         = std::stoul(path.substr(prefix.size(), end - prefix.size()));
                    const auto& current = e.GetComponent<ScriptComponent>().Entries.at(scriptIndex);
                    script              = current.ClassName;
                    if (!entry["Fields"])
                        entry["Fields"] = Node(YAML::NodeType::Map);
                    if (target == "ScriptComponent.Entries.*.Fields.*")
                        fieldKey = path.substr(end + 8);
                    if (ScriptEngine::EntityClassExists(script))
                    {
                        auto stored  = J(current.Fields).dump();
                        auto preview = J::parse(
                            ScriptEngine::Fields(0, current.InstanceID, script, stored.c_str()), nullptr, false);
                        Require(preview.is_array(), "Cannot preview fields for " + script);
                        for (const auto& field : preview)
                        {
                            auto key    = field.at("name").get<std::string>();
                            codecs[key] = field.at("default");
                            if (!fieldKey.empty() && key != fieldKey)
                                continue;
                            for (const auto& alias : field.at("aliases"))
                                cleanup |= entry["Fields"].remove(alias.get<std::string>());
                            if (field.at("restored") || key == fieldKey)
                            {
                                entry["Fields"][key] = field.at("authored").dump();
                                cleanup |= field.at("restored") && field.at("authored") == field.at("default");
                            }
                        }
                    }
                }
                if (op == "read")
                {
                    J result = Value(Field(row, path), path);
                    if (e && path.empty())
                    {
                        auto children = [&](auto&& self, Entity parent, J& data, int depth) -> void {
                            if (depth <= 0)
                                return;
                            data["children"] = J::array();
                            auto   children  = scene.GetChildren(parent);
                            size_t i = 0, offset = parent == e ? a.value("offset", 0) : 0,
                                   limit  = parent == e ? a.value("limit", children.size()) : children.size();
                            data["count"] = children.size();
                            data["more"]  = offset + limit < children.size();
                            for (auto child : children)
                            {
                                if (i++ < offset)
                                    continue;
                                if (i > offset + limit)
                                    break;
                                auto item = Value(Row(child));
                                self(self, child, item, depth - 1);
                                data["children"].push_back(item);
                            }
                        };
                        children(children, e, result, a.value("depth", 0));
                    }
                    return {{"value", result}};
                }
                auto top = path.substr(0, path.find('.'));
                Require(!path.empty() && (e ? (top != "Entity" && top != "Parent") :
                                              (top == "Environment" || top == "PostProcess" ||
                                               top == "MaterialParameterCollections")),
                        "Invalid editable path " + path);
                if (e && e.HasComponent<PrefabOwnedComponent>() &&
                    !scene.GetPrefabInstanceRoot(e).GetComponent<PrefabInstanceComponent>().Authored)
                {
                    Require(top != "TagComponent" && top != "PrefabInstanceComponent",
                            "The parent prefab sets this part's name and model");
                    Require(path != "MeshComponent" && path != "MeshComponent.Mesh" &&
                                path != "MeshComponent.Section" && path != "MeshComponent.CastShadows" &&
                                path != "MeshComponent.ReceiveShadows",
                            "The prefab sets this part's mesh and shadow flags");
                }
                const bool shapeEdit = path == "EditableMeshComponent.Shape" ||
                                       path.rfind("EditableMeshComponent.Shape.", 0) == 0;
                if (shapeEdit && e.HasComponent<EditableMeshComponent>())
                    Require(e.GetComponent<EditableMeshComponent>().Shape.has_value(),
                            "Mesh was edited by hand. Create a primitive to edit Shape parameters.");
                auto node = Field(row, path);

                J    old = Value(node, path), next = old;
                auto rule    = Describe(old, "." + path);
                if (old.is_object())
                    rule = {{"type", "object"}};
                auto pattern = Pattern(path);
                if (op == "write")
                {
                    next = a.at("value");
                    if (path == "ShadowCaster2DComponent" && next.is_object() && !next.contains("Colliders"))
                        next["Colliders"] = false;
                    if (path == "EditableMeshComponent.Shape" && next.is_object() &&
                        next.value("Type", old.at("Type")) == old.at("Type"))
                    {
                        auto merged = old;
                        merged.update(next);
                        next = std::move(merged);
                    }
                    if (rule.contains("choices"))
                    {
                        auto& options = rule.at("choices");
                        auto  base    = Base(pattern);
                        if (next.is_number_integer() && next >= base && next < options.size() + base)
                            next = options.at(next.get<size_t>() - base);
                        Require(std::find(options.begin(), options.end(), next) != options.end(),
                                path + " expects one of " + options.dump());
                    }
                    if (rule.contains("minimum") && !next.is_null())
                    {
                        bool valid = next.is_number() && ((rule["type"] != "integer" && rule["type"] != "layer mask") ||
                                                          next.is_number_integer());
                        auto within = [&](const J& x) {
                            return x.is_number() && x.get<float>() >= rule["minimum"].get<float>() &&
                                   x.get<float>() <= rule["maximum"].get<float>();
                        };
                        if (valid)
                            valid = within(next);
                        else if (next.is_array() && rule.contains("length"))
                            valid = next.size() == old.size() && std::all_of(next.begin(), next.end(), within);
                        Require(valid,
                                path + " expects " + rule["type"].get<std::string>() + " in [" +
                                    rule["minimum"].dump() + ", " + rule["maximum"].dump() + "]");
                    }
                    if (rule["type"] == "entity")
                    {
                        if (next.is_number_integer())
                            next = next.dump();
                        Require(next.is_string(), path + " expects entity id, name or hierarchy path");
                        if (next != "0")
                        {
                            auto target = resolve(next.get<std::string>());
                            auto needed = rule.at("component").get<std::string>();
                            Require(Lookup(needed).Has(target), path + " requires " + needed);
                            next = Id(target);
                        }
                    }
                    Require((target == "ScriptComponent.Entries.*.Fields.*" &&
                             (old.is_null() || codecs.contains(fieldKey))) ||
                                (pattern == "AudioSourceComponent.LfeSendDb" && (next.is_null() || next.is_number())) ||
                                old.type() == next.type() || (old.is_number() && next.is_number()) ||
                                (rule["type"] == "integer" && (old.is_null() || next.is_null())),
                            path + " expects " + rule["type"].get<std::string>());
                }
                else if (next.is_array())
                {
                    auto listIndex = [&](const J& value) {
                        Require(value.is_number_integer() && value >= 0 && value.get<uint64_t>() <= SIZE_MAX,
                                path + " needs a whole number starting at 0");
                        return value.get<size_t>();
                    };
                    auto index = listIndex(a.at("index"));
                    Require(index < next.size() || (op == "insert" && index == next.size()),
                            path + " index out of bounds");
                    if (op == "insert")
                        next.insert(next.begin() + index, a.at("value"));
                    else
                    {
                        J item = next.at(index);
                        next.erase(index);
                        if (op == "reorder")
                        {
                            auto to = listIndex(a.at("to"));
                            Require(to <= next.size(), "Invalid destination");
                            next.insert(next.begin() + to, item);
                        }
                    }
                }
                else
                {
                    Require(next.is_object() && op != "reorder", path + " expects list or map");
                    auto k = a.at("index").get<std::string>();
                    if (op == "insert")
                    {
                        Require(!next.contains(k), "Key already exists");
                        next[k] = a.at("value");
                    }
                    else
                        Require(next.erase(k) == 1, "Unknown key " + k);
                }

                auto references = [&](auto&& self, J& value, const std::string& key) -> void {
                    if (Kind(key) == "entity")
                    {
                        if (value.is_number_unsigned() || value.is_number_integer())
                            value = value.dump();
                        Require(value.is_string(), path + " expects an entity id");
                        if (value != "0")
                            value = Id(resolve(value.get<std::string>()));
                    }
                    else if (value.is_object() || value.is_array())
                        for (auto& [part, child] : value.items())
                            self(self, child, Pattern(key + "." + part));
                };
                if (next.is_structured() && top != "ScriptComponent")
                    references(references, next, pattern);
                if (aliases && (path == "TimelinePlayerComponent.Bindings" ||
                                path.rfind("TimelinePlayerComponent.Bindings.", 0) == 0))
                {
                    auto checkTarget = [&](const std::string& key, const J& value) {
                        if (value != "0")
                            CheckTimelineBinding(scene,
                                                 e.GetComponent<TimelinePlayerComponent>().Timeline,
                                                 key,
                                                 resolve(value.get<std::string>()),
                                                 assetRows,
                                                 documents);
                    };
                    if (next.is_object())
                    {
                        for (const auto& [key, value] : next.items())
                            if (!old.contains(key) || old.at(key) != value)
                                checkTarget(key, value);
                    }
                    else if (old != next)
                        checkTarget(path.substr(path.rfind('.') + 1), next);
                }
                if (!cleanup && old == next)
                    return {{"old", old}, {"new", old}};
                if (path == "ShadowCaster2DComponent.Colliders" && next == true)
                    row[top]["Polygon"] = false;
                if (path == "ShadowCaster2DComponent.Polygon" && next == true)
                    row[top]["Colliders"] = false;
                if (path == "SpriteRendererComponent.CastShadows" && next == false)
                {
                    row[top]["ShadowOnly"] = false;
                    row[top]["BothSides"]  = false;
                }
                if ((path == "SpriteRendererComponent.ShadowOnly" || path == "SpriteRendererComponent.BothSides") &&
                    next == true)
                {
                    row[top]["CastShadows"]                                                             = true;
                    row[top][path == "SpriteRendererComponent.ShadowOnly" ? "BothSides" : "ShadowOnly"] = false;
                }
                if (auto envelope = ScriptEnvelope(node, pattern); !envelope.is_null())
                    node = scriptStorage(codecs.contains(fieldKey) ? script : "", fieldKey, envelope, next);
                else if (target == "ScriptComponent.Entries.*.Fields")
                {
                    Node stored(YAML::NodeType::Map);
                    for (auto& [key, value] : next.items())
                    {
                        auto prior = ScriptEnvelope(node[key], target + ".*");
                        if (prior.is_null() && codecs.contains(key))
                            prior = codecs.at(key);
                        if (prior.is_null())
                        {
                            Require(value.is_string(),
                                    "Unknown script field " + key + ". Build scripts and call fields");
                            stored[key] = value.get<std::string>();
                        }
                        else
                            stored[key] = scriptStorage(codecs.contains(key) ? script : "", key, prior, value);
                    }
                    node = stored;
                }
                else if (rule.contains("firstIndex"))
                {
                    auto& options = rule.at("choices");
                    int   ordinal =
                        int(std::find(options.begin(), options.end(), next) - options.begin()) + Base(pattern);
                    if (pattern == "MotionColliderComponent.Shape.Type")
                    {
                        auto collider = e.GetComponent<MotionColliderComponent>();
                        collider.Shape    = SceneFields::ChangeColliderType(collider.Shape, ordinal);
                        row[top]["Shape"] = PhysicsYaml::Encode(collider)["Shape"];
                    }
                    else
                        node = ordinal;
                }
                else if (IsSortingLayer(pattern))
                {
                    Require(next.is_string(), "Choose a sorting layer by name");
                    const auto  name  = next.get<std::string>();
                    const auto* layer = KansFileSystem::Sorting().Find(name);
                    Require(layer != nullptr, "Unknown sorting layer " + name);
                    node = layer->ID;
                }
                else if (pattern == "AudioSourceComponent.LfeSendDb" && next.is_null())
                    row[top].remove("LfeSendDb");
                else
                    node = Encode(next);
                try
                {
                    Node root;
                    if (e)
                    {
                        Require(Lookup(top).Has(e), "Missing " + top);
                        root["Version"]     = 1;
                        root["Scene"]       = "Edit";
                        root["PostProcess"] = Node(YAML::NodeType::Map);
                        Node edit;
                        if (top == "EditableMeshComponent" && row[top]["Shape"])
                        {
                            auto shape = row[top]["Shape"];
                            if (shape["Segments"] && shape["Type"].Scalar() != "Sphere")
                            {
                                shape["Sides"] = shape["Segments"];
                                shape.remove("Segments");
                            }
                        }
                        for (auto k : {"Entity", "TagComponent", "TransformComponent", top.c_str()})
                            edit[k] = row[k];
                        // Inspection expands legacy defaults. Only a direct edit opts into explicit drawing.
                        if (top == "CameraComponent" && path != "CameraComponent.Draw" &&
                            !e.GetComponent<CameraComponent>().Draw.has_value())
                            edit[top].remove("Draw");
                        if (top == "TransformComponent" && path != "TransformComponent.Mobility" &&
                            path != "TransformComponent.Matrix")
                            edit[top].remove("Matrix");
                        root["Entities"].push_back(edit);
                    }
                    else
                        root = row;
                    auto candidate = Checked(SceneSerializer::DeserializeNodeChecked(root, true));
                    auto source    = e ? candidate->GetEntityByUUID(e.GetUUID()) : Entity {};
                    if (top == "EditableMeshComponent")
                    {
                        auto& mesh   = source.GetComponent<EditableMeshComponent>();
                        mesh.Visible = e.GetComponent<EditableMeshComponent>().Visible;
                        if (shapeEdit)
                            RegenerateShape(mesh);
                    }
                    else if (top == "AnimatorComponent")
                    {
                        auto& animator      = source.GetComponent<AnimatorComponent>();
                        animator.InstanceID = e.GetComponent<AnimatorComponent>().InstanceID;
                        if (path == "AnimatorComponent.Controller" && next != old)
                            AssignController(animator, animator.Controller);
                    }
                    else if (top == "MeshComponent")
                    {
                        auto&       mesh     = source.GetComponent<MeshComponent>();
                        const auto& previous = e.GetComponent<MeshComponent>();
                        mesh.Visible         = previous.Visible;
                        mesh.PreviewMask     = previous.PreviewMask;
                        if (path == "MeshComponent.Mesh" && mesh.Mesh != previous.Mesh)
                            mesh.Materials.clear();
                    }
                    auto decodedRow = e ? Row(source) : Settings(*candidate);
                    if (target == "ScriptComponent.Entries.*.Fields" && next.empty())
                    {
                        auto entry = Field(decodedRow, path.substr(0, path.rfind('.')));
                        if (!entry["Fields"])
                            entry["Fields"] = Node(YAML::NodeType::Map);
                    }
                    auto actual = Value(Field(decodedRow, path), path);
                    // Structure elements may omit members with defaults. Verify every supplied
                    // member, including nested curve keys, without requiring redundant defaults.
                    auto complete = [&](auto&& self, J& input, const J& output, bool element) -> void {
                        if (input.is_array() && output.is_array() && input.size() == output.size())
                            for (size_t i = 0; i < input.size(); ++i)
                                self(self, input[i], output[i], true);
                        if (input.is_object() && output.is_object())
                            for (const auto& [key, v] : output.items())
                            {
                                if (input.contains(key))
                                    self(self, input[key], v, element);
                                else if (element)
                                    input[key] = v;
                            }
                    };
                    complete(complete, next, actual, pattern.size() >= 2 && pattern.substr(pattern.size() - 2) == ".*");
                    Require(Equivalent(actual, next), "Value would change to " + actual.dump());
                    if (e)
                    {
                        auto& commands = Lookup(top);
                        Require(commands.Has(source), "Decoder omitted " + top);
                        if (!codecs.empty())
                        {
                            auto& stored = source.GetComponent<ScriptComponent>().Entries.at(scriptIndex).Fields;
                            for (const auto& [key, initial] : codecs.items())
                            {
                                if (!fieldKey.empty() && key != fieldKey)
                                    continue;
                                auto it = stored.find(key);
                                if (it != stored.end() && J::parse(it->second) == initial)
                                {
                                    stored.erase(it);
                                    if (fieldKey.empty())
                                        actual.erase(key);
                                }
                            }
                        }
                        // A field replay cannot recover regenerated geometry, variant payloads,
                        // material slots or runtime state omitted from the authored representation.
                        const bool whole =
                            IsSortingLayer(path) || path == "SpriteRendererComponent.CastShadows" ||
                            path == "ShadowCaster2DComponent.Colliders" || path == "ShadowCaster2DComponent.Polygon" ||
                            path == "SpriteRendererComponent.ShadowOnly" ||
                            path == "SpriteRendererComponent.BothSides" || path == "AnimatorComponent.Controller" ||
                            top == "ScriptComponent" || top == "EditableMeshComponent" || top == "MeshComponent" ||
                            top == "MotionColliderComponent" || top == "PrefabInstanceComponent" ||
                            top == "IKComponent" || top == "MaterialParameterDriversComponent";
                        if (journal && op == "write" && !whole &&
                            ((old.is_primitive() && actual.is_primitive()) || Kind(pattern) == "vector" ||
                             Kind(pattern) == "colour"))
                        {
                            journal->emplace_back(SceneHistory::FieldChange {
                                [id = Id(e), path, value = old, expected = actual](Scene& current) mutable {
                                    J input = {{"entity", id}, {"path", path}};
                                    Require(Execute(current, "read", input).at("value") == expected, path + " changed");
                                    input["value"] = value;
                                    Execute(current, "write", input);
                                    std::swap(value, expected);
                                }});
                        }
                        else if (journal)
                            journal->push_back(commands.Remember(e));
                        // Inspector TRS edits leave the imported matrix and its original TRS intact.
                        // GetTransform then recomposes until the original values are restored.
                        if (top == "TransformComponent" && path.find(".Matrix") == std::string::npos && path != top)
                        {
                            const auto& decoded = source.GetComponent<TransformComponent>();
                            e.PatchComponent<TransformComponent>([&](auto& transform) {
                                transform.Position       = decoded.Position;
                                transform.Rotation       = decoded.Rotation;
                                transform.Scale          = decoded.Scale;
                                transform.RenderMobility = decoded.RenderMobility;
                                transform.RenderLayers   = decoded.RenderLayers;
                                transform.CastWhenHidden = decoded.CastWhenHidden;
                                transform.SortingLayer    = decoded.SortingLayer;
                                transform.SortingOrder    = decoded.SortingOrder;
                                transform.SortingGroup    = decoded.SortingGroup;
                                transform.SortByCentre    = decoded.SortByCentre;
                                transform.SortingOverride = decoded.SortingOverride;
                                transform.MaskInteraction = decoded.MaskInteraction;
                                transform.SortingAxis     = decoded.SortingAxis;
                            });
                        }
                        else if (path == "AnimatorComponent.Parameters" || pattern == "AnimatorComponent.Parameters.*")
                        {
                            const auto& values = source.GetComponent<AnimatorComponent>().Parameters;
                            e.PatchComponent<AnimatorComponent>(
                                [&](auto& animator) { ApplyAnimatorParameters(animator, values); });
                        }
                        else if (top == "PrefabInstanceComponent")
                        {
                            const auto& decoded = source.GetComponent<PrefabInstanceComponent>();
                            e.PatchComponent<PrefabInstanceComponent>([&](auto& prefab) {
                                prefab.Prefab = decoded.Prefab;
                                prefab.SceneryMobility = decoded.SceneryMobility;
                                prefab.SubmissionOrder = decoded.SubmissionOrder;
                                prefab.Overrides = decoded.Overrides;
                                prefab.LegacyPending = decoded.LegacyPending;
                            });
                        }
                        else
                            commands.Copy(e, source);
                    }
                    else if (top == "Environment")
                    {
                        if (journal)
                            journal->push_back([state   = scene.GetEnvironmentSettings(),
                                                enabled = scene.HasEnvironmentSettings()](Scene& current) mutable {
                                auto other = current.GetEnvironmentSettings();
                                bool had   = current.HasEnvironmentSettings();
                                if (enabled)
                                    current.SetEnvironmentSettings(state);
                                else
                                    current.ClearEnvironmentSettings();
                                state   = other;
                                enabled = had;
                            });
                        scene.SetEnvironmentSettings(candidate->GetEnvironmentSettings());
                    }
                    else if (top == "PostProcess")
                    {
                        if (journal)
                            journal->push_back([state = scene.GetPostProcessSettings()](Scene& current) mutable {
                                auto other = current.GetPostProcessSettings();
                                current.SetPostProcessSettings(state);
                                state = other;
                            });
                        scene.SetPostProcessSettings(candidate->GetPostProcessSettings());
                    }
                    else
                        Require(scene.SetMaterialParameterCollections(candidate->GetMaterialParameterCollections()),
                                "Invalid parameter collections");
                    return {{"old", old}, {"new", actual}};
                }
                catch (const std::exception& error)
                {
                    throw std::invalid_argument(path + " expects " + rule.value("type", std::string("object")) + " " +
                                                rule.value("comment", "") + ": " + error.what());
                }
            }
            Require(bool(e), "Missing entity");
            auto id      = Id(e);
            auto summary = [&](Entity item) {
                auto row = Row(item);
                if (op == "rename")
                    return Value(row["TagComponent"]["Tag"], "TagComponent.Tag");
                if (op == "active")
                    return J(scene.IsEntityActive(item));
                if (op == "move")
                    return J {{"parent", row["Parent"] ? J(row["Parent"].Scalar()) : J(nullptr)},
                              {"transform", Value(row["TransformComponent"], "TransformComponent")}};
                if (!component.empty())
                    return Value(row[component], component);
                return Value(row);
            };
            auto old = summary(e);
            if (op == "delete")
            {
                if (journal)
                {
                    Require(!e.HasComponent<PrefabOwnedComponent>(),
                            "Cannot delete a generated node through this operation");
                    journal->push_back(RememberBranch(scene, e, *touched, true));
                }
                scene.DestroyEntity(e);
                return {{"old", old}, {"new", nullptr}};
            }
            if (op == "duplicate")
            {
                auto copy = scene.DuplicateEntity(e);
                Require(bool(copy), "Duplicate failed");
                if (journal)
                    journal->push_back(RememberBranch(scene, copy, *touched, false));
                id  = Id(copy);
                old = nullptr;
            }
            else if (op == "move")
            {
                Require(!e.HasComponent<PrefabOwnedComponent>(), "The prefab sets this part's parent.");
                if (journal)
                {
                    if (auto parent = scene.GetParent(e))
                        touched->push_back(parent.GetUUID());
                    journal->push_back(RememberMove(scene, e));
                }
                Require(scene.SetParent(e, optional("parent"), optional("before"), a.value("keepWorld", true)),
                        "Invalid hierarchy move");
            }
            else if (op == "active")
            {
                if (journal)
                    journal->push_back(Component<ActiveComponent>().Remember(e));
                scene.SetEntityActive(e, a.at("value").get<bool>());
            }
            else if (op == "rename")
            {
                Require(!e.HasComponent<PrefabOwnedComponent>() ||
                            scene.GetPrefabInstanceRoot(e).GetComponent<PrefabInstanceComponent>().Authored,
                        "The prefab sets this name");
                Require(name.size() <= 4096 && name.find('\0') == std::string::npos, "Invalid name");
                if (journal)
                    journal->emplace_back(SceneHistory::FieldChange {
                        [id = e.GetUUID(), expected = name, value = e.GetComponent<TagComponent>().Tag](
                            Scene& current) mutable {
                            auto item = current.GetEntityByUUID(id);
                            Require(item && item.GetComponent<TagComponent>().Tag == expected, "Tag changed");
                            item.PatchComponent<TagComponent>([&](auto& tag) { tag.Tag = value; });
                            std::swap(value, expected);
                        }});
                e.PatchComponent<TagComponent>([&](TagComponent& tag) { tag.Tag = name; });
            }
            else if (op == "attach_script" || op == "add_sound")
            {
                auto& type = Lookup(component);
                if (journal)
                    journal->push_back(type.Remember(e));
                if (op == "attach_script")
                {
                    auto script = a.at("class").get<std::string>();
                    if (!ScriptEngine::EntityClassExists(script))
                        throw std::invalid_argument("Unknown script class " + script + ". Build scripts or choose from " +
                                                    J(ScriptEngine::GetEntityClasses()).dump());
                    if (!type.Has(e))
                        type.Add(e);
                    e.PatchComponent<ScriptComponent>([&](auto& scripts) {
                        scripts.Entries.emplace_back().ClassName = script;
                    });
                }
                else
                {
                    Require(!type.Has(e), "Entity already has a sound");
                    auto clip = AssetID::FromString(a.at("clip").get<std::string>());
                    Require(clip.IsValid(), "Choose an audio clip asset ID");
                    type.Add(e);
                    e.PatchComponent<AudioSourceComponent>([&](auto& sound) {
                        sound.Clip = clip;
                        sound.Kind = AudioSourceKind::Clip;
                    });
                }
            }
            else if (op == "add" || op == "remove" || op == "reset")
            {
                auto& type = Lookup(component);
                if (op == "add" && component == "GeometryCacheComponent")
                    Require(e.HasComponent<MeshComponent>(), "GeometryCacheComponent requires MeshComponent");
                Require(Types().count(component) != 0 || (op == "reset" && component == "TransformComponent"),
                        "Required component " + component);
                Require(op != "reset" || type.Reset, "Inspector does not offer reset for " + component);
                if (e.HasComponent<PrefabOwnedComponent>() &&
                    !scene.GetPrefabInstanceRoot(e).GetComponent<PrefabInstanceComponent>().Authored)
                {
                    Require(op != "remove" || (component != "MeshComponent" && component != "PrefabInstanceComponent"),
                            "Cannot remove generated prefab data");
                    Require(component != "PrefabInstanceComponent" &&
                                (op != "add" || (component != "MeshComponent" && component != "EditableMeshComponent")),
                            "The prefab sets this part's model and mesh");
                }
                if (op == "add" && component == "AnimatorComponent" && type.Has(e) &&
                    e.HasComponent<PrefabInstanceComponent>() &&
                    e.GetComponent<PrefabInstanceComponent>().IsGeneratedAnimator(e.GetComponent<AnimatorComponent>()))
                {
                    e.GetComponent<PrefabInstanceComponent>().GeneratedAnimatorSkeleton = {};
                    return {{"old", old}, {"new", summary(e)}, {"id", id}};
                }
                Require(type.Has(e) == (op != "add"), "Component already present or missing: " + component);
                if (journal)
                    journal->push_back(type.Remember(e));
                if (op == "reset")
                    type.Reset(e);
                else if (op == "remove")
                    type.Remove(e);
                else if (!PhysicsEditing::AddPrimitiveCollider(scene, e, type.Type))
                    type.Add(e);
            }
            else
                throw std::invalid_argument("Unsupported step " + op);
            return {{"old", old}, {"new", summary(scene.GetEntityByUUID(UUID(std::stoull(id))))}, {"id", id}};
        }
    } // namespace

    std::optional<AssetError> SavePrefabDocument(Scene&                       scene,
                                                 EditorAssetImportService&    imports,
                                                 const std::filesystem::path& file,
                                                 const std::string&           disk,
                                                 const std::string&           text)
    {
        AssetDocuments documents;
        documents.Imports = &imports;
        PrefabWrites writes;
        try
        {
            const bool restoring = !std::filesystem::exists(file);
            PublishPrefab(scene,
                          writes,
                          documents,
                          imports.LogicalSourcePath(file),
                          restoring ? std::nullopt : std::optional<std::string>(disk),
                          text,
                          restoring);
            return {};
        }
        catch (const std::exception& error)
        {
            try
            {
                // A deleted document may still have its original asset ID. Leave that
                // sidecar in place if publishing the restored source failed.
                if (!writes.empty() && !writes.front().second.Before)
                {
                    if (Contents(file) != text)
                        throw std::runtime_error("File changed during rollback: " + file.u8string());
                    std::filesystem::remove(file);
                }
                else
                    RollbackPrefabs(scene, documents, writes);
            }
            catch (const std::exception& rollback)
            {
                return AssetError {AssetErrorCode::IoError,
                                   std::string(error.what()) + ". Rollback: " + rollback.what()};
            }
            return AssetError {AssetErrorCode::InvalidData, error.what()};
        }
    }

    bool SceneOperations::EntityReference(const std::string& path)
    {
        auto field = path;
        for (auto pos = field.find('['); pos != std::string::npos; pos = field.find('['))
        {
            auto end = field.find(']', pos);
            if (end == std::string::npos)
                break;
            field.replace(pos, end - pos + 1, ".*");
        }
        return Kind(Pattern(field)) == "entity";
    }
    SceneOperations::Json SceneOperations::ToJson(const YAML::Node& node, const std::string& path)
    {
        return Value(node, path);
    }
    std::string SceneOperations::UnpackReason(Scene& scene, Entity root, bool complete)
    {
        if (!root || !root.HasComponent<PrefabInstanceComponent>() || root.HasComponent<PrefabOwnedComponent>())
            return "Select the outer instance to unpack it.";
        auto check = [&](auto&& self, Entity item) -> std::string {
            if (item.HasComponent<PrefabInstanceComponent>())
            {
                const auto& link = item.GetComponent<PrefabInstanceComponent>();
                const auto& name = item.GetComponent<TagComponent>().Tag;
                if (!link.Expanded || link.Missing)
                    return "Restore " + name + " before unpacking.";
                if (!link.Authored && link.Source && link.Source->GetMeshData().Skeleton.IsValid())
                    return name + " needs the model skeleton for animation.";
            }
            if (complete)
                for (auto child : scene.GetChildren(item))
                    if (auto reason = self(self, child); !reason.empty())
                        return reason;
            return {};
        };
        return check(check, root);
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

    const SceneOperations::Json& SceneOperations::Catalog()
    {
        static const J catalog = [] {
            J entries = J::parse(std::string(R"ops([
{"name":"timeline_tracks","description":"List script and fade tracks in an asset-relative .timeline file and optionally sample at seconds.","access":"read","schema":{"type":"object","properties":{"asset":{"type":"string"},"seconds":{"type":"number"}},"required":["asset"],"additionalProperties":false}},
{"name":"timeline_script_set","description":"Set a script property track with Binding, Path, FieldType, optional InstanceID and Keys. To remove, supply remove with Binding, Path and optional InstanceID.","access":"edit","schema":{"type":"object","properties":{"asset":{"type":"string"},"revision":{"type":"string"},"track":{"type":"object"},"remove":{"type":"object"}},"required":["asset","revision"],"additionalProperties":false}},
{"name":"timeline_fade_set","description":"Set the fade track with Color and Keys or pass remove=true.","access":"edit","schema":{"type":"object","properties":{"asset":{"type":"string"},"revision":{"type":"string"},"track":{"type":"object"},"remove":{"type":"boolean"}},"required":["asset","revision"],"additionalProperties":false}},
{"name":"frame_stats","description":"Game update CPU and available viewport GPU statistics over recent game seconds, up to 1800 frames.","access":"read","schema":{"type":"object","properties":{"seconds":{"type":"number"}},"required":[],"additionalProperties":false}},
{"name":"log_read","description":"Read up to 200 log entries after since. Continue at position.","access":"read","schema":{"type":"object","properties":{"since":{"type":"integer"},"level":{"type":"string"},"source":{"type":"string"},"text":{"type":"string"},"limit":{"type":"integer"}},"required":[],"additionalProperties":false}},
{"name":"capture","description":"Capture game camera as PNG with size WIDTHxHEIGHT, out path and up to eight times. Use picture to capture before enlargement. Set strictRayMaterials to reject ray tracing fallbacks. Set fileOnly to omit embedded PNG data. Editor panels use panel only.","access":"read","schema":{"type":"object","properties":{"panel":{"type":"string"},"fileOnly":{"type":"boolean"},"picture":{"type":"boolean"},"strictRayMaterials":{"type":"boolean"},"size":{"type":"string"},"out":{"type":"string"},"times":{"type":"array"}},"required":[],"additionalProperties":false}},
{"name":"ui_stack","description":"Push a screen by entity UUID or pop the top screen during Play.","access":"run","schema":{"type":"object","properties":{"action":{"type":"string","enum":["push","pop"]},"entity":{"type":"string"}},"required":["action"],"additionalProperties":false}},
{"name":"input","description":"Queue events at relative game seconds. Use key, button, pointer, wheel, padButton, axis or action with optional mapping file, value, at and hold.","access":"run","schema":{"type":"object","properties":{"events":{"type":"array"}},"required":["events"],"additionalProperties":false}},
{"name":"wait","description":"Step until a field compares true, exists changes, scene loads or seconds pass","access":"run","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"compare":{"type":"string"},"value":{},"exists":{"type":"boolean"},"scene":{"type":"string"},"log":{"type":"string"},"since":{"type":"integer"},"seconds":{"type":"number"},"timeout":{"type":"number"}},"required":[],"additionalProperties":false}},
{"name":"watch","description":"Sample 1 to 16 entity and path pairs every interval seconds","access":"run","schema":{"type":"object","properties":{"values":{"type":"array"},"seconds":{"type":"number"},"interval":{"type":"number"}},"required":["values","seconds"],"additionalProperties":false}},
)ops") + R"ops(
{"name":"strings_new","description":"Create a .kstrings table with entries keyed by text key then language.","access":"edit","schema":{"type":"object","properties":{"name":{"type":"string"},"locales":{"type":"array"},"defaultLocale":{"type":"string"},"entries":{"type":"object"}},"required":["name"],"additionalProperties":false}},
{"name":"strings_get","description":"Read a .kstrings table.","access":"read","schema":{"type":"object","properties":{"file":{"type":"string"}},"required":["file"],"additionalProperties":false}},
{"name":"strings_set","description":"Merge entries by key and language. A null translation removes that language, a null key value removes the key. Set replaceEntries to true to replace all entries.","access":"edit","schema":{"type":"object","properties":{"file":{"type":"string"},"locales":{"type":"array"},"defaultLocale":{"type":"string"},"entries":{"type":"object"},"replaceEntries":{"type":"boolean"}},"required":["file"],"additionalProperties":false}},
{"name":"strings_check","description":"Validate a .kstrings table.","access":"read","schema":{"type":"object","properties":{"file":{"type":"string"}},"required":["file"],"additionalProperties":false}},
{"name":"strings_missing","description":"List missing translations in a .kstrings table.","access":"read","schema":{"type":"object","properties":{"file":{"type":"string"}},"required":["file"],"additionalProperties":false}},
{"name":"ui_validate","description":"Check text keys and rich text in a .kui file and nested widgets.","access":"read","schema":{"type":"object","properties":{"asset":{"type":"string"},"locale":{"type":"string"}},"required":["asset"],"additionalProperties":false}},
{"name":"ui_animations","description":"List animations, keys and triggers in an asset-relative .kui file.","access":"read","schema":{"type":"object","properties":{"asset":{"type":"string"},"file":{"type":"string"}},"required":[],"additionalProperties":false}},
{"name":"ui_animation_sample","description":"Sample a named animation in seconds. Returns four lanes per keyed channel.","access":"read","schema":{"type":"object","properties":{"asset":{"type":"string"},"file":{"type":"string"},"name":{"type":"string"},"seconds":{"type":"number"}},"required":["name","seconds"],"additionalProperties":false}},
{"name":"ui_animation_set","description":"Create or replace one animation using source fields Name, Length, FrameRate, Tracks. Or remove by name. Assign onOpen, onClose and states [{widgetID,state,animation}]. Empty names clear triggers.","access":"edit","schema":{"type":"object","properties":{"asset":{"type":"string"},"file":{"type":"string"},"revision":{"type":"string"},"animation":{"type":"object"},"remove":{"type":"string"},"onOpen":{"type":"string"},"onClose":{"type":"string"},"states":{"type":"array"}},"required":[],"additionalProperties":false}},
)ops" + R"ops(
{"name":"ui_visual_get","description":"Read the five states, sources and material parameters of a widget by slash path in an asset-relative .kui file.","access":"read","schema":{"type":"object","properties":{"file":{"type":"string"},"widget":{"type":"string"}},"required":["file","widget"],"additionalProperties":false}},
{"name":"ui_visual_set","description":"Edit material, style, itemStyle, tooltipStyle or blurRadius. Null removes an override. Empty material disables it. Only material takes state Normal, Hovered, Pressed, Selected or Disabled.","access":"edit","schema":{"type":"object","properties":{"file":{"type":"string"},"widget":{"type":"string"},"state":{"type":"string"},"material":{},"style":{},"itemStyle":{},"tooltipStyle":{},"blurRadius":{}},"required":["file","widget"],"additionalProperties":false}},
{"name":"ui_new","description":"Create a .kui source file. Each widget needs name, type and center-relative rect [x,y,width,height] at 1920x1080. Types include Panel, Image, Text, UIInstance (ui asset ID), Button, Toggle, Slider, ScrollView, InputField, BackgroundBlur, ListView, Dropdown, ProgressBar and Tabs. Optional items, itemTemplate, itemCount, selectedIndex, rowHeight, tooltip, tooltipKey, tabTitle, tabKey, headerHeight, fillColor, direction, min, max, value, children, text, texture, material, style, itemStyle, tooltipStyle, states (each with material) and blurRadius. Use assets_import on the returned file then write UIScreenComponent.UI with the imported ID.","access":"edit","schema":{"type":"object","properties":{"name":{"type":"string"},"widgets":{"type":"array"}},"required":["name","widgets"],"additionalProperties":false}},
{"name":"script_new","description":"Create a script from the project template","access":"edit","schema":{"type":"object","properties":{"name":{"type":"string"}},"required":["name"],"additionalProperties":false}},
{"name":"test_run","description":"Run static [GameTest] Task methods in isolated Play sessions. Filter by name substring. Limit in frames.","access":"run","schema":{"type":"object","properties":{"filter":{"type":"string"},"limit":{"type":"integer"},"list":{"type":"boolean"},"exact":{"type":"boolean"}},"required":[],"additionalProperties":false}},
{"name":"script_build","description":"Compile and load project scripts","access":"run","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"play_start","description":"Start a game session. Optional layout selects a bus asset for offline Play. Missing ui means no screen or focus and keyboard/mouse input.","access":"run","schema":{"type":"object","properties":{"layout":{"type":"string"}},"required":[],"additionalProperties":false}},
{"name":"play_stop","description":"stop game session","access":"run","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"play_pause","description":"Pause the game session. Missing ui means no screen or focus and keyboard/mouse input. Omitted errors and warning or error counts mean none.","access":"run","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"play_resume","description":"resume game session","access":"run","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"play_step","description":"Advance 1 to 600 fixed frames and pause","access":"run","schema":{"type":"object","properties":{"frames":{"type":"integer"}},"required":[],"additionalProperties":false}},
{"name":"play_mix","description":"Mix the next 1 to 600 frames into a new project-relative WAV and pause. Report peak, RMS, integrated LUFS per bus and voice occlusion.","access":"run","schema":{"type":"object","properties":{"frames":{"type":"integer"},"out":{"type":"string"}},"required":["frames","out"],"additionalProperties":false}},
{"name":"play_state","description":"Report game session state. Missing ui means no screen or focus and keyboard/mouse input. Omitted errors and warning or error counts mean none.","access":"read","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
)ops" + R"ops(
{"name":"search","description":"Find operations","access":"read","schema":{"type":"object","properties":{"query":{"type":"string"}},"required":[],"additionalProperties":false}},
{"name":"describe","description":"Show one operation","access":"read","schema":{"type":"object","properties":{"name":{"type":"string"}},"required":["name"],"additionalProperties":false}},
{"name":"new","description":"Start an empty scene","access":"edit","schema":{"type":"object","properties":{"scene":{"type":"string"}},"required":["scene"],"additionalProperties":false}},
{"name":"open","description":"Load or select a scene","access":"read","schema":{"type":"object","properties":{"scene":{"type":"string"}},"required":["scene"],"additionalProperties":false}},
{"name":"export_plan","description":"Build reached sources and list game content, sizes, warnings and errors","access":"edit","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"list","description":"List documents and unsaved state","access":"read","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"close","description":"Close current scene","access":"read","schema":{"type":"object","properties":{"discard":{"type":"boolean"}},"required":[],"additionalProperties":false}},
{"name":"save","description":"Persist current scene","access":"edit","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"save_as","description":"Save to an unused path","access":"edit","schema":{"type":"object","properties":{"scene":{"type":"string"}},"required":["scene"],"additionalProperties":false}},
{"name":"revert","description":"Reload from disk","access":"edit","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"undo","description":"Undo last step","access":"edit","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"redo","description":"Redo last undone step","access":"edit","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"history","description":"List steps. Page undo and redo independently.","access":"read","schema":{"type":"object","properties":{"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":[],"additionalProperties":false}},
{"name":"find","description":"Match entity or component names by substring, exact path, component and position bounds. Page with offset and limit.","access":"read","schema":{"type":"object","properties":{"name":{"type":"string"},"path":{"type":"string"},"component":{"type":"string"},"lower":{"type":"array"},"upper":{"type":"array"},"tag":{"type":"string"},"asset":{"type":"string"},"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":[],"additionalProperties":false}},
{"name":"read","description":"Read entity or scene fields. Page direct children.","access":"read","schema":{"type":"object","properties":{"component":{"type":"string"},"entity":{"type":"string"},"path":{"type":"string"},"depth":{"type":"integer"},"paths":{"type":"array","items":{"type":"string"}},"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":[],"additionalProperties":false}},
{"name":"components","description":"List addable components and creation presets","access":"read","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"fields","description":"Describe component defaults, scene settings or a built script class","access":"read","schema":{"type":"object","properties":{"component":{"type":"string"},"kind":{"type":"string"},"script":{"type":"string"}},"required":[],"additionalProperties":false}},
{"name":"create","description":"Create empty entity or preset","access":"edit","schema":{"type":"object","properties":{"name":{"type":"string"},"kind":{"type":"string"},"parent":{"type":"string"}},"required":["name"],"additionalProperties":false}},
{"name":"delete","description":"Delete subtree","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"}},"required":["entity"],"additionalProperties":false}},
{"name":"duplicate","description":"Duplicate subtree","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"}},"required":["entity"],"additionalProperties":false}},
{"name":"move","description":"Reparent or reorder","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"parent":{"type":"string"},"before":{"type":"string"},"keepWorld":{"type":"boolean"}},"required":["entity"],"additionalProperties":false}},
{"name":"active","description":"Set active state","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"value":{"type":"boolean"}},"required":["entity","value"],"additionalProperties":false}},
{"name":"rename","description":"Change tag","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"name":{"type":"string"}},"required":["entity","name"],"additionalProperties":false}},
{"name":"attach_script","description":"Attach a built script class","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"class":{"type":"string"}},"required":["entity","class"],"additionalProperties":false}},
{"name":"add_sound","description":"Add a sound with an audio clip asset ID","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"clip":{"type":"string"}},"required":["entity","clip"],"additionalProperties":false}},
{"name":"add","description":"Add component","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"component":{"type":"string"}},"required":["entity","component"],"additionalProperties":false}},
{"name":"remove","description":"Remove component","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"component":{"type":"string"}},"required":["entity","component"],"additionalProperties":false}},
{"name":"reset","description":"Restore component defaults","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"component":{"type":"string"}},"required":["entity","component"],"additionalProperties":false}},
{"name":"write","description":"Set dotted field or indexed element","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"value":{}},"required":["path","value"],"additionalProperties":false}},
{"name":"insert","description":"Insert list element or map entry","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"index":{},"value":{}},"required":["path","index","value"],"additionalProperties":false}},
{"name":"erase","description":"Erase list element or map entry","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"index":{}},"required":["path","index"],"additionalProperties":false}},
{"name":"reorder","description":"Move list element","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"index":{},"to":{"type":"integer"}},"required":["path","index","to"],"additionalProperties":false}},
{"name":"batch","description":"Atomic edits with optional as alias referenced as $alias","access":"edit","schema":{"type":"object","properties":{"steps":{"type":"array"},"summary":{"type":"boolean"}},"required":["steps"],"additionalProperties":false}},
{"name":"place","description":"Instantiate prefab by asset id or unambiguous source name","access":"edit","schema":{"type":"object","properties":{"asset":{"type":"string"},"parent":{"type":"string"}},"required":["asset"],"additionalProperties":false}},
)ops" + R"ops(
{"name":"prefab_create","description":"Save an object as a new .prefab and link it in place","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"nested":{"type":"boolean"},"replace":{"type":"boolean"}},"required":["entity","path"],"additionalProperties":false}},
{"name":"prefab_unpack","description":"Keep the objects and remove the prefab link","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"complete":{"type":"boolean"}},"required":["entity"],"additionalProperties":false}},
{"name":"prefab_apply","description":"Save instance changes to the prefab. Choose a field path, scope object or scope all.","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"field":{"type":"string"},"scope":{"type":"string"},"key":{"type":"string"},"target":{"type":"string"},"addition":{"type":"string"}},"required":["entity"],"additionalProperties":false}},
{"name":"prefab_revert","description":"Discard instance changes. Choose a field path, scope object or scope all.","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"field":{"type":"string"},"scope":{"type":"string"},"key":{"type":"string"}},"required":["entity"],"additionalProperties":false}},
{"name":"overrides","description":"List prefab overrides","access":"read","schema":{"type":"object","properties":{"entity":{"type":"string"}},"required":["entity"],"additionalProperties":false}},
{"name":"revert_override","description":"Revert a prefab node","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"key":{"type":"string"},"field":{"type":"string"}},"required":["entity","key"],"additionalProperties":false}},
{"name":"asset","description":"Resolve a unique product by ID, path or name. A write or insert can use a value object containing only asset for this lookup.","access":"read","schema":{"type":"object","properties":{"type":{"type":"string"},"asset":{"type":"string"}},"required":["asset"],"additionalProperties":false}},
{"name":"assets","description":"Search project products by name and type. Page with offset and limit.","access":"read","schema":{"type":"object","properties":{"name":{"type":"string"},"type":{"type":"string"},"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":[],"additionalProperties":false}},
{"name":"uses","description":"Find product references in open documents and saved project scenes. Page with offset and limit.","access":"read","schema":{"type":"object","properties":{"asset":{"type":"string"},"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":["asset"],"additionalProperties":false}},
{"name":"text","description":"Read UTF-8 source asset. Page by Unicode character.","access":"read","schema":{"type":"object","properties":{"asset":{"type":"string"},"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":["asset"],"additionalProperties":false}}
])ops");
            AssetDocuments::ExtendCatalog(entries);
#ifdef _WIN32
            for (const auto name : {"export", "export_run"})
            {
                auto schema = J::parse(
                    R"({"type":"object","properties":{"out":{"type":"string"},"configuration":{"type":"string","enum":["Development","Release"]},"scripts":{"type":"string","enum":["CoreCLR","NativeAot"]},"name":{"type":"string"},"startup":{"type":"string"},"version":{"type":"string"},"icon":{"type":"string"},"no-encryption":{"type":"boolean"}},"required":["out"],"additionalProperties":false})");
                bool launch = std::string_view(name) == "export_run";
                if (launch)
                {
                    schema["properties"]["frames"] = {{"type", "integer"},
                                                      {"description", "Run offscreen for this many frames."}};
                    schema["properties"]["status"] = {
                        {"type", "string"},
                        {"description", "Check the first frame of this build ID without exporting again."}};
                }
                entries.push_back(
                    {{"name", name},
                     {"description",
                      launch ? "Export and launch the new game. Pass out and status to check its first frame." :
                               "Export a Windows game from saved files."},
                     {"access", "all"},
                     {"schema", schema}});
            }
#endif
            entries.push_back(J::parse(
                R"({"name":"cs_run","description":"Run a C# method body with AgentContext context. Return a value. Timeout ends the request but cannot stop code.","access":"all","schema":{"type":"object","properties":{"code":{"type":"string"},"timeoutMs":{"type":"integer","minimum":1,"default":10000}},"required":["code"],"additionalProperties":false}})"));
            entries.push_back(J::parse(
                R"({"name":"guide","description":"Find topics and examples. Omit topic to list all.","access":"read","schema":{"type":"object","properties":{"topic":{"type":"string"},"query":{"type":"string"},"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":[],"additionalProperties":false}})"));
            return entries;
        }();
        return catalog;
    }
#ifdef _WIN32
    ExportRequest SceneOperations::ExportOptions(const fs::path&    file,
                                                 const std::string& operation,
                                                 const Json&        args,
                                                 OperationAccess    access)
    {
        Check(operation, args, access);
        for (const auto& [key, value] : args.items())
        {
            if (value.is_string() &&
                (value == "" || value.get_ref<const std::string&>().find('\0') != std::string::npos))
                throw std::invalid_argument("Invalid " + key);
        }
        ExportRequest request;
        request.File    = file;
        request.Output  = fs::u8path(args.at("out").get<std::string>());
        request.Launch  = operation == "export_run";
        request.Options = args;
        if (args.contains("frames") && args.at("frames") == 0)
            throw std::invalid_argument("Choose a positive frame count");
        if (args.contains("status") && args.size() != 2)
            throw std::invalid_argument("Use only out and status to check a launch");
        if (args.contains("configuration"))
        {
            const auto& value = args.at("configuration");
            if (value != "Development" && value != "Release")
                throw std::invalid_argument("Choose Development or Release");
            request.Development = value == "Development";
        }
        if (args.contains("scripts"))
        {
            const auto& value = args.at("scripts");
            if (value != "CoreCLR" && value != "NativeAot")
                throw std::invalid_argument("Choose CoreCLR or NativeAot");
            request.Scripts = value == "CoreCLR" ? ScriptBackend::CoreCLR : ScriptBackend::NativeAot;
        }
        request.Player = ExportService::PlayerProgram();
        return request;
    }
    void SceneOperations::PrepareExportScripts()
    {
        if (!ScriptEngine::IsInitialized() && fs::is_regular_file(Root / "Scripts/GameScripts.csproj"))
        {
            OwnScripts = ScriptEngine::Init(ScriptInitOptions::Editor());
            Require(OwnScripts, "Cannot start script inspection: " + ScriptEngine::GetLastError());
        }
    }
    ExportEditorState SceneOperations::ExportState() const
    {
        bool dirty = AssetEdits.HasUnsavedChanges();
        for (const auto& entry : Documents)
            dirty |= entry.second.Dirty();
        return {Play.IsActive(), false, false, dirty};
    }
#endif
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

    void AssetDocuments::CheckArguments(const std::string& op, const Json& args)
    {
        Check(op, args, OperationAccess::Edit);
    }

    SceneOperations::SceneOperations(fs::path root, OperationAccess level) : Root(fs::canonical(root)), Level(level) {}
    SceneOperations::~SceneOperations()
    {
        if (Play.IsActive())
            Play.Stop(*Documents.at(Selected).Current);
        if (OwnScripts)
            ScriptEngine::ShutDown();
    }

    namespace
    {
        const std::array<std::string, 5> VisualStates {"Normal", "Hovered", "Pressed", "Selected", "Disabled"};

        template<class T>
        T CheckedUI(std::variant<T, AssetError> value)
        {
            if (auto error = std::get_if<AssetError>(&value))
                throw std::invalid_argument(error->Message);
            return std::get<T>(std::move(value));
        }

        const char* LookProperty(const std::string& key)
        {
            if (key == "itemStyle")
                return "ItemStyle";
            if (key == "tooltipStyle")
                return "TooltipStyle";
            return key == "style" ? "Style" : key == "material" ? "Material" : "BlurRadius";
        }

        void SetLook(UIWidget& widget, const J& fields, const std::string& state)
        {
            Require(state.empty() || std::find(VisualStates.begin(), VisualStates.end(), state) != VisualStates.end(),
                    "Unknown visual state " + state);
            auto& props = widget.Properties;
            for (const std::string key : {"material", "style", "itemStyle", "tooltipStyle", "blurRadius"})
            {
                if (!fields.contains(key))
                    continue;
                const auto& value = fields.at(key);
                Require(state.empty() || key == "material", "Only material can be set for a state");
                const char* property = LookProperty(key);
                if (key == "itemStyle")
                    Require(UIHasItems(widget.Type), "Item style requires a List View, Dropdown or Tabs");
                if (key == "blurRadius")
                {
                    Require(widget.Type == UIWidgetType::BackgroundBlur, "Only Background Blur has a radius");
                    Require(value.is_null() || (value.is_number_integer() && value >= 0 && value <= 32),
                            "Blur radius must be a whole number from 0 to 32");
                }
                else
                {
                    Require(value.is_null() || value.is_string(), key + " must be an asset ID or null");
                    if (key == "material")
                        Require(widget.Type != UIWidgetType::Text && widget.Type != UIWidgetType::UIInstance,
                                "This widget cannot use a material");
                }
                if (value.is_null())
                {
                    if (state.empty())
                        props.remove(property);
                    else if (const YAML::Node states = std::as_const(props)["States"];
                             states && states[state] && props["States"][state].remove(property))
                    {
                        if (!props["States"][state].size())
                            props["States"].remove(state);
                        if (!props["States"].size())
                            props.remove("States");
                    }
                }
                else
                {
                    auto block = state.empty() ? props : props["States"][state];
                    if (value.is_string())
                        block[property] = value.get<std::string>();
                    else
                        block[property] = value.get<int>();
                }
            }
        }

        UIWidget NewWidget(const J& item, uint64_t& next, size_t depth)
        {
            Require(depth <= 128 && item.is_object(), "Invalid widget or too many levels");
            static const std::set<std::string> keys {
                "type",      "name",         "rect",          "text",         "children",   "ui",
                "material",  "style",        "itemStyle",     "tooltipStyle", "states",     "textKey",
                "richText",  "icons",        "stringTable",   "blurRadius",   "items",      "itemTemplate",
                "itemCount", "rowHeight",    "selectedIndex", "tooltip",      "tooltipKey", "tabTitle",
                "tabKey",    "headerHeight", "fillColor",     "min",          "max",        "value",
                "direction", "texture"};
            for (const auto& entry : item.items())
                Require(keys.count(entry.key()), "Unknown widget field " + entry.key());
            UIWidget widget;
            widget.ID        = next++;
            widget.Name = item.at("name").get<std::string>();
            const auto type  = item.at("type").get<std::string>();
            int        index = 0;
            while (index <= int(UIWidgetType::Tabs) && type != UITypeName(UIWidgetType(index)))
                ++index;
            Require(index <= int(UIWidgetType::Tabs), "Unknown widget type " + type);
            widget.Type = UIWidgetType(index);
            for (std::string field : {"items", "itemTemplate", "itemCount", "rowHeight", "selectedIndex", "tooltip",
                                      "tooltipKey", "tabTitle", "tabKey", "headerHeight", "fillColor", "min", "max", "value", "direction"})
                if (item.contains(field))
                {
                    auto value = YAML::Load(item.at(field).dump());
                    if (field == "items" && value.IsSequence())
                        for (YAML::Node option : value)
                            if (option.IsMap())
                                for (const auto& [input, property] :
                                     {std::pair {"text", "Text"}, std::pair {"textKey", "TextKey"}})
                                    if (std::as_const(option)[input])
                                    {
                                        option[property] = YAML::Clone(option[input]);
                                        option.remove(input);
                                    }
                    field.front()            = char(std::toupper(field.front()));
                    widget.Properties[field] = value;
                }
            Require(item.at("rect").is_array() && item.at("rect").size() == 4, "Give x, y, width and height");
            const auto rect = item.at("rect").get<std::array<float, 4>>();
            Require(rect[2] > 0 && rect[3] > 0, "Choose a positive widget size");
            widget.Rect.AnchorsMin = widget.Rect.AnchorsMax = glm::vec2(.5f);
            widget.Rect.Position = {rect[0], rect[1]};
            widget.Rect.Size = {rect[2], rect[3]};
            if (item.contains("ui"))
            {
                Require(type == "UIInstance", "Only UIInstance takes a UI asset");
                widget.Properties["UI"] = item.at("ui").get<std::string>();
            }
            if (item.contains("texture"))
                widget.Properties["Texture"] = item.at("texture").get<std::string>();
            if (type == "Button")
            {
                widget.Properties["Color"] = UIEncode(glm::vec4(.08f, .16f, .3f, 1.f));
                auto& caption              = widget.Children.emplace_back();
                caption.ID                 = next++;
                caption.Type = UIWidgetType::Text;
                caption.Name = "Caption";
                caption.Rect.AnchorsMin = caption.Rect.AnchorsMax = glm::vec2(.5f);
                caption.Rect.Size = widget.Rect.Size;
                caption.Properties["HorizontalAlignment"]         = "Center";
                caption.Properties["VerticalAlignment"]           = "Center";
                caption.Properties["Size"]                        = 32;
                caption.Properties["Text"]                        = item.value("text", "");
            }
            else if (item.contains("text"))
            {
                Require(type == "Text" || type == "InputField", "Use a Text child for a caption");
                widget.Properties["Text"] = item.at("text").get<std::string>();
            }
            if (item.contains("stringTable"))
                widget.Properties["StringTable"] = item.at("stringTable").get<std::string>();
            if (item.contains("textKey"))
                widget.Properties["TextKey"] = item.at("textKey").get<std::string>();
            if (item.contains("richText"))
                widget.Properties["RichText"] = item.at("richText").get<bool>();
            if (item.contains("icons"))
            {
                Require(item.at("icons").is_object(), "Icons must be a map");
                for (const auto& entry : item.at("icons").items())
                    widget.Properties["Icons"][entry.key()] = entry.value().get<std::string>();
            }
            SetLook(widget, item, {});
            if (item.contains("states"))
            {
                Require(item.at("states").is_object(), "Expected a map of states");
                for (const auto& [state, fields] : item.at("states").items())
                {
                    Require(!state.empty() && fields.is_object() && fields.size() == 1 && fields.contains("material"),
                            "Each state takes a material");
                    SetLook(widget, fields, state);
                }
            }
            if (item.contains("children"))
            {
                const auto& children = item.at("children");
                Require(children.is_array(), "Expected a list of children");
                Require(widget.Type != UIWidgetType::BackgroundBlur || children.size() <= 1, BlurChildError);
                for (const auto& child : children)
                    widget.Children.push_back(NewWidget(child, next, depth + 1));
            }
            return widget;
        }

        template<class T>
        Ref<const T> UIProduct(AssetManager* assets, AssetID id)
        {
            Require(assets != nullptr, "Cannot check asset " + id.ToString());
            return CheckedUI(assets->Load<T>(id));
        }

        struct LookProducts
        {
            AssetManager*                         Assets;
            std::map<AssetID, Ref<const UIStyle>> Styles;
            std::map<AssetID, J>                  Parameters;

            void Validate(const std::map<AssetID, AssetType>& refs)
            {
                for (const auto& [id, type] : refs)
                {
                    if (type == AssetType::UIStyle && !Styles.count(id))
                    {
                        auto style = UIProduct<UIStyle>(Assets, id);
                        Styles.emplace(id, style);
                        Validate(UIStyleDependencies(style->Source));
                    }
                    else if (type == AssetType::Material && !Parameters.count(id))
                    {
                        auto        material = UIProduct<MaterialDataAsset>(Assets, id);
                        const auto& data     = material->GetData();
                        auto        program  = UIProduct<ShaderDataAsset>(Assets, data.Shader);
                        const auto& shader   = program->GetData();
                        Require(shader.Domain == ShaderDomain::UI && data.Bindings,
                                "Choose a UI material " + id.ToString());
                        CheckedUI(PackMaterialUniforms(
                            data, shader.Reflection, *data.Bindings, 64 * 1024 * 1024, shader.Domain));
                        for (const auto& texture : data.Textures)
                            UIProduct<TextureAsset>(Assets, texture.Texture);
                        J                     params = J::array();
                        std::set<std::string> names;
                        for (const auto& stage : shader.Reflection)
                            for (const auto& binding : stage.Bindings)
                                if (binding.Set == 1)
                                    for (const auto& member : binding.Members)
                                        if (names.insert(member.Name).second)
                                            params.push_back({{"name", member.Name}, {"width", member.Components}});
                        Parameters.emplace(id, std::move(params));
                    }
                    else if (type == AssetType::Texture)
                    {
                        Require(Assets != nullptr, "Cannot check picture " + id.ToString());
                        auto record = Assets->GetRegistry()->Find(id, Assets->GetTarget());
                        if (record && record->Metadata.Type == AssetType::Sprite)
                            UIProduct<SpriteAsset>(Assets, id);
                        else
                            UIProduct<TextureAsset>(Assets, id);
                    }
                    else if (type == AssetType::Font)
                        UIProduct<FontAsset>(Assets, id);
                    else if (type == AssetType::StringTable)
                        UIProduct<StringTableAsset>(Assets, id);
                    else if (type == AssetType::UI)
                        UIProduct<UIAsset>(Assets, id);
                }
            }
        };

        J LookValue(const YAML::Node& value)
        {
            if (!value || value.IsNull())
                return nullptr;
            if (value.IsSequence())
            {
                J items = J::array();
                for (const YAML::Node child : value)
                    items.push_back(LookValue(child));
                return items;
            }
            if (value.Scalar() == "true" || value.Scalar() == "false")
                return value.as<bool>();
            const auto number = value.as<double>(NAN);
            if (std::isfinite(number))
                return number;
            return value.Scalar();
        }

        J DescribeLook(const UIWidget& widget, const UIWidget* control, const LookProducts& products)
        {
            const auto defaults = ProjectUIStyles();
            const auto ownStyle = AssetID::FromString(UIProperty<std::string>(widget, "Style", ""));
            const bool inherited =
                control && widget.Type == UIWidgetType::Text && !ownStyle.IsValid() &&
                (defaults->Widgets.count(control->Type) || !UIProperty<std::string>(*control, "Style", "").empty());
            const auto& owner    = inherited ? *control : widget;
            const auto  styleID  = AssetID::FromString(UIProperty<std::string>(owner, "Style", ""));
            const auto  project  = defaults->Widgets.find(owner.Type);
            const auto  style    = products.Styles.count(styleID) ? products.Styles.at(styleID).get() : nullptr;
            const auto  fallback = project == defaults->Widgets.end() || !products.Styles.count(project->second) ?
                                       nullptr :
                                       products.Styles.at(project->second).get();
            const auto& props    = widget.Properties;
            J           result   = {{"type", UITypeName(widget.Type)},
                                    {"material", LookValue(props["Material"])},
                                    {"style", LookValue(props["Style"])},
                                    {"tooltipStyle", LookValue(props["TooltipStyle"])}};
            if (UIHasItems(widget.Type))
                result["itemStyle"] = LookValue(props["ItemStyle"]);
            if (widget.Type == UIWidgetType::BackgroundBlur)
            {
                result["blurRadius"]       = UIProperty<int>(widget, "BlurRadius", 8);
                result["blurRadiusOrigin"] = props["BlurRadius"] ? "Widget" : "Engine";
            }
            auto authored = YAML::Clone(props);
            if (widget.Type == UIWidgetType::Text && props["Color"] && !props["TextColor"])
                authored["TextColor"] = YAML::Clone(props["Color"]);
            static const J engine = {{"Material", ""},
                                     {"Texture", ""},
                                     {"Font", ""},
                                     {"DrawMode", "Simple"},
                                     {"PreserveAspect", false},
                                     {"CornerMode", "Fixed"},
                                     {"Size", 16},
                                     {"LineSpacing", 1},
                                     {"HorizontalAlignment", "Left"},
                                     {"VerticalAlignment", "Top"},
                                     {"ShadowOffset", {0, 0}},
                                     {"Color", {1, 1, 1, 1}},
                                     {"BorderColor", {1, 1, 1, 1}},
                                     {"TextColor", {1, 1, 1, 1}},
                                     {"OutlineColor", {0, 0, 0, 1}},
                                     {"ShadowColor", {0, 0, 0, 0}},
                                     {"BackgroundColor", {0, 0, 0, 0}},
                                     {"UVRect", {0, 0, 1, 1}},
                                     {"CornerRadius", {0, 0, 0, 0}},
                                     {"Padding", {0, 0, 0, 0}},
                                     {"Borders", {0, 0, 0, 0}}};
            for (const auto& state : VisualStates)
            {
                auto&            row    = result["states"][state];
                const YAML::Node states = props["States"];
                row["material"]         = states && states[state] ? LookValue(states[state]["Material"]) : J(nullptr);
                for (const auto& key : UIStyleKeys())
                {
                    const bool         useStyle  = !inherited || UITextKey(key);
                    const auto         resolved  = ResolveUIValue(authored,
                                                         state,
                                                         key,
                                                         useStyle ? style : nullptr,
                                                         useStyle ? fallback : nullptr,
                                                         YAML::Node(),
                                                         inherited && useStyle);
                    static const char* origins[] = {
                        "WidgetState", "StyleState", "Widget", "Style", "Project", "Engine"};
                    auto& entry = row["resolved"][key];
                    entry       = {{"origin", origins[int(resolved.Origin)]}, {"value", LookValue(resolved.Value)}};
                    if (resolved.Origin == UIOrigin::Engine)
                        entry["value"] = engine.value(key, J(0));
                    if (key == "Material")
                    {
                        const auto id     = AssetID::FromString(resolved.Value.as<std::string>(""));
                        row["parameters"] = products.Parameters.count(id) ? products.Parameters.at(id) : J::array();
                    }
                }
            }
            return result;
        }

        void CheckAnimationMaterials(const UIData& data, const std::string& name, AssetManager* assets)
        {
            LookProducts products {assets, {}, {}};
            for (const auto& clip : data.Animations)
            {
                if (clip.Name != name)
                    continue;
                std::map<uint64_t, const UIWidget*> widgets;
                auto index = [&](auto&& self, const std::vector<UIWidget>& nodes) -> void {
                    for (const auto& widget : nodes)
                    {
                        widgets.emplace(widget.ID, &widget);
                        self(self, widget.Children);
                    }
                };
                for (const auto& track : clip.Tracks)
                {
                    if (track.Property.compare(0, 9, "Material.") != 0)
                        continue;
                    if (widgets.empty())
                        index(index, data.Widgets);
                    const auto& widget   = *widgets.at(track.WidgetID);
                    const auto  style    = AssetID::FromString(UIProperty<std::string>(widget, "Style", ""));
                    auto        defaults = ProjectUIStyles();
                    if (style.IsValid())
                        products.Validate({{style, AssetType::UIStyle}});
                    if (defaults->Widgets.count(widget.Type))
                        products.Validate({{defaults->Widgets.at(widget.Type), AssetType::UIStyle}});
                    const auto fallback = defaults->Widgets.count(widget.Type) ?
                                              products.Styles.at(defaults->Widgets.at(widget.Type)).get() :
                                              nullptr;
                    bool found = false;
                    for (const auto& state : VisualStates)
                    {
                        auto resolved = ResolveUIValue(widget.Properties,
                                                       state,
                                                       "Material",
                                                       style.IsValid() ? products.Styles.at(style).get() : nullptr,
                                                       fallback,
                                                       YAML::Node(),
                                                       false);
                        auto id       = AssetID::FromString(resolved.Value.as<std::string>(""));
                        if (!id.IsValid())
                            continue;
                        products.Validate({{id, AssetType::Material}});
                        for (const auto& parameter : products.Parameters.at(id))
                            if (parameter.at("name") == track.Property.substr(9) &&
                                ValidateTimelineCurve(track.Curve, clip.Length, parameter.at("width").get<unsigned>()))
                                found = true;
                    }
                    Require(found, "No matching material parameter " + track.Property + " on " + widget.Name);
                }
            }
        }

        J AnimationFile(const fs::path&                                       file,
                        const std::string&                                    op,
                        const J&                                              args,
                        UIData&                                               data,
                        std::string                                           revision,
                        const std::function<std::string(const std::string&)>& save,
                        AssetManager*                                         assets)
        {
            const bool  edit     = op == "ui_animation_set";
            bool        changed  = false;
            if (edit)
            {
                Require(!args.contains("revision") || revision == args.at("revision"),
                        "UI file changed. Read it again.");
                Require(args.contains("animation") || args.contains("remove") || args.contains("onOpen") ||
                            args.contains("onClose") || args.contains("states"),
                        "Choose an animation or a trigger");
                Require(!args.contains("animation") || !args.contains("remove"), "Choose one animation operation");
                Require((fs::status(file).permissions() & (fs::perms::owner_write | fs::perms::group_write |
                                                           fs::perms::others_write)) != fs::perms::none,
                        "UI file is read-only");
                auto before = DumpUISource(data);
                auto node   = YAML::Load(before);
                if (args.contains("animation") || args.contains("remove"))
                {
                    const bool remove = args.contains("remove");
                    const auto name = (remove ? args.at("remove") : args.at("animation").at("Name")).get<std::string>();
                    auto&      clips = data.Animations;
                    auto       it =
                        std::find_if(clips.begin(), clips.end(), [&](const auto& clip) { return clip.Name == name; });
                    if (remove)
                    {
                        Require(it != clips.end(), "Unknown animation " + name);
                        node["Animations"].remove(size_t(it - clips.begin()));
                    }
                    else if (it != clips.end())
                        node["Animations"][size_t(it - clips.begin())] = Encode(args.at("animation"));
                    else
                        node["Animations"].push_back(Encode(args.at("animation")));
                }
                for (const std::string key : {"onOpen", "onClose"})
                    if (args.contains(key))
                        node[key == "onOpen" ? "OnOpen" : "OnClose"] = args.at(key).get<std::string>();
                if (args.contains("states"))
                    for (const auto& assignment : args.at("states"))
                    {
                        const auto& field  = assignment.at("widgetID");
                        const auto  text   = field.is_string() ? field.get<std::string>() : field.dump();
                        uint64_t    id     = 0;
                        auto        parsed = std::from_chars(text.data(), text.data() + text.size(), id);
                        Require(parsed.ec == std::errc {} && parsed.ptr == text.data() + text.size(),
                                "Invalid widget ID");
                        const auto state = assignment.at("state").get<std::string>();
                        const auto name  = assignment.at("animation").get<std::string>();
                        Require(std::find(VisualStates.begin(), VisualStates.end(), state) != VisualStates.end(),
                                "Unknown widget state");
                        auto apply = [&](auto&& self, YAML::Node widgets) -> bool {
                            for (YAML::Node widget : widgets)
                            {
                                if (widget["ID"].as<uint64_t>() == id)
                                {
                                    auto block = widget["Properties"]["States"][state];
                                    if (name.empty())
                                        block.remove("Animation");
                                    else
                                        block["Animation"] = name;
                                    return true;
                                }
                                if (widget["Children"] && self(self, widget["Children"]))
                                    return true;
                            }
                            return false;
                        };
                        Require(apply(apply, node["Widgets"]), "Unknown widget ID " + std::to_string(id));
                    }
                const auto yaml = YAML::Dump(node);
                data = CheckedUI(ParseUISource(reinterpret_cast<const std::byte*>(yaml.data()), yaml.size()));
                if (args.contains("animation"))
                    CheckAnimationMaterials(data, args.at("animation").at("Name").get<std::string>(), assets);
                const auto source = CheckedUI(SerializeUISource(data));
                changed           = source != before;
                if (changed)
                    revision = save(source);
            }
            J result = {{"file", file.generic_u8string()}, {"changed", changed}, {"revision", revision}};
            if (op == "ui_animation_sample")
            {
                const auto   name    = args.at("name").get<std::string>();
                const double seconds = args.at("seconds").get<double>();
                Require(std::isfinite(seconds), "Choose a finite time");
                auto& values = result["values"] = J::array();
                for (const auto& clip : data.Animations)
                    if (clip.Name == name)
                    {
                        for (const auto& track : clip.Tracks)
                            if (!track.Curve.Keys.empty())
                            {
                                auto value = track.Curve.Sample(seconds);
                                if (track.Property == "Opacity")
                                    value.x = std::clamp(value.x, 0.f, 1.f);
                                if (track.Property == "Rect.Size")
                                    value = glm::max(value, glm::vec4(0));
                                values.push_back({{"widgetID", std::to_string(track.WidgetID)},
                                                  {"property", track.Property},
                                                  {"value", {value.x, value.y, value.z, value.w}}});
                            }
                        return result;
                    }
                throw std::invalid_argument("Unknown UI animation " + name);
            }
            result["onOpen"]  = data.OnOpen;
            result["onClose"] = data.OnClose;
            auto& states = result["states"] = J::array();
            auto  visit                     = [&](auto&& self, const std::vector<UIWidget>& nodes) -> void {
                for (const auto& w : nodes)
                {
                    if (const YAML::Node blocks = w.Properties["States"])
                        for (const auto& entry : blocks)
                            if (const YAML::Node value = entry.second["Animation"])
                                states.push_back({{"widgetID", std::to_string(w.ID)},
                                                  {"state", entry.first.Scalar()},
                                                  {"animation", value.Scalar()}});
                    self(self, w.Children);
                }
            };
            visit(visit, data.Widgets);
            auto& clips = result["animations"] = J::array();
            for (const auto& clip : data.Animations)
            {
                J tracks = J::array();
                for (const auto& track : clip.Tracks)
                {
                    J keys = J::array();
                    for (const YAML::Node key : EncodeTimelineCurve(track.Curve))
                    {
                        J fields = J::object();
                        for (const auto& field : key)
                            fields[field.first.Scalar()] = LookValue(field.second);
                        keys.push_back(std::move(fields));
                    }
                    tracks.push_back({{"WidgetID", std::to_string(track.WidgetID)},
                                      {"Property", track.Property},
                                      {"Keys", std::move(keys)}});
                }
                clips.push_back({{"Name", clip.Name},
                                 {"Length", clip.Length},
                                 {"FrameRate", clip.FrameRate},
                                 {"Tracks", std::move(tracks)}});
            }
            return result;
        }
    } // namespace

    static J CheckScreen(const UIData& data, AssetManager* assets, const J& args)
    {
        UIInstance expanded(CreateRef<UIAsset>(data), [assets](AssetID id) { return UIProduct<UIAsset>(assets, id); });
        CheckedUI(expanded.Refresh());
        J      errors = J::array(), missing = J::array(), dependencies = J::array();
        size_t count = 0;
        std::map<AssetID, Ref<const StringTableAsset>> tables;
        std::map<AssetID, Ref<const UIAsset>>          sources;
        for (const auto& [id, type] : UIDependencies(data, [&](AssetID child) {
                 auto& asset = sources[child];
                 if (!asset)
                     asset = UIProduct<UIAsset>(assets, child);
                 return &asset->GetData();
             }))
            dependencies.push_back(id.ToString());
        auto visit = [&](auto&& self, const std::vector<UIRuntimeWidget>& nodes, AssetID parent) -> void {
            for (const auto& node : nodes)
            {
                ++count;
                auto id = AssetID::FromString(UIProperty<std::string>(node.Data, "StringTable", ""));
                if (!id.IsValid())
                    id = parent;
                auto checkKey = [&](const std::string& key, const std::string& fallback) {
                    if (key.empty() || (!id.IsValid() && !fallback.empty()))
                        return;
                    if (id.IsValid() && !tables.count(id))
                        tables[id] = UIProduct<StringTableAsset>(assets, id);
                    if (!tables[id] || !tables[id]->Data.Entries.count(key))
                    {
                        missing.push_back(key);
                        errors.push_back(node.Path + ": unknown key " + key);
                    }
                };
                checkKey(UIProperty<std::string>(node.Data, "TooltipKey", ""),
                         UIProperty<std::string>(node.Data, "Tooltip", ""));
                checkKey(UIProperty<std::string>(node.Data, "TabKey", ""),
                         UIProperty<std::string>(node.Data, "TabTitle", ""));
                if (const YAML::Node items = node.Data.Properties["Items"])
                    for (const YAML::Node item : items)
                        if (item.IsMap())
                            checkKey(item["TextKey"].as<std::string>(""), item["Text"].as<std::string>(""));
                if (node.Data.Type == UIWidgetType::Text)
                {
                    auto key   = UIProperty<std::string>(node.Data, "TextKey", "");
                    bool rich  = UIProperty<bool>(node.Data, "RichText", false);
                    auto check = [&](const std::string& value, const std::string& field) {
                        if (rich && !ParseRichText(value))
                            errors.push_back(node.Path + " " + field + ": invalid markup");
                    };
                    check(UIProperty<std::string>(node.Data, "Text", ""), "Text");
                    if (!key.empty())
                    {
                        if (id.IsValid() && !tables.count(id))
                            tables[id] = UIProduct<StringTableAsset>(assets, id);
                        auto table = tables[id];
                        if (!table || !table->Data.Entries.count(key))
                        {
                            missing.push_back(key);
                            errors.push_back(node.Path + " TextKey: unknown key " + key);
                        }
                        else if (args.contains("locale"))
                            check(table->Data.Lookup(key, args.at("locale").get<std::string>())->second, key);
                        else
                            for (const auto& [tag, value] : table->Data.Entries.at(key))
                                check(value, key + " " + tag);
                    }
                }
                self(self, node.Children, id);
            }
        };
        visit(visit, expanded.Widgets(), {});
        return {{"valid", errors.empty()},
                {"errors", errors},
                {"warnings", J::array()},
                {"dependencies", dependencies},
                {"widgetCount", count},
                {"missingKeys", missing},
                {"changed", false}};
    }

    J SourceEditing::CheckUIFile(const Access&      access,
                                 Kind               kind,
                                 const std::string& current,
                                 const std::string& snapshot,
                                 const J&           args,
                                 bool               validate)
    {
        if (kind == Kind::Strings)
        {
            J missing = J::array();
            if (validate)
            {
                auto table =
                    CheckedUI(ParseStringTable(reinterpret_cast<const std::byte*>(snapshot.data()), snapshot.size()));
                for (const auto& [key, row] : table.Entries)
                    for (const auto& tag : table.Locales)
                        if (!row.count(tag))
                            missing.push_back({{"key", key}, {"locale", tag}});
            }
            return {{"valid", true}, {"missing", missing}};
        }
        auto*        assets = access.Tools.Assets ? access.Tools.Assets() : nullptr;
        LookProducts products {assets, {}, {}};
        if (kind == Kind::UIStyle)
        {
            products.Validate(UIStyleDependencies(YAML::Load(snapshot)));
            return {{"valid", true}};
        }
        auto parse = [](const std::string& text) {
            return CheckedUI(ParseUISource(reinterpret_cast<const std::byte*>(text.data()), text.size()));
        };
        auto                                  data = parse(snapshot);
        auto                                  old  = UIDependencies(current.empty() ? UIData {} : parse(current));
        std::map<AssetID, Ref<const UIAsset>> screens;
        auto                                  load = [&](AssetID id) -> Ref<const UIAsset> {
            auto& child = screens[id];
            if (!child && validate)
                child = UIProduct<UIAsset>(assets, id);
            if (!child)
            {
                auto asset     = CreateRef<UIAsset>(parse(access.Source(id, "UI")));
                asset->assetID = id;
                child          = asset;
            }
            return child;
        };
        for (const auto& [id, type] : UIDependencies(data, [&](AssetID id) { return &load(id)->GetData(); }))
        {
            if (type == AssetType::UI)
                load(id);
            else if (validate)
                products.Validate({{id, type}});
            else if (!old.count(id) || old.at(id) != type)
            {
                if (type == AssetType::UIStyle || type == AssetType::StringTable)
                {
                    const auto text = access.Source(id, AssetTypeName(type));
                    Get(type == AssetType::UIStyle ? Kind::UIStyle : Kind::Strings).Snapshot(text);
                }
                else
                    products.Validate({{id, type}});
            }
        }
        if (!screens.empty())
        {
            UIInstance expanded(CreateRef<UIAsset>(data), load);
            CheckedUI(expanded.Refresh());
            auto visit = [&](auto&& self, const std::vector<UIRuntimeWidget>& nodes, bool row) -> void {
                for (const auto& node : nodes)
                {
                    if (node.List)
                    {
                        Require(!row, "An item template cannot contain another List View: " + node.Path);
                        auto id = AssetID::FromString(UIProperty<std::string>(node.Data, "ItemTemplate", ""));
                        if (id.IsValid())
                        {
                            UIInstance item(load(id), load);
                            CheckedUI(item.Refresh());
                            self(self, item.Widgets(), true);
                        }
                    }
                    self(self, node.Children, row);
                }
            };
            visit(visit, expanded.Widgets(), false);
        }
        for (const auto& clip : data.Animations)
            CheckAnimationMaterials(data, clip.Name, assets);
        if (validate)
            return CheckScreen(data, assets, args);
        return {{"valid", true}};
    }

    bool SceneOperations::IsUIFile(const std::string& op)
    {
        return op.rfind("strings_", 0) == 0 || op == "ui_validate" || op == "ui_new" || op == "ui_visual_get" ||
               op == "ui_visual_set" || op == "ui_animations" || op == "ui_animation_sample" ||
               op == "ui_animation_set";
    }

    J SceneOperations::UIFile(const fs::path&                             directory,
                              const std::string&                          op,
                              const J&                                    args,
                              AssetManager*                               assets,
                              const std::function<bool(const fs::path&)>& dirty,
                              AssetDocuments*                             shared)
    {
        Check(op, args, OperationAccess::Edit);
        Require(!directory.empty(), "Open a project first");
        auto newFile = [&](const std::string& extension) {
            const auto name = args.at("name").get<std::string>();
            Require(!name.empty() && name.find_first_of("/\\:") == name.npos && name.find('\0') == name.npos,
                    "Choose a file name without a folder");
            return fs::canonical(directory) / fs::u8path(name + extension);
        };
        AssetDocuments localDocuments;
        localDocuments.Assets = [assets] { return assets; };
        auto& documents       = shared ? *shared : localDocuments;
        auto  relativeName    = [&](const fs::path& file) {
            return file.lexically_relative(fs::canonical(directory)).generic_u8string();
        };
        J    read;
        auto load = [&](const fs::path& file) {
            read = documents.Call(directory, nullptr, "read", {{"asset", relativeName(file)}}, false);
            return read.at("value").dump();
        };
        auto save = [&](const fs::path& file, const std::string& text) {
            auto path  = relativeName(file);
            auto value = SourceEditing::UIFields(text);
            if (read.is_null())
                return documents.Call(directory,
                                      nullptr,
                                      "create",
                                      {{"kind", file.extension().string().substr(1)}, {"path", path}, {"value", value}},
                                      false);
            Require(!read.at("dirty").get<bool>(), "Save or revert the UI draft first");
            J step = {{"op", "write"},
                      {"asset", path},
                      {"path", "source"},
                      {"value", value},
                      {"revision", read.at("revision")}};
            return documents.Call(directory, nullptr, "batch", {{"steps", J::array({step})}, {"save", true}}, false);
        };
        if (op.rfind("strings_", 0) == 0)
        {
            bool        createTable = op == "strings_new";
            StringTable table {"en", {"en"}, {}};
            fs::path    path;
            if (createTable)
            {
                path = newFile(".kstrings");
            }
            else
            {
                auto name     = args.at("file").get<std::string>();
                auto relative = fs::u8path(name);
                Require(!relative.has_root_path() && relative.extension() == ".kstrings" &&
                            name.find('\0') == name.npos && name.find(':') == name.npos &&
                            std::find(relative.begin(), relative.end(), "..") == relative.end(),
                        "Choose an asset-relative .kstrings file");
                auto root  = fs::canonical(directory);
                path       = fs::canonical(root / relative);
                auto local = path.lexically_relative(root);
                Require(!local.empty() && *local.begin() != ".." && path.extension() == ".kstrings" &&
                            fs::is_regular_file(path),
                        "Choose a string table inside the asset folder");
                Require(!dirty || !dirty(path), "Save or revert unsaved changes first");
                auto text = load(path);
                table     = CheckedUI(ParseStringTable(reinterpret_cast<const std::byte*>(text.data()), text.size()));
            }
            const bool write = createTable || op == "strings_set";
            if (write)
            {
                table.DefaultLocale = args.value("defaultLocale", table.DefaultLocale);
                if (createTable)
                    table.Locales = {table.DefaultLocale};
                table.Locales = args.value("locales", table.Locales);
                if (args.value("replaceEntries", false))
                    table.Entries.clear();
                if (args.contains("entries"))
                {
                    Require(args.at("entries").is_object(), "Entries must be a key map");
                    for (const auto& [key, row] : args.at("entries").items())
                    {
                        if (row.is_null())
                            table.Entries.erase(key);
                        else
                        {
                            Require(row.is_object(), "Expected translations for " + key);
                            auto& translations = table.Entries[key];
                            for (const auto& [language, value] : row.items())
                                if (value.is_null())
                                    translations.erase(language);
                                else
                                    translations[language] = value.get<std::string>();
                            if (translations.empty())
                                table.Entries.erase(key);
                        }
                    }
                }
                auto text = CheckedUI(SerializeStringTable(table));
                table     = CheckedUI(ParseStringTable(reinterpret_cast<const std::byte*>(text.data()), text.size()));
                save(path, text);
            }
            J result = {{"file", path.generic_u8string()},
                        {"source_path", path.lexically_relative(fs::canonical(directory)).generic_u8string()},
                        {"changed", write},
                        {"valid", true},
                        {"locales", table.Locales},
                        {"defaultLocale", table.DefaultLocale}};
            if (op == "strings_get")
                result["entries"] = table.Entries;
            if (op == "strings_missing" || op == "strings_check")
            {
                result["missing"] =
                    documents.Call(directory, nullptr, "validate", {{"asset", relativeName(path)}}, false)
                        .at("missing");
            }
            return result;
        }
        const bool      create = op == "ui_new";
        const bool      edit   = op == "ui_visual_set";
        UIData          data;
        fs::path        file;
        UIWidget*       selected = nullptr;
        const UIWidget* control  = nullptr;
        bool                         changed  = false;
        std::map<AssetID, AssetType> introduced;
        if (create)
        {
            file           = newFile(".kui");
            data.ScaleMode = UIScaleMode::ScaleWithScreenSize;
            uint64_t next  = 1;
            for (const auto& item : args.at("widgets"))
                data.Widgets.push_back(NewWidget(item, next, 1));
            save(file, DumpUISource(data));
            return {{"file", file.generic_u8string()}, {"changed", true}};
        }
        else
        {
            const bool animations = op == "ui_animations" || op == "ui_animation_sample" || op == "ui_animation_set";
            Require(args.contains("file") != args.contains("asset"), "Choose a UI file");
            const auto path     = args.at(args.contains("file") ? "file" : "asset").get<std::string>();
            const auto relative = fs::u8path(path);
            Require(!relative.has_root_path() && relative.extension() == ".kui" && path.find('\0') == path.npos &&
                        path.find(':') == path.npos &&
                        std::find(relative.begin(), relative.end(), "..") == relative.end(),
                    "Choose a .kui file relative to the asset folder");
            const auto root  = fs::canonical(directory);
            file             = fs::canonical(root / relative);
            const auto local = file.lexically_relative(root);
            Require(!local.empty() && *local.begin() != ".." && file.extension() == ".kui" && fs::is_regular_file(file),
                    "Choose a UI file inside the asset folder");
            Require(!dirty || !dirty(file), "Save or revert unsaved changes to " + path + " first");
            if (op == "ui_validate")
                return documents.Call(directory, nullptr, "validate", args, false);
            auto text = load(file);
            data      = CheckedUI(ParseUISource(reinterpret_cast<const std::byte*>(text.data()), text.size()));
            if (animations)
                return AnimationFile(
                    file,
                    op,
                    args,
                    data,
                    read.at("revision").get<std::string>(),
                    [&](const std::string& source) { return save(file, source).at("revision").get<std::string>(); },
                    assets);
            const auto widgetPath = args.at("widget").get<std::string>();
            auto*      nodes      = &data.Widgets;
            size_t     start      = 0;
            for (;;)
            {
                const auto slash = widgetPath.find('/', start);
                const auto part  = widgetPath.substr(start, slash - start);
                auto it = std::find_if(nodes->begin(), nodes->end(), [&](const UIWidget& w) { return w.Name == part; });
                Require(it != nodes->end(),
                        "Widget not found " + widgetPath + ". Use the full slash path from the root widget");
                selected = &*it;
                if (slash == widgetPath.npos)
                    break;
                if (selected->Type == UIWidgetType::UIInstance)
                    control = nullptr;
                else if (UIInteractive(selected->Type) && selected->Type != UIWidgetType::ScrollView)
                    control = selected;
                nodes = &selected->Children;
                start = slash + 1;
            }
            if (edit)
            {
                Require((fs::status(file).permissions() & (fs::perms::owner_write | fs::perms::group_write |
                                                           fs::perms::others_write)) != fs::perms::none,
                        "UI file is read-only");
                Require(args.contains("itemStyle") || args.contains("tooltipStyle") || args.contains("style") ||
                            args.contains("blurRadius") || args.contains("material"),
                        "Choose at least one look value");
                const auto before = YAML::Dump(selected->Properties);
                const auto state  = args.value("state", "");
                Require(!args.contains("state") || !state.empty(), "Choose a visual state");
                J                look  = args;
                const YAML::Node props = selected->Properties;
                for (const std::string key : {"style", "itemStyle", "tooltipStyle", "material"})
                {
                    if (!args.contains(key) || !args.at(key).is_string())
                        continue;
                    auto value = args.at(key).get<std::string>();
                    if (!value.empty() && value != AssetID().ToString() && !AssetID::FromString(value).IsValid() &&
                        documents.Rows)
                    {
                        value =
                            SourceEditing::Reference(documents.Rows(), value, key == "material" ? "Material" : "UIStyle")
                                .at("id")
                                .get<std::string>();
                        look[key] = value;
                    }
                    const auto       id    = AssetID::FromString(value);
                    const YAML::Node block = state.empty()   ? props :
                                             props["States"] ? props["States"][state] :
                                                               YAML::Node();
                    if (id.IsValid() && (!block || block[LookProperty(key)].as<std::string>("") != value))
                        introduced[id] = key == "material" ? AssetType::Material : AssetType::UIStyle;
                }
                SetLook(*selected, look, state);
                changed = before != YAML::Dump(selected->Properties);
            }
        }
        const auto   source = CheckedUI(SerializeUISource(data));
        LookProducts products {assets, {}, {}};
        const auto   dependencies = UIDependencies(data);
        products.Validate(introduced);
        J missing = J::object();
        for (const auto& ref : dependencies)
            try
            {
                products.Validate({ref});
            }
            catch (const std::exception& error)
            {
                missing[ref.first.ToString()] = error.what();
            }
        J result = DescribeLook(*selected, control, products);
        if (!missing.empty())
            result["missingAssets"] = std::move(missing);
        result["file"]    = file.generic_u8string();
        result["changed"] = changed;
        result["id"]      = selected->ID;
        if (changed)
            save(file, source);
        return result;
    }

    J SceneOperations::NewScript(const fs::path& project, const J& args)
    {
        Check("script_new", args, OperationAccess::Edit);
        const auto name = args.at("name").get<std::string>();
        ScriptTools::Names names;
        if (fs::exists(project))
            for (const auto& entry : ScriptTools::Sources(project))
                names.push_back(entry.Name);
        std::string qualified;
        auto error = ScriptTools::Create(project, KansFileSystem::GetScriptAssemblyPath().parent_path(),
                                         {}, project.parent_path(), name, names, qualified);
        Require(error.empty(), error);
        return {{"project", project.generic_u8string()}, {"class", qualified},
                {"file", (project.parent_path() / fs::u8path(name + ".cs")).generic_u8string()}};
    }

    J SceneOperations::Stats(const ScenePlaySession& play, const J& args)
    {
        Check("frame_stats", args, OperationAccess::Read);
        float period = args.value("seconds", 1.f);
        Require(period > 0 && period <= 30, "Choose a period above 0 and up to 30 seconds");
        Require(!play.Samples().empty(), "No Play frames. Call play_start first");
        struct Metric
        {
            double Sum = 0, Worst = 0;
            unsigned Count = 0;
            void Add(double value)
            {
                ++Count;
                Sum += value;
                if (value > Worst)
                    Worst = value;
            }
            J Report() const
            {
                if (!Count)
                    return nullptr;
                return {{"average", Sum / Count}, {"worst", Worst}, {"samples", Count}};
            }
        };
        Metric cpu, gpu, draws, memory;
        std::map<std::string, double> passes;
        for (const auto& frame : play.Samples())
        {
            if (frame.Time <= play.GetPlayTime() - period)
                continue;
            cpu.Add(frame.UpdateMs);
            if (frame.GpuMs)
                gpu.Add(*frame.GpuMs);
            if (frame.Draws)
                draws.Add(double(*frame.Draws));
            if (frame.DeviceBytes)
                memory.Add(double(*frame.DeviceBytes));
            for (const auto& pass : frame.Passes)
                if (pass.second > passes[pass.first])
                    passes[pass.first] = pass.second;
        }
        std::vector<std::pair<double, std::string>> ranked;
        for (const auto& pair : passes)
            ranked.emplace_back(pair.second, pair.first);
        std::sort(ranked.rbegin(), ranked.rend());
        if (ranked.size() > 5)
            ranked.resize(5);
        return {{"updateCpuMs", cpu.Report()}, {"gpuMs", gpu.Report()}, {"drawCalls", draws.Report()},
                {"deviceBytes", memory.Report()}, {"worstPassMs", ranked}};
    }

    J SceneOperations::LogRead(const J& args)
    {
        Check("log_read", args, OperationAccess::Read);
        const auto limit = args.value("limit", 50u);
        Require(limit >= 1 && limit <= 200, "limit must be 1 to 200");
        auto position = args.value("since", uint64_t(0));
        auto level = args.value("level", ""), source = args.value("source", ""), text = args.value("text", "");
        auto entries = Log::Since(position);
        bool dropped = !entries.empty() && entries.front().Position > position + 1;
        J rows = J::array();
        size_t bytes = 0;
        for (const auto& item : entries)
        {
            if ((!level.empty() && level != item.LevelName) || (!source.empty() && source != item.Source) ||
                item.Text.find(text) == std::string::npos)
            {
                position = item.Position;
                continue;
            }
            if (!rows.empty() && rows.back()["text"] == item.Text && rows.back()["level"] == item.LevelName &&
                rows.back()["source"] == item.Source)
                rows.back()["count"] = rows.back()["count"].get<unsigned>() + 1;
            else
            {
                if (rows.size() >= limit || bytes >= 65536)
                    break;
                bytes += item.Text.size();
                J row = {{"level", item.LevelName}, {"source", item.Source}, {"text", item.Text}, {"count", 1}};
                auto suffix = item.Text.find(".cs:line ");
                if (suffix != std::string::npos)
                {
                    auto start = item.Text.rfind(" in ", suffix);
                    if (start != std::string::npos)
                        row["file"] = item.Text.substr(start + 4, suffix - start - 1);
                    int line = 0;
                    auto first = item.Text.data() + suffix + 9;
                    if (std::from_chars(first, item.Text.data() + item.Text.size(), line).ec == std::errc {})
                        row["line"] = line;
                }
                rows.push_back(std::move(row));
            }
            position = item.Position;
        }
        return {{"entries", std::move(rows)}, {"position", position}, {"dropped", dropped}};
    }

    J SceneOperations::WithLog(J result, uint64_t& position)
    {
        unsigned errors = 0, warnings = 0;
        result["since"] = position;
        for (const auto& item : Log::Since(position))
        {
            const bool exception = item.Text.rfind("Script exception entity=", 0) == 0;
            errors += exception || item.LevelName == "error" || item.LevelName == "critical";
            if (exception && (result.contains("active") || result.contains("updateError")) &&
                result.value("updateError", "") == "")
                result["updateError"] = item.Text;
            warnings += item.LevelName == "warning";
            position = item.Position;
        }
        if (errors || !result.contains("active"))
            result["newErrors"] = errors;
        if (warnings || !result.contains("active"))
            result["newWarnings"] = warnings;
        return result;
    }

    J SceneOperations::BuildReport(const ScriptBuild::Result& build, bool loaded, const std::string& error, Scene* scene)
    {
        J rows = J::array();
        unsigned warnings = 0;
        for (const auto& d : build.Diagnostics)
        {
            warnings += d.Severity == "warning";
            if (auto logger = Log::GetCoreLogger())
                logger->log(d.Severity == "warning" ? spdlog::level::warn : spdlog::level::err,
                            "{}:{}:{} {} {}", d.File.generic_u8string(), d.Line, d.Column, d.Code, d.Message);
            rows.push_back({{"file", d.File.generic_u8string()}, {"line", d.Line}, {"column", d.Column},
                            {"level", d.Severity}, {"code", d.Code}, {"message", d.Message}});
        }
        J result = {{"compiled", build.Success}, {"reloaded", loaded}, {"diagnostics", std::move(rows)},
                    {"warnings", warnings}, {"errors", build.ErrorCount}, {"lostFields", J::array()}};
        if (loaded && scene)
        {
            auto visit = [&](auto&& self, Entity entity) -> void {
                if (entity.HasComponent<ScriptComponent>())
                    for (const auto& entry : entity.GetComponent<ScriptComponent>().Entries)
                    {
                        if (entry.Fields.empty())
                            continue;
                        auto stored = J(entry.Fields).dump();
                        auto fields = J::parse(ScriptEngine::Fields(0, entry.InstanceID, entry.ClassName, stored.c_str()),
                                               nullptr, false);
                        for (const auto& pair : entry.Fields)
                        {
                            bool restored = false;
                            if (fields.is_array())
                                for (const auto& field : fields)
                                {
                                    auto& aliases = field.at("aliases");
                                    if (field.at("name") == pair.first ||
                                        std::find(aliases.begin(), aliases.end(), pair.first) != aliases.end())
                                        restored = field.value("restored", true);
                                }
                            if (!restored)
                                result["lostFields"].push_back({{"entity", Id(entity)}, {"class", entry.ClassName},
                                                               {"field", pair.first}});
                        }
                    }
                for (auto child : scene->GetChildren(entity))
                    self(self, child);
            };
            for (auto entity : scene->GetRootEntities())
                visit(visit, entity);
        }
        if (!error.empty())
            result["reason"] = error;
        else if (!build.Success && build.Diagnostics.empty())
            result["reason"] = build.Output.substr(0, 2048);
        return result;
    }

    J SceneOperations::PlayState(const ScenePlaySession& play, const std::string& scene)
    {
        J ui = {{"device", "KeyboardMouse"}, {"focus", nullptr}, {"stack", J::array()}, {"modal", false}};
        if (auto current = play.ActiveScene())
        {
            const auto& context = current->UI();
            if (context.Device() == UIInputDevice::Gamepad)
                ui["device"] = "Gamepad";
            ui["modal"] = context.Modal();
            for (auto& entry : context.Stack())
                ui["stack"].push_back(std::to_string(uint64_t(entry.ID)));
            if (auto& focus = context.Focus(); focus)
                ui["focus"] = {
                    {"entity", std::to_string(uint64_t(focus.Entity))}, {"screen", focus.Screen}, {"path", focus.Path}};
        }
        J result = {{"active", play.IsActive()},
                    {"paused", play.GetState() == ScenePlaySession::State::Paused},
                    {"time", play.GetPlayTime()},
                    {"frame", play.GetFrameCount()},
                    {"scene", play.GetLoadedScene().empty() ? scene : play.GetLoadedScene()}};
        if (!ui["stack"].empty() || !ui["focus"].is_null() || ui["device"] == "Gamepad")
            result["ui"] = std::move(ui);
        if (!play.GetLastUpdateError().empty())
            result["updateError"] = play.GetLastUpdateError();
        if (!play.GetLastLoadError().empty())
            result["loadError"] = play.GetLastLoadError();
        return result;
    }

    J SceneOperations::UIStack(ScenePlaySession& play, const J& args)
    {
        Check("ui_stack", args, OperationAccess::Run);
        Require(play.IsActive(), "Play stopped. Call play_start first");
        auto& scene = *play.ActiveScene();
        scene.SyncScreens();
        const auto action = args.at("action").get<std::string>();
        if (action == "push")
        {
            auto     id     = args.value("entity", std::string());
            uint64_t number = 0;
            auto     parsed = std::from_chars(id.data(), id.data() + id.size(), number);
            Require(parsed.ec == std::errc {} && parsed.ptr == id.data() + id.size() && number &&
                        scene.PushScreen(UUID(number)),
                    "Choose the UUID of an active Screen or Modal");
        }
        else
            Require(action == "pop" && scene.PopScreen(), "No screen to pop");
        scene.FlushScreens();
        auto top = uint64_t(scene.UI().TopScreen());
        return {{"accepted", true}, {"top", top ? J(std::to_string(top)) : J(nullptr)}};
    }

    J SceneOperations::Input(ScenePlaySession& play, const J& args, std::shared_ptr<void> owner)
    {
        Check("input", args, OperationAccess::Run);
        Require(play.IsActive(), "Play stopped. Call play_start first");
        const auto& events = args.at("events");
        QueueScriptedInput(play, events, std::move(owner), Suggest);
        return {{"queued", events.size()}, {"time", play.GetPlayTime()}};
    }

    J SceneOperations::Observe(ScenePlaySession& play, Scene& scene, const std::string& initial,
                               const std::string& op, const J& args, J* pending)
    {
        Check(op, args, OperationAccess::Run);
        Require(play.IsActive(), "Play stopped. Call play_start first");
        const bool watch = op == "watch";
        if (pending && !pending->contains("start"))
            (*pending)["start"] = play.GetPlayTime();
        const float start = pending ? pending->at("start").get<float>() : play.GetPlayTime();
        const float seconds = args.value("seconds", 0.f);
        const float limit = watch ? seconds : args.value("timeout", seconds > 5.f ? seconds : 5.f);
        const float interval = args.value("interval", 0.1f);
        Require(limit >= 0 && limit <= 30 && seconds >= 0 && interval > 0, "Use 0 to 30 seconds and a positive interval");
        auto read = [&](const J& field) {
            J query = {{"path", field.at("path")}};
            if (field.contains("entity"))
                query["entity"] = field.at("entity");
            return Execute(scene, "read", query).at("value");
        };
        J rows = pending && pending->contains("rows") ? std::move(pending->at("rows")) : J::array();
        J value;
        if (watch)
            Require(!args.at("values").empty() && args.at("values").size() <= 16 && seconds / interval <= 255,
                    "Watch 1 to 16 values for at most 256 samples");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        bool resume = play.GetState() == ScenePlaySession::State::Playing;
        auto run = [&]() -> J {
            for (int step = 0; ; ++step)
            {
                float time = play.GetPlayTime(), elapsed = time - start;
                bool done = elapsed + 0.00001f >= limit || step >= 3600 || std::chrono::steady_clock::now() >= deadline;
                if (watch)
                {
                    if (elapsed + 0.00001f >= float(rows.size()) * interval)
                    {
                        J row = J::array({time});
                        for (const auto& field : args.at("values"))
                            row.push_back(read(field));
                        rows.push_back(std::move(row));
                    }
                    if (done)
                        return {{"rows", std::move(rows)}, {"time", time}, {"timeout", elapsed + 0.00001f < limit}};
                }
                else
                {
                    bool match;
                    if (args.contains("path"))
                    {
                        value = read(args);
                        const auto& target = args.at("value");
                        auto cmp = args.value("compare", "==");
                        Require(cmp == "==" || cmp == "!=" || cmp == ">" || cmp == "<" || cmp == ">=" || cmp == "<=",
                                "Use ==, !=, >, <, >= or <=");
                        match = cmp == "==" ? value == target : cmp == "!=" ? value != target :
                                cmp == ">" ? value > target : cmp == "<" ? value < target :
                                cmp == ">=" ? value >= target : value <= target;
                    }
                    else if (args.contains("exists"))
                    {
                        try { value = bool(Execute(scene, "read", {{"entity", args.at("entity")}, {"path", "TagComponent.Tag"}}).contains("value")); }
                        catch (const std::invalid_argument& e)
                        {
                            if (std::string(e.what()).rfind("Unknown entity ", 0) != 0)
                                throw;
                            value = false;
                        }
                        match = value == args.at("exists");
                    }
                    else if (args.contains("log"))
                    {
                        auto rows = LogRead({{"since", args.value("since", uint64_t(0))}, {"text", args.at("log")}, {"limit", 1}});
                        match = !rows.at("entries").empty();
                        value = match ? rows.at("entries").at(0).at("text") : J(nullptr);
                    }
                    else if (args.contains("scene"))
                    {
                        value = play.GetLoadedScene().empty() ? initial : play.GetLoadedScene();
                        match = value == args.at("scene");
                    }
                    else
                    {
                        Require(args.contains("seconds"), "Specify seconds, scene, exists or path and value");
                        value = elapsed;
                        match = elapsed + 0.00001f >= seconds;
                    }
                    if (done || match)
                        return {{"time", time}, {"value", value}, {"timeout", !match}};
                }
                if (pending)
                {
                    if (!resume)
                        Advance(play, scene, 1);
                    (*pending)["rows"] = std::move(rows);
                    return J(J::value_t::discarded);
                }
                Advance(play, scene, 1);
            }
        };
        try
        {
            auto result = run();
            if (resume && play.IsActive())
                play.Play(scene);
            return result;
        }
        catch (...)
        {
            if (resume && play.IsActive())
                play.Play(scene);
            throw;
        }
    }

    static void MixStep(ScenePlaySession&   play,
                        Scene&              scene,
                        double              previous = 0,
                        std::vector<float>* output   = nullptr,
                        OfflineLevels*      levels   = nullptr)
    {
        auto* audio = scene.GetAudioEngine();
        if (!audio || audio->GetMode() != AudioOutputMode::Offline || !play.GetFrameCount())
            return;
        // Round absolute boundaries once, including across successive exports and rate changes.
        auto       boundary = [&](double seconds) { return uint64_t(std::llround(seconds * audio->GetSampleRate())); };
        const auto count    = boundary(play.GetElapsedSeconds()) - boundary(previous);
        if (!count)
            return;
        std::vector<float> scratch;
        auto&              data   = output ? *output : scratch;
        auto               offset = data.size();
        data.resize(offset + count * audio->GetOutputFormat().Channels);
        const auto written =
            levels ? levels->Render(*audio, data.data() + offset, count) : audio->Render(data.data() + offset, count);
        Require(written == count, "Offline audio stopped before the frame ended");
    }
    static void StepFrames(ScenePlaySession&   play,
                           Scene&              scene,
                           int                 frames,
                           std::vector<float>* output,
                           OfflineLevels*      levels = nullptr)
    {
        Require(frames >= 1 && frames <= 600, "frames must be 1 to 600");
        Require(play.IsActive(), "Play stopped. Call play_start first");
        play.Pause();
        // Events check bus pause at trigger time, during the scene step, before Render pulls samples.
        struct RestorePause
        {
            AudioEngine* Engine;
            ScenePlaySession& Play;
            ~RestorePause()
            {
                if (Engine && Play.GetState() == ScenePlaySession::State::Paused)
                    Engine->SetGamePaused(true);
            }
        } restore {scene.GetAudioEngine(), play};
        if (restore.Engine && restore.Engine->GetMode() == AudioOutputMode::Offline)
            restore.Engine->SetGamePaused(false);
        else
            restore.Engine = nullptr;
        for (int i = 0; i < frames; ++i)
        {
            const double previous = play.GetElapsedSeconds();
            play.Step();
            play.Update(scene, ScenePlaySession::FixedStep);
            Require(play.IsActive(), "Play stopped. " + play.GetLastUpdateError());
            MixStep(play, scene, previous, output, levels);
        }
    }
    void SceneOperations::Advance(ScenePlaySession& play, Scene& scene, int frames)
    {
        StepFrames(play, scene, frames, nullptr);
    }

    static J MixRange(ScenePlaySession& play, Scene& scene, const fs::path& root, const J& args)
    {
        auto file  = fs::weakly_canonical(root / fs::u8path(args.at("out").get<std::string>()));
        auto local = file.lexically_relative(root);
        Require(!local.empty() && *local.begin() != ".." && file.extension() == ".wav" && !fs::exists(file),
                "Choose a new .wav file inside the project");
        auto* audio = scene.GetAudioEngine();
        Require(audio && audio->GetMode() == AudioOutputMode::Offline, "Start headless Play before mixing");
        const auto     start    = play.GetFrameCount();
        const uint32_t channels = audio->GetOutputFormat().Channels, rate = audio->GetSampleRate();
        struct StagedWave
        {
            fs::path File;
            ~StagedWave()
            {
                std::error_code ignored;
                if (!File.empty())
                    fs::remove(File, ignored);
            }
        } staged {file.parent_path() / ("mix-" + std::to_string(uint64_t(UUID {})) + ".tmp")};
        std::ofstream stream(staged.File, std::ios::binary);
        Require(stream.is_open(), "Cannot open offline audio output " + file.generic_u8string());
        std::vector<float> samples;
        OfflineLevels      levels(*audio);
        play.RunOfflineExport([&] {
            StepFrames(play, scene, args.at("frames").get<int>(), &samples, &levels);
            const uint32_t bytes = uint32_t(samples.size() * sizeof(float));
            auto           word  = [&](uint32_t value, int size = 4) {
                for (int i = 0; i < size; ++i)
                    stream.put(char((value >> (8 * i)) & 255));
            };
            stream.write("RIFF", 4);
            word(36 + bytes);
            stream.write("WAVEfmt ", 8);
            word(16);
            word(3, 2); // IEEE float
            word(channels, 2);
            word(rate);
            word(rate * channels * 4);
            word(channels * 4, 2);
            word(32, 2);
            stream.write("data", 4);
            word(bytes);
            stream.write(reinterpret_cast<const char*>(samples.data()), bytes);
            stream.close();
            Require(stream.good(), "Cannot write offline audio to " + file.generic_u8string());
            // Atomically expose the completed file, never replacing a concurrent export.
            std::error_code error;
#ifdef _WIN32
            if (!MoveFileExW(staged.File.c_str(), file.c_str(), 0))
                error = std::error_code(GetLastError(), std::system_category());
#elif defined(__APPLE__)
            if (renamex_np(staged.File.c_str(), file.c_str(), RENAME_EXCL) != 0)
                error = std::error_code(errno, std::generic_category());
#else
            if (renameat2(AT_FDCWD, staged.File.c_str(), AT_FDCWD, file.c_str(), RENAME_NOREPLACE) != 0)
                error = std::error_code(errno, std::generic_category());
#endif
            Require(!error, "Cannot publish offline audio to " + file.generic_u8string() + ": " + error.message());
            staged.File.clear();
        });
        J meters = J::object(), voices = J::array();
        for (const auto& bus : audio->GetBuses())
            if (auto meter = audio->GetBusMeter(bus.Name))
                for (const auto& channel : meter->Channels)
                    meters[bus.Name].push_back({{"peak", channel.Peak}, {"rms", channel.Rms}});
        std::vector<AudioVoiceInfo> snapshot;
        audio->GetVoiceSnapshot(snapshot);
        for (const auto& voice : snapshot)
            voices.push_back({{"occlusion", voice.Acoustics.Occlusion}, {"state", int(voice.State)}});
        return {{"path", file.generic_u8string()},
                {"startFrame", start},
                {"endFrame", play.GetFrameCount()},
                {"sampleRate", rate},
                {"samples", samples.size() / channels},
                {"levels", levels.Report()},
                {"buses", meters},
                {"voices", voices}};
    }

    Ref<Scene> SceneOperations::RunningScene() const
    {
        return Play.IsActive() ? Documents.at(Selected).Current : Ref<Scene>{};
    }

    Ref<Scene> SceneOperations::Preview() const
    {
        Require(Documents.count(Selected) != 0, "Open a scene first");
        auto result = CreateRef<Scene>();
        result->Restore(Documents.at(Selected).Current->Capture());
        return result;
    }
    static J MatchAssets(const J& products, const std::string& name, const J& args)
    {
        const auto            id      = args.value("asset", "");
        J                     matches = J::array();
        int                   best    = 0;
        std::set<std::string> sources;
        for (const auto& item : products)
        {
            if ((args.contains("type") && args.at("type") != item.at("type")) ||
                (name == "place" && item.at("type") != "Model" && item.at("type") != "Prefab"))
                continue;
            const auto source = item.at("source_path").get<std::string>();
            if (name == "assets")
            {
                if (source.find(args.value("name", "")) != std::string::npos)
                    matches.push_back(item);
                continue;
            }
            auto path = fs::u8path(source);
            int  rank = 0;
            if (id == item.at("id") || (item.contains("alias") && item.at("alias") == id))
                rank = 3;
            else if (id == item.at("source_id") || id == source || id == "Assets/" + source)
                rank = 2;
            else if ((source.size() > id.size() &&
                      source.compare(source.size() - id.size() - 1, id.size() + 1, "/" + id) == 0) ||
                     id == path.filename().u8string() || id == path.stem().u8string())
                rank = 1;
            if (!rank || rank < best)
                continue;
            if (rank > best)
            {
                best = rank;
                matches.clear();
                sources.clear();
            }
            if (name != "text" || sources.insert(source).second)
                matches.push_back(item);
        }
        if (name != "assets" && matches.size() != 1)
        {
            std::string message = "Unknown or ambiguous asset " + id + ". Call assets and specify an id";
            for (const auto& item : matches)
                message +=
                    " " + item.at("source_path").get<std::string>() + " (" + item.at("id").get<std::string>() + ")";
            throw std::invalid_argument(message);
        }
        return matches;
    }

    static J PrepareAssets(const std::string& name, const J& args, const std::function<J()>& assetRows)
    {
        size_t           position = 0;
        std::optional<J> catalogue;
        auto             lookup = [&](const J& query) {
            Require(bool(assetRows), "Project asset source unavailable");
            if (!catalogue)
                catalogue = assetRows();
            auto found = MatchAssets(*catalogue, "asset", query).at(0);
            Require(found.value("available", size_t(0)) <= position, "Create the asset before using it");
            return found;
        };
        auto normalized = args;
        auto prepare    = [&](const std::string& operation, J& step) {
            if (operation == "place" && step.contains("asset") && assetRows)
            {
                if (!catalogue)
                    catalogue = assetRows();
                auto item = MatchAssets(*catalogue, "place", {{"asset", step.at("asset")}}).at(0);
                Require(item.value("available", size_t(0)) <= position, "Create the asset before using it");
                step["asset"] = item.at("id");
            }
            if ((operation == "write" || operation == "insert") && step.contains("value"))
            {
                auto& v = step.at("value");

                auto path    = Pattern(step.value("path", ""));
                auto product = [&](J& value, const std::string& expected) {
                    if (value.is_object() && value.contains("asset"))
                        value = J(value.at("asset"));
                    if (!value.is_string() || value == "" || value == AssetID {}.ToString())
                        return;
                    const auto id = AssetID::FromString(value.get<std::string>());
                    if (path == "SpriteRendererComponent.Material" && GetSpriteMaterialAsset(id))
                        return;
                    if (!assetRows && id.IsValid())
                        return;
                    J query = {{"asset", value}};
                    if (expected != "Any")
                        query["type"] = expected;
                    auto item = lookup(query);
                    value     = item.at("id");
                };
                auto products = [&](auto&& self, J& value, const std::string& field) -> void {
                    auto type = Kind(field);
                    if (type.find("asset:") == 0)
                        product(value, type.substr(6));
                    else if (value.is_structured())
                        for (auto& [key, child] : value.items())
                            self(self, child, Pattern(field + "." + key));
                };
                products(products, v, path + (operation == "insert" ? ".*" : ""));
            }
        };
        if (name == "batch")
            for (auto& [index, step] : normalized.at("steps").items())
            {
                auto op = step.is_object() && step.contains("op") && step.at("op").is_string() ?
                              step.at("op").get<std::string>() :
                              std::string();
                try
                {
                    prepare(op, step);
                    ++position;
                }
                catch (const std::exception& error)
                {
                    throw std::invalid_argument("steps[" + index + "] " + op + ": " + error.what());
                }
            }
        else
            prepare(name, normalized);
        return normalized;
    }

    static J ApplyAt(const fs::path&              root,
                     Scene&                       scene,
                     SceneHistory&                history,
                     const std::string&           name,
                     const J&                     inputArgs,
                     OperationAccess              level,
                     bool                         editorReply = false,
                     const std::function<J()>&    assetRows   = {},
                     const std::function<void()>& publish     = {},
                     const AssetDocuments*        documents   = nullptr,
                     const std::string&           undoLabel   = {})
    {
        auto             definition = Check(name, inputArgs, level);
        Require(publish || !AssetDocuments::Handles(name, inputArgs), "Use the asset document for asset edits");
        std::optional<J> prepared;
        if (name == "write" || name == "insert" || name == "batch" || name == "place")
            prepared = PrepareAssets(name, inputArgs, assetRows);
        const auto& args = prepared ? *prepared : inputArgs;
        if (name == "fields" && args.contains("script"))
            return ScriptFields(root, args);
        std::optional<ProjectEdits> project;
        if (name == "history")
        {
            auto undo = history.UndoLabels(), redo = history.RedoLabels();
            auto u = Page(args, "undo", undo), r = Page(args, "redo", redo);
            return {{"undo", u["undo"]},
                    {"redo", r["redo"]},
                    {"undoCount", undo.size()},
                    {"redoCount", redo.size()},
                    {"more", u["more"] == true || r["more"] == true}};
        }
        if (name == "undo" || name == "redo")
        {
            bool redo   = name == "redo";
            auto labels = redo ? history.RedoLabels() : history.UndoLabels();
            Require(!labels.empty(), "No step available");
            auto fields = history.Fields(redo);
            auto old    = history.Version();
            if (!(redo ? history.Redo(scene) : history.Undo(scene)))
                throw std::runtime_error(history.Refusal());
            return {
                {"old", old}, {"new", history.Version()}, {"label", labels.front().substr(0, 256)}, {"fields", fields}};
        }
        if (ScriptEngine::GetSceneContext() == &scene)
        {
            auto managedWrite = [](const std::string& op, const J& input) {
                if (op != "write")
                    return false;
                const auto path = IndexedPath(input.value("path", ""));
                return path.rfind("ScriptComponent.Entries.", 0) == 0 && path.find(".Fields.") != std::string::npos;
            };
            if (managedWrite(name, args))
                return Execute(scene, name, args);
            // Managed instance fields are outside both scene snapshots and the component journal.
            if (name == "batch")
                for (const auto& step : args.at("steps"))
                    Require(!managedWrite(step.value("op", ""), step), "Write live script fields individually");
        }
        if (definition["access"] == "read" && !ProjectPath(name, args))
            return Execute(scene, name, args);
        auto local = [&](const std::string& op, const J& a) {
            // Unpacking also changes ownership and attachments below the root.
            // Snapshot the entire operation, including any surrounding batch.
            if (op == "remove" && a.value("component", "") == "PrefabInstanceComponent")
                return false;
            if (ProjectPath(op, a))
                return true;
            // An inherited value is the absence of a change. Replaying its old
            // value after a reimport would silently turn it into an override.
            if (op == "place" || (op == "add" && a.value("component", "") == "AnimatorComponent"))
                return false;
            if (a.contains("entity") && a.at("entity").is_string())
            {
                const auto& ref = a.at("entity").get_ref<const std::string&>();
                auto authored = [&](Entity item) {
                    while (item)
                    {
                        if (item.HasComponent<PrefabInstanceComponent>() &&
                            item.GetComponent<PrefabInstanceComponent>().Authored)
                            return true;
                        if (!item.HasComponent<PrefabOwnedComponent>())
                            break;
                        item = scene.GetEntityByUUID(item.GetComponent<PrefabOwnedComponent>().Instance);
                    }
                    return false;
                };
                uint64_t number = 0;
                auto parsed = std::from_chars(ref.data(), ref.data() + ref.size(), number);
                if (parsed.ec == std::errc {} && parsed.ptr == ref.data() + ref.size() && number)
                {
                    if (authored(scene.GetEntityByUUID(number)))
                        return false;
                }
                else if (!ref.empty() && ref.front() != '$')
                {
                    bool inherited = false;
                    WalkEntities(scene, [&](Entity item, const std::string& full) {
                        if (ref == full || ref == item.GetComponent<TagComponent>().Tag)
                            inherited |= authored(item);
                    });
                    if (inherited)
                        return false;
                }
            }
            if (op == "create" || op == "delete" || op == "duplicate" || op == "move")
                return true;
            return (a.contains("entity") || a.value("path", "").find("Environment.") == 0 ||
                    a.value("path", "").find("PostProcess.") == 0) &&
                   (op == "write" || op == "insert" || op == "erase" || op == "reorder" || op == "add" ||
                    op == "attach_script" || op == "add_sound" || op == "remove" || op == "reset" || op == "rename" || op == "active");
        };
        bool granular = local(name, args);
        if (name == "batch")
            granular = std::all_of(args.at("steps").begin(), args.at("steps").end(), [&](auto& step) {
                return local(step.value("op", ""), step);
            });
        PrefabWrites  writes;
        Journal       changes;
        auto          journal = granular ? &changes : nullptr;
        SceneSnapshot before;
        if (!granular)
            before = scene.Capture();
        std::vector<UUID>                  ids;
        std::vector<std::string>           fields;
        bool                               structural = false;
        std::map<std::string, std::string> refs;
        auto                               run = [&](const std::string& op, const J& input) {
            J row;
            if (ProjectPath(op, input))
            {
                Require(granular, "Cannot combine settings with snapshot operations");
                if (!project)
                    project.emplace(root);
                row = project->Edit(op, input);
            }
            else
                row = Execute(scene, op, input, journal, granular ? &ids : nullptr, &refs, assetRows, documents, &writes);
            structural |= op == "create" || op == "delete" || op == "move" || op == "place" || op == "duplicate";
            if (fields.size() < 16)
                fields.push_back(
                    input.value("path", input.value("component", op == "rename" ? std::string("TagComponent.Tag") : op))
                        .substr(0, 128));
            return row;
        };
        try
        {
            J result;
            if (name == "batch")
            {
                J rows = J::array();
                for (auto step : args.at("steps"))
                {
                    auto op = step.is_object() && step.contains("op") && step.at("op").is_string() ?
                                  step.at("op").get<std::string>() :
                                  std::string();
                    try
                    {
                        Require(!op.empty(), "Expected op in each batch step. Put arguments beside op");
                        Require(op != "export" && op != "export_run", "Export cannot run in a scene batch");
                        step.erase("op");
                        auto alias = step.value("as", "");
                        step.erase("as");
                        Check(op, step, level);
                        Require(!AssetDocuments::Handles(op, step), "Asset edits need an asset batch");
                        auto row = run(op, step);
                        if (!alias.empty())
                            Require(refs.emplace("$" + alias, row.at("id").get<std::string>()).second,
                                    "Duplicate alias");
                        rows.push_back(row);
                    }
                    catch (const std::exception& error)
                    {
                        throw std::invalid_argument("steps[" + std::to_string(rows.size()) + "] " + op + ": " +
                                                    error.what());
                    }
                }
                if (args.value("summary", false))
                    result = {{"applied", rows.size()}, {"entities", refs}};
                else
                    result = {{"results", std::move(rows)}};
            }
            else
                result = run(name, args);
            if (editorReply)
                EditorLink::EncodeResult(result);
            if (project)
                project->Commit(changes);
            if (!granular || !changes.empty())
                scene.CapturePrefabOverrides();
            if (publish)
                publish();
            if (!granular || !changes.empty())
            {
                auto label = undoLabel;
                if (label.empty())
                {
                    label = "AI " + name;
                    if (name == "rename" || name == "create")
                        label += " " + args.at("name").get<std::string>().substr(0, 80);
                    else if (name == "delete" || name == "duplicate" || name == "move")
                        label += " " + args.at("entity").get<std::string>().substr(0, 80);
                    if (name == "batch")
                        label += " (" + std::to_string(args.at("steps").size()) + " edits)";
                    else if (name != "rename" && !fields.empty() && fields.front() != name)
                        label += " " + fields.front();
                }
                history.RecordTool(
                    scene, label, fields, changes, ids, before, structural, PrefabFileHistory(documents, writes));
            }
            return result;
        }
        catch (...)
        {
            if (!writes.empty())
            {
                try
                {
                    RollbackPrefabs(scene, *documents, writes);
                }
                catch (const std::exception& error)
                {
                    scene.Restore(before);
                    std::throw_with_nested(std::runtime_error("Could not restore prefab: " + std::string(error.what())));
                }
            }
            if (!granular)
                scene.Restore(before);
            for (auto it = changes.rbegin(); it != changes.rend(); ++it)
                (*it)(scene);
            throw;
        }
    }
    J SceneOperations::Apply(SceneDocument& d, const std::string& name, const J& args, OperationAccess level)
    {
        return ApplyAt(KansFileSystem::GetProjectRoot(), *d.Current, d.History, name, args, level);
    }

    J SceneOperations::Apply(Scene&                       scene,
                             SceneHistory&                history,
                             const std::string&           name,
                             const J&                     args,
                             OperationAccess              level,
                             const std::function<J()>&    assetRows,
                             const std::function<void()>& publish,
                             const AssetDocuments*        documents,
                             const std::string&           undoLabel)
    {
        return ApplyAt(KansFileSystem::GetProjectRoot(),
                       scene,
                       history,
                       name,
                       args,
                       level,
                       true,
                       assetRows,
                       publish,
                       documents,
                       undoLabel);
    }

    J SceneOperations::RunTests(Scene& source, const fs::path& root, const fs::path& file, const J& args)
    {
        auto step = BeginTests(source, root, file, args);
        J    result;
        while (!step(result))
        {
        }
        return result;
    }

    SceneOperations::TestStep SceneOperations::BeginTests(Scene& source, fs::path root, fs::path file, J args)
    {
        Check("test_run", args, OperationAccess::Run);
        using Clock  = std::chrono::steady_clock;
        auto command = [](const std::string& key) {
            auto reply = ScriptEngine::ProjectCommand(key);
            Require(!reply.empty(), "Build project scripts with test support first");
            return J::parse(reply);
        };
        auto limit = args.value("limit", 600);
        Require(limit > 0 && limit <= 3600, "Choose 1 to 3600 frames");
        auto filter  = args.value("filter", "");
        auto catalog = command("list");
        Require(catalog.contains("tests"), catalog.value("message", "Cannot list tests"));
        struct Run
        {
            Ref<Scene>           scene;
            ScenePlaySession     session;
            std::shared_ptr<int> owner    = std::make_shared<int>(0);
            J                    rows     = J::array(), row;
            size_t               index    = 0;
            int                  failures = 0, frame = 0;
            Clock::time_point    start;
            ~Run()
            {
                if (scene)
                {
                    if (session.IsActive())
                        session.Stop(*scene);
                    ScriptEngine::ProjectCommand("clear");
                }
            }
        };
        auto state = std::make_shared<Run>();
        return [=, &source](J& result) mutable {
            auto& [scene, session, owner, rows, row, index, failures, frame, start] = *state;
            auto& tests                                                             = catalog.at("tests");
            while (index < tests.size())
            {
                auto& entry = tests[index];
                auto  label = entry.at("name").get<std::string>();
                if (args.value("exact", false) ? label != filter : label.find(filter) == std::string::npos)
                {
                    ++index;
                    continue;
                }
                if (!scene && (rows.size() >= 64 || rows.dump().size() > 65536))
                    break;
                if (args.value("list", false))
                {
                    rows.push_back(entry);
                    ++index;
                    continue;
                }
                result = {{"name", label}, {"frame", frame}, {"completed", rows.size()}};
                try
                {
                    if (!scene)
                    {
                        start        = Clock::now();
                        scene        = CreateRef<Scene>();
                        row          = nullptr;
                        auto initial = file;
                        if (entry.at("scene") == "")
                            scene->Restore(source.Capture());
                        else
                        {
                            initial       = fs::canonical(root / fs::u8path(entry.at("scene").get<std::string>()));
                            auto relative = initial.lexically_relative(fs::canonical(root));
                            Require(!relative.empty() && *relative.begin() != ".." && initial.extension() == ".kans",
                                    "Choose a project scene");
                            scene = Checked(SceneSerializer::DeserializeChecked(initial));
                        }
                        scene->SetPrefabAssetManager(source.GetAssetManager());
                        session.SetProjectRoot(root);
                        session.SetInitialScene(initial);
                        session.FeedUIInput({}, {{0, 0}, {1920, 1080}});
                        session.Play(*scene);
                        Require(session.IsActive(), "Test Play failed. " + session.GetLastUpdateError());
                        Advance(session, *scene, 1);
                        row = command(std::to_string(index));
                    }
                    else
                    {
                        Require(frame < limit, "Test timed out after " + std::to_string(limit) + " frames");
                        if (!row.at("events").empty())
                            Input(session, {{"events", row.at("events")}}, owner);
                        Advance(session, *scene, 1);
                        row = command("tick");
                        ++frame;
                    }
                    if (!row.contains("result"))
                        return false;
                }
                catch (const std::exception& error)
                {
                    row = {{"result", "failed"},
                           {"message", error.what()},
                           {"file", row.is_object() ? row.value("file", "") : ""},
                           {"line", row.is_object() ? row.value("line", 0) : 0}};
                }
                if (session.IsActive())
                    session.Stop(*scene);
                scene.reset();
                command("clear");
                if (row.at("result") == "failed")
                {
                    ++failures;
                    auto message = row.value("message", "");
                    if (message.size() > 1024)
                    {
                        size_t end = 1024;
                        while (end && (message[end] & 0xc0) == 0x80)
                            --end;
                        row["message"] = message.substr(0, end);
                    }
                }
                row["name"]    = label;
                row["time_ms"] = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
                rows.push_back(std::move(row));
                ++index;
                frame = 0;
                return false;
            }
            result = {{"tests", rows}, {"failed", failures}, {"truncated", index < tests.size()}};
            return true;
        };
    }

    static J SceneUses(const fs::path&                      root,
                       const fs::path&                      assets,
                       const std::map<std::string, Scene*>& open,
                       const J&                             args,
                       const std::function<J()>&            assetRows,
                       AssetManager*                        manager)
    {
        Check("uses", args, OperationAccess::Read);
        auto id = args.at("asset").get<std::string>();
        if (!AssetID::FromString(id).IsValid())
        {
            Require(bool(assetRows), "Project asset source unavailable");
            id = MatchAssets(assetRows(), "asset", {{"asset", id}}).at(0).at("id").get<std::string>();
        }
        Require(AssetID::FromString(id).IsValid(), "Expected imported product id");
        J    usages = J::array(), errors = J::array();
        const auto              wanted = AssetID::FromString(id);
        std::map<AssetID, bool> inherited;
        auto collect = [&](const std::string& scenePath, Scene& scene) {
            auto found = Execute(scene, "uses", {{"asset", id}});
            for (auto& path : found.at("references"))
                usages.push_back({{"scene", scenePath}, {"path", path}});
            if (!manager)
                return;
            auto registry = manager->GetRegistry();
            WalkEntities(scene, [&](Entity item, const std::string&) {
                if (!item.HasComponent<PrefabInstanceComponent>() || item.HasComponent<PrefabOwnedComponent>())
                    return;
                const auto asset = item.GetComponent<PrefabInstanceComponent>().Prefab;
                if (!inherited.count(asset))
                {
                    std::set<AssetID>    seen;
                    std::vector<AssetID> pending {asset};
                    while (!pending.empty())
                    {
                        const auto next = pending.back();
                        pending.pop_back();
                        if (!seen.insert(next).second)
                            continue;
                        if (auto record = registry->Find(next, manager->GetTarget()))
                            for (auto dependency : record->Metadata.Dependencies)
                                pending.push_back(dependency);
                    }
                    inherited[asset] = asset != wanted && seen.count(wanted);
                }
                if (inherited.at(asset))
                    usages.push_back({{"scene", scenePath}, {"path", Id(item) + ".From prefab " + asset.ToString()}});
            });
        };
        for (auto& [scenePath, document] : open)
            collect(scenePath, *document);
        if (!assets.empty() && fs::exists(assets))
            for (const auto& entry : fs::recursive_directory_iterator(assets))
            {
                if (entry.path().extension() != ".kans" || !entry.is_regular_file())
                    continue;
                auto file     = fs::canonical(entry.path());
                auto relative = file.lexically_relative(root);
                if (relative.empty() || *relative.begin() == "..")
                    continue;
                auto key = relative.generic_u8string();
                if (open.count(key))
                    continue;
                auto result = SceneSerializer::DeserializeChecked(file);
                if (auto failure = std::get_if<AssetError>(&result))
                    errors.push_back({{"scene", key}, {"error", failure->Message}});
                else
                {
                    auto& loaded = *std::get<Ref<Scene>>(result);
                    collect(key, loaded);
                }
            }
        std::stable_sort(usages.begin(), usages.end(), [](const J& left, const J& right) {
            return left.at("scene") < right.at("scene");
        });
        auto page      = Page(args, "references", std::move(usages));
        page["errors"] = errors;
        return page;
    }

    J SceneOperations::Uses(const fs::path&                      root,
                            const fs::path&                      assets,
                            const std::map<std::string, Scene*>& open,
                            const J&                             args,
                            const std::function<J()>&            assetRows)
    {
        return SceneUses(root, assets, open, args, assetRows, open.empty() ? nullptr : open.begin()->second->GetAssetManager());
    }

    J SceneOperations::Discover(const J& catalog, const std::string& name, const J& args, bool fullAccess)
    {
        J    result = {{"operations", J::array()}};
        auto query  = args.value("query", "");
        auto visit  = [&](const J& entries) -> J {
            for (const auto& entry : entries)
            {
                if (entry.at("access") == "all" && !fullAccess)
                    continue;
                if (name == "describe")
                {
                    if (entry.at("name") == args.at("name"))
                        return entry;
                }
                else if (entry.at("name").get_ref<const std::string&>().find(query) != std::string::npos ||
                         entry.at("description").get_ref<const std::string&>().find(query) != std::string::npos)
                    result["operations"].push_back({{"name", entry.at("name")},
                                                    {"description", entry.at("description")},
                                                    {"access", entry.at("access")}});
            }
            return nullptr;
        };
        auto found = visit(catalog);
        if (!found.is_null())
            return found;
        if (fullAccess && ScriptEngine::IsInitialized())
        {
            auto reply = ScriptEngine::AgentCommand("{}");
            if (!reply.empty())
            {
                auto project = J::parse(reply);
                found        = visit(project.at("operations"));
                if (!found.is_null())
                    return found;
                if (!project.at("errors").empty())
                    result["errors"] = project.at("errors");
            }
        }
        Require(name == "search", "Unknown operation. Call search");
        return result;
    }

    J SceneOperations::Call(const std::string& name, const J& args)
    {
        const bool code = name.rfind("project.", 0) == 0 || name == "cs_run";
        if (name == "guide")
            return Guide(Catalog(), args, Level == OperationAccess::All);
        if (code)
            Require(Level == OperationAccess::All, "Running code requires --access all");
        else
            Check(name, args, Level);
        if (AssetDocuments::Handles(name, args) || IsUIFile(name))
        {
            AssetEdits.Moved = [this](const fs::path& from, const fs::path& to) {
                for (auto it = Documents.begin(); it != Documents.end(); ++it)
                    if (it->second.File == from)
                    {
                        auto node          = Documents.extract(it);
                        node.mapped().File = to;
                        if (Selected == node.key())
                            Selected = to.lexically_relative(Root).generic_u8string();
                        node.key() = to.lexically_relative(Root).generic_u8string();
                        Documents.insert(std::move(node));
                        break;
                    }
            };
            AssetEdits.StageScene = [this](std::vector<SourceChange>& files) {
                auto& doc = Documents.at(Selected);
                Require(fs::weakly_canonical(doc.File) == doc.File, "Scene path changed");
                files.push_back({doc.File,
                                 doc.New ? std::nullopt : std::optional<std::string>(doc.Baseline),
                                 Checked(SceneSerializer(doc.Current).EncodeChecked())});
            };
            AssetEdits.SceneBatch =
                [this](const J& batch, const std::function<J()>& rows, const std::function<void()>& publish) {
                    auto& doc   = Documents.at(Selected);
                    auto  result = ApplyAt(
                        Root, *doc.Current, doc.History, "batch", batch, Level, false, rows, publish, &AssetEdits);
                    if (batch.at("save") == true)
                    {
                        doc.Baseline = Contents(doc.File);
                        doc.New      = false;
                        doc.History.MarkSaved();
                    }
                    return result;
                };
            AssetEdits.Rows = AssetRows;
            AssetEdits.Assets = GameAssets;
            if (IsUIFile(name))
            {
                Require(!Play.IsActive() || Check(name, args, Level).at("access") == "read",
                        "Stop Play before editing UI");
                return UIFile(AssetDirectory, name, args, GameAssets ? GameAssets() : nullptr, {}, &AssetEdits);
            }
            return AssetEdits.Call(AssetDirectory, Documents.count(Selected) ? Documents.at(Selected).Current.get() : nullptr,
                                   name, args, Play.IsActive());
        }
        auto       project     = Root / "Scripts/GameScripts.csproj";
        const auto assembly    = project.parent_path() / "bin/Debug/net10.0/GameScripts.dll";
        auto       loadScripts = [&]() {
            if (!ScriptEngine::IsInitialized())
                OwnScripts = ScriptEngine::Init(ScriptInitOptions::Editor());
            ScriptTools::Index sources;
            auto error = ScriptEngine::IsInitialized() ? ScriptTools::LoadProject(project, assembly, false, sources) :
                                                               ScriptEngine::GetLastError();
            BuildFailed = !ScriptEngine::IsInitialized() || !error.empty();
            return error;
        };
        if (name == "describe" && Play.IsActive() && args.value("name", "").rfind("project.", 0) == 0)
            throw std::invalid_argument("Stop Play before inspecting project tools");
        if (name == "export_plan")
        {
            Require(!Play.IsActive(), "Stop Play before planning an export");
            Require(AssetEdits.Imports, "Open a project first");
            for (const auto& [key, doc] : Documents)
                Require(!doc.Dirty(), "Save or discard changes to " + key + " first");
            Require(!AssetEdits.HasUnsavedChanges(), "Save or discard asset changes first");
            if (!ScriptEngine::IsInitialized() && fs::is_regular_file(assembly) && Level == OperationAccess::All)
            {
                auto error = loadScripts();
                Require(!BuildFailed, error);
            }
            auto file = FindProjectFile(Root);
            if (auto error = std::get_if<AssetError>(&file))
                throw std::runtime_error(error->Message);
            return AssetEdits.Imports->ExportPlanReport(std::get<fs::path>(file));
        }
        if (code)
        {
            if (!ScriptEngine::IsInitialized() && name == "cs_run" && !fs::is_regular_file(assembly))
            {
                OwnScripts = ScriptEngine::Init(ScriptInitOptions::Editor());
                Require(OwnScripts, ScriptEngine::GetLastError());
            }
            if (!ScriptEngine::IsInitialized() && fs::is_regular_file(assembly))
            {
                auto error = loadScripts();
                Require(!BuildFailed, error);
            }
            AssetEdits.Rows   = AssetRows;
            AssetEdits.Assets = GameAssets;
            auto* doc         = Documents.count(Selected) ? &Documents.at(Selected) : nullptr;
            return AssetEdits.RunCode(AssetDirectory,
                                      doc ? doc->Current.get() : nullptr,
                                      doc ? &doc->History : nullptr,
                                      name,
                                      args,
                                      Level == OperationAccess::All,
                                      Play.IsActive());
        }
        auto needsScripts = [](const std::string& op, const J& input) {
            return op == "attach_script" || (op == "fields" && input.contains("script")) ||
                   input.value("path", "").rfind("ScriptComponent.Entries", 0) == 0 ||
                   (input.contains("paths") &&
                    std::any_of(input.at("paths").begin(), input.at("paths").end(), [](const J& path) {
                        return path.is_string() && path.get<std::string>().rfind("ScriptComponent.Entries", 0) == 0;
                    }));
        };
        if (!ScriptEngine::IsInitialized() && !BuildFailed && fs::is_regular_file(project) &&
            (needsScripts(name, args) ||
             (name == "batch" && std::any_of(args.at("steps").begin(), args.at("steps").end(), [&](const J& step) {
                  return needsScripts(step.value("op", ""), step);
              }))))
        {
            if (Level >= OperationAccess::Run)
            {
                auto report = Call("script_build", J::object());
                Require(report.at("reloaded") == true, "Cannot load script fields. " + report.dump().substr(0, 2048));
            }
            else if (fs::is_regular_file(assembly))
            {
                // Read and edit clients may inspect an existing assembly but cannot build or run it.
                auto error = loadScripts();
                Require(!BuildFailed, error);
            }
        }
        if (name == "frame_stats")
            return Stats(Play, args);
        if (name == "log_read")
            return LogRead(args);
        if (name == "script_new")
        {
            Require(!Play.IsActive(), "Stop Play before creating a script");
            auto result = NewScript(project, args);
            BuildFailed = true;
            return result;
        }
        if (name == "test_run")
        {
            Require(!Play.IsActive() && Documents.count(Selected), "Open a scene and stop Play before running tests");
            if (!ScriptEngine::IsInitialized())
                Call("script_build", J::object());
            Require(!BuildFailed, "Build scripts successfully before running tests");
            auto& document = Documents.at(Selected);
            if (GameAssets)
                document.Current->SetPrefabAssetManager(GameAssets());
            return RunTests(*document.Current, Root, document.File, args);
        }
        if (name == "script_build")
        {
            Require(!Play.IsActive(), "Stop Play before building scripts");
            Require(fs::is_regular_file(project), "No script project. Call script_new first");
            BuildFailed = true;
            ScriptBuild::Cancellation cancellation;
            auto core = KansFileSystem::GetScriptAssemblyPath().parent_path();
            auto task = std::async(std::launch::async, [&] {
                return ScriptBuild::Build(project, ScriptBuild::Config::Debug, core, {}, &cancellation);
            });
            if (task.wait_for(std::chrono::seconds(180)) != std::future_status::ready)
            {
                cancellation.Cancel();
                throw std::runtime_error("Script build timed out after 180 seconds");
            }
            auto build = task.get();
            std::string error;
            if (build.Success)
                error = loadScripts();
            return WithLog(BuildReport(build, !BuildFailed, error, Documents.count(Selected) ? Documents.at(Selected).Current.get() : nullptr), LogPosition);
        }
        if (name == "ui_stack")
            return UIStack(Play, args);
        if (name == "input")
            return Input(Play, args, Lifetime);
        if (name == "watch" || name == "wait")
        {
            Require(Play.IsActive(), "Play stopped. Call play_start first");
            return Observe(Play, *Documents.at(Selected).Current, Selected, name, args);
        }
        if (name == "play_state")
            return WithLog(PlayState(Play, Selected), LogPosition);
        if (name.rfind("play_", 0) == 0)
        {
            Require(Documents.count(Selected), "Open a scene first");
            auto& scene = *Documents.at(Selected).Current;
            if (name == "play_start")
            {
                Require(!Play.IsActive(), "Play already active");
                if (!OwnScripts && !ScriptEngine::IsInitialized() && !BuildFailed && fs::is_regular_file(project))
                {
                    auto report = Call("script_build", J::object());
                    Require(report.at("reloaded") == true,
                            "Play blocked by script build. " + report.dump().substr(0, 2048));
                }
                Require(!BuildFailed, "Build scripts successfully with script_build before Play");
                Require(bool(scene.GetCameraEntity()), "No primary camera. Set CameraComponent.Primary before Play");
                if (GameAssets)
                    scene.SetPrefabAssetManager(GameAssets());
                Play.SetProjectRoot(Root);
                Play.SetInitialScene(Documents.at(Selected).File);
                Play.FeedUIInput({}, {{0, 0}, {1920, 1080}});
                Audio = std::make_unique<AudioEngine>();
                AudioEngineConfig config;
                config.Mode = AudioOutputMode::Offline;
                if (auto error = Audio->Init(config))
                    throw std::runtime_error(*error);
                auto layout = AssetEdits.Imports ? AssetEdits.Imports->GetConfig().AudioBusLayout : AssetID {};
                if (args.contains("layout"))
                {
                    Require(bool(AssetRows), "Open the project to select a bus layout");
                    auto match =
                        MatchAssets(AssetRows(), "read", {{"asset", args.at("layout")}, {"type", "AudioBusLayout"}});
                    layout = AssetID::FromString(match[0].at("id").get<std::string>());
                }
                if (layout.IsValid())
                {
                    Require(bool(GameAssets), "Open the project to load the bus layout");
                    auto loaded = GameAssets()->Load<AudioBusLayoutAsset>(layout);
                    if (auto* error = std::get_if<AssetError>(&loaded))
                        throw std::invalid_argument(error->Message);
                    if (auto error = Audio->ApplyBusLayout(std::get<0>(loaded)->GetData()))
                        throw std::invalid_argument(*error);
                }
                scene.SetAudioEngine(Audio.get());
                try
                {
                    Play.Play(scene);
                    if (Play.IsActive())
                        Play.Update(scene, ScenePlaySession::FixedStep);
                    Require(Play.IsActive() && Play.GetFrameCount(), "Play failed. " + Play.GetLastUpdateError());
                    MixStep(Play, scene);
                }
                catch (...)
                {
                    if (Play.IsActive())
                        Play.Stop(scene);
                    scene.SetAudioEngine(nullptr);
                    Audio.reset();
                    throw;
                }
            }
            else
            {
                Require(Play.IsActive(), "Play stopped. Call play_start first");
                if (name == "play_mix")
                    return WithLog(MixRange(Play, scene, Root, args), LogPosition);
                if (name == "play_stop")
                {
                    Play.Stop(scene);
                    scene.SetAudioEngine(nullptr);
                    Audio.reset();
                }
                else if (name == "play_pause")
                    Play.Pause();
                else if (name == "play_resume")
                    Play.Play(scene);
                else
                    Advance(Play, scene, args.value("frames", 1));
            }
            return WithLog(PlayState(Play, Selected), LogPosition);
        }
        if (Play.IsActive() && name != "search" && name != "describe" && name != "list" && name != "uses")
        {
            Require(name == "read" || name == "write" || name == "find" || name == "fields",
                    "Stop Play before " + name);
            Require(args.value("path", "").rfind("Project.", 0) != 0, "Stop Play before accessing project settings");
            SceneHistory transient;
            auto         result =
                ApplyAt(Root, *Documents.at(Selected).Current, transient, name, args, Level, false, AssetRows);
            if (name == "write")
                result["saved"] = false;
            return result;
        }
        if (name == "search" || name == "describe")
        {
            if (Level == OperationAccess::All && !ScriptEngine::IsInitialized() && fs::is_regular_file(assembly))
            {
                auto error = loadScripts();
                if (BuildFailed)
                {
                    if (name == "describe" && args.at("name").get<std::string>().rfind("project.", 0) == 0)
                        throw std::runtime_error(error);
                    auto result = Discover(Catalog(), name, args, true);
                    if (name == "search")
                        result["errors"] = J::array({error});
                    return result;
                }
            }
            return Discover(Catalog(), name, args, Level == OperationAccess::All);
        }
        if (name == "find" && args.contains("asset"))
        {
            auto query     = args;
            query["asset"] = Call("asset", {{"asset", args.at("asset")}}).at("id");
            Require(Documents.count(Selected) != 0, "Open a scene first");
            return Apply(Documents.at(Selected), name, query, Level);
        }
        if (name == "uses")
        {
            std::map<std::string, Scene*> open;
            for (auto& [key, document] : Documents)
                open.emplace(key, document.Current.get());
            return SceneUses(Root, AssetDirectory, open, args, AssetRows, GameAssets ? GameAssets() : nullptr);
        }
        if (name == "asset" || name == "assets" || name == "text" || name == "place")
        {
            if (name == "place" && GameAssets && Documents.count(Selected))
                Documents.at(Selected).Current->SetPrefabAssetManager(GameAssets());
            auto id = args.value("asset", "");
            if (name == "place" && !AssetRows && AssetID::FromString(id).IsValid())
            {
                Require(Documents.count(Selected) != 0, "Open a scene first");
                return Apply(Documents.at(Selected), name, args, Level);
            }
            Require(bool(AssetRows), "Project asset source unavailable");
            auto matches = MatchAssets(AssetRows(), name, args);
            if (name == "assets")
            {
                auto order = [](const J& item) {
                    const auto& type = item.at("type");
                    return std::make_pair(item.at("source_path").get<std::string>(),
                                          type == "Model" ? 0 : type == "StaticMesh" ? 1 : 2);
                };
                std::stable_sort(matches.begin(), matches.end(),
                                 [&](const J& a, const J& b) { return order(a) < order(b); });
                J paging = args;
                if (!paging.contains("limit"))
                    paging["limit"] = 16;
                auto result = Page(paging, "assets", std::move(matches));
                result["remaining"] = result.at("count").get<size_t>() - result.at("offset").get<size_t>() -
                                      result.at("assets").size();
                return result;
            }
            if (name == "asset")
                return matches.at(0);
            if (name == "text")
            {
                auto file = fs::canonical(AssetDirectory / fs::u8path(matches[0].at("source_path").get<std::string>()));
                auto relative = file.lexically_relative(Root);
                Require(!relative.empty() && *relative.begin() != ".." && fs::is_regular_file(file),
                        "Source outside project");
                auto bytes = Contents(file);
                Require(bytes.find('\0') == std::string::npos, "Expected UTF-8 text");
                size_t first = args.value("offset", size_t(0)), limit = args.value("limit", bytes.size()), count = 0,
                       start = bytes.size(), end = bytes.size();
                for (size_t i = 0; i < bytes.size(); ++i)
                    if ((bytes[i] & 0xc0) != 0x80)
                    {
                        if (count == first)
                            start = i;
                        if (count == first + limit)
                            end = i;
                        ++count;
                    }
                J result = {{"text", bytes.substr(start, end - start)},
                            {"count", count},
                            {"offset", first},
                            {"more", end < bytes.size()}};
                result.dump();
                return result;
            }
            auto resolved     = args;
            resolved["asset"] = matches[0].at("id");
            Require(Documents.count(Selected) != 0, "Open a scene first");
            return Apply(Documents.at(Selected), name, resolved, Level);
        }
        if (name == "fields" && args.contains("script"))
            return ScriptFields(Root, args);
        if (name == "components" || name == "fields")
        {
            auto scene = CreateRef<Scene>();
            return Execute(*scene, name, args);
        }
        auto status = [&]() {
            J rows = J::array();
            for (auto& [key, d] : Documents)
                rows.push_back({{"scene", key}, {"dirty", d.Dirty()}});
            return J {{"selected", Selected}, {"documents", rows}};
        };
        if (name == "list")
            return status();
        fs::path    file;
        std::string key;
        if (args.contains("scene"))
        {
            auto relative = fs::u8path(args.at("scene").get<std::string>());
            Require(relative.generic_u8string().find('\0') == std::string::npos && !relative.has_root_path() &&
                        relative.extension() == ".kans" && relative.generic_u8string().find(':') == std::string::npos,
                    "Expected relative .kans path");
            file       = fs::weakly_canonical(Root / relative);
            auto local = file.lexically_relative(Root);
            Require(!local.empty() && *local.begin() != ".." && file.extension() == ".kans", "Scene outside project");
            key = local.generic_u8string();
        }
        if (name == "open" || name == "new")
        {
            if (!Documents.count(key))
            {
                SceneDocument d;
                d.File = file;
                d.New  = name == "new";
                if (d.New)
                {
                    Require(!fs::exists(file), "Scene exists");
                    d.Current = CreateRef<Scene>(file.stem().u8string());
                    d.Current->SetEnvironmentSettings(EnvironmentSettings {});
                }
                else
                {
                    d.Baseline = Contents(file);
                    d.Current  = Checked(SceneSerializer::DeserializeChecked(file));
                    Require(Contents(file) == d.Baseline, "Scene changed during open");
                }

                if (GameAssets)
                    BindScenePrefabs(*d.Current, GameAssets());
                Documents.emplace(key, std::move(d));
            }
            else
                Require(name == "open", "Scene already open");
            Selected    = key;
            auto answer = status();
            if (name == "open")
            {
                auto&       scene = *Documents.at(key).Current;
                const auto& map   = scene.GetEnvironmentSettings().Map;
                if (!map.empty() && !fs::is_regular_file(Root / map))
                    answer["warnings"].push_back("Environment.Map does not exist: " + (Root / map).generic_u8string());
                if (AssetRows)
                {
                    auto ids = scene.GetReferencedAssets();
                    if (!ids.empty())
                    {
                        std::set<std::string>              products;
                        std::map<std::string, std::string> sources;
                        for (const auto& row : AssetRows())
                        {
                            sources[row.at("source_id").get<std::string>()] = row.at("source_path").get<std::string>();
                            products.insert(row.at("id").get<std::string>());
                        }
                        std::set<std::string> missing;
                        for (auto id : ids)
                        {
                            auto source = sources.find(id.GetSourceID().ToString());
                            if (source != sources.end() && !products.count(id.ToString()))
                                missing.insert(source->second);
                        }
                        if (!missing.empty())
                        {
                            J paths = J::array();
                            for (const auto& path : missing)
                                if (paths.size() < 8)
                                    paths.push_back(path);
                            answer["missingAssets"] = {{"count", missing.size()}, {"paths", paths},
                                                       {"hint", "Run assets_import for the missing sources"}};
                        }
                    }
                }
            }
            return answer;
        }
        Require(Documents.count(Selected) != 0, "Open a scene first");
        auto& d = Documents.at(Selected);
        if (ProjectPath(name, args))
            return ApplyAt(Root, *d.Current, d.History, name, args, Level);
        if (name == "close")
        {
            Require(args.value("discard", false) || (!d.Dirty()), "Unsaved changes. Save or specify discard");
            Documents.erase(Selected);
            Selected = Documents.empty() ? "" : Documents.begin()->first;
            return status();
        }
        if (name == "revert")
        {
            Require(fs::weakly_canonical(d.File) == d.File, "Scene path changed");
            auto bytes  = Contents(d.File);
            auto loaded = Checked(SceneSerializer::DeserializeChecked(d.File));
            Require(bytes == Contents(d.File), "Scene changed during revert");
            if (GameAssets)
                BindScenePrefabs(*loaded, GameAssets());
            d.Current = loaded;
            d.ClearHistory();
            d.New      = false;
            d.Baseline = std::move(bytes);
            return status();
        }
        if (name == "save" || name == "save_as")
        {
            if (name == "save")
            {
                file = d.File;
                key  = Selected;
            }
            else
                Require(!Documents.count(key), "Scene already open");
            Require(fs::weakly_canonical(file) == file, "Scene path changed");
            Require((name == "save_as" || d.New) ? !fs::exists(file) :
                                                   (fs::exists(file) && Contents(file) == d.Baseline),
                    "Scene changed on disk or destination exists");
            auto result = SceneSerializer(d.Current).SerializeChecked(file);
            if (auto error = std::get_if<AssetError>(&result))
                throw std::runtime_error(error->Message);
            d.File     = file;
            d.Baseline = Contents(file);
            d.New      = false;
            d.History.MarkSaved();
            if (key != Selected)
            {
                auto item  = Documents.extract(Selected);
                item.key() = key;
                Documents.insert(std::move(item));
                Selected = key;
            }
            return status();
        }
        if (name == "write" || name == "insert" || name == "batch" || name == "prefab_create" ||
            name == "prefab_apply" || name == "prefab_revert")
        {
            AssetEdits.Assets = GameAssets;
            if (GameAssets)
                d.Current->SetPrefabAssetManager(GameAssets());
            return ApplyAt(Root, *d.Current, d.History, name, args, Level, false, AssetRows, {}, &AssetEdits);
        }
        return Apply(d, name, args, Level);
    }
} // namespace Kans
