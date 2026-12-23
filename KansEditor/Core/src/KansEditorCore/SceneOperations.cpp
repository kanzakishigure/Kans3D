#include "SceneOperations.h"
#include <cfloat>
#include <charconv>
#include <fstream>
#include <set>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Physics/PhysicsSerialization.h"
#include "Kans3D/Project/ProjectFile.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/FogFields.h"
#include "Kans3D/Scene/LightFields.h"
#include "Kans3D/Scene/SceneSerializer.h"
#include "Kans3D/Scene/VolumeProfile.h"
#include "ColliderFields.h"
#include "EntityCreation.h"
#include "SceneFieldTypes.h"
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
        Commands Component()
        {
            return {[](Entity e) { e.AddComponent<T>(); },
                    [](Entity e) { e.RemoveComponent<T>(); },
                    [](Entity e) { return e.HasComponent<T>(); },
                    [](Entity dst, Entity src) { dst.SetComponent<T>(src.GetComponent<T>()); },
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
                                    item.SetComponent<T>(*value);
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
                                           BoundsComponent,
                                           AnimatorComponent>;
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
                    commands.Reset = ResetEditorSprite;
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
            return result;
        }
        const CommandMap& Types()
        {
            static const auto types = BuildTypes(AllComponents {});
            return types;
        }
        std::string Id(Entity e) { return std::to_string(uint64_t(e.GetUUID())); }

        size_t          Distance(std::string_view, std::string_view);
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
        std::string Pattern(std::string path)
        {
            if (path.find("CameraComponent.PostProcessOverride.") == 0)
                path = "PostProcess" + path.substr(35);
            std::string        result;
            std::istringstream parts(path);
            for (std::string part; std::getline(parts, part, '.');)
            {
                if (result == "ShapeKeysComponent.Weights" || result == "TimelinePlayerComponent.Bindings" ||
                    result == "MusicSetPlayerComponent.Parameters" ||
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
            auto it = SceneFields::Types.find(path);
            if (it != SceneFields::Types.end())
                return it->second;
            if (path.size() > 2 && path.substr(path.size() - 2) == ".*")
            {
                auto parent = path.substr(0, path.size() - 2);
                if (parent == "RigidBodyComponent.LockAngular" || parent == "RigidBodyComponent.LockLinear")
                    return "boolean";
                auto p = SceneFields::Types.find(parent);
                if (p != SceneFields::Types.end() && p->second != "text")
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
            auto pattern = Pattern(path), kind = Kind(pattern);
            if (auto envelope = ScriptEnvelope(n, pattern); !envelope.is_null())
                return envelope.at("value");
            if (kind == "boolean")
                return n.as<bool>();
            if (kind == "number" || kind == "integer" || kind == "layer mask")
            {
                auto it = SceneFields::Choices.find(pattern);
                if (it != SceneFields::Choices.end())
                    return it->second.at(n.as<int>() - Base(pattern));
                if (kind == "number")
                    return n.as<double>();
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
        size_t Distance(std::string_view a, std::string_view b)
        {
            std::vector<size_t> costs(b.size() + 1);
            for (size_t j = 0; j < costs.size(); ++j)
                costs[j] = j;
            for (char c : a)
            {
                auto diagonal = costs[0]++;
                for (size_t j = 1; j < costs.size(); ++j)
                {
                    auto replace        = diagonal + (c != b[j - 1]);
                    diagonal            = costs[j];
                    auto insertOrDelete = 1 + (costs[j] < costs[j - 1] ? costs[j] : costs[j - 1]);
                    costs[j]            = replace < insertOrDelete ? replace : insertOrDelete;
                }
            }
            return costs.back();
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
            fill("TransformComponent", "Mobility", "Movable");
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
        Node Row(Entity e) { return ExpandedRow(SceneSerializer::SerializeRow(e)); }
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
            return root;
        }
        Ref<Scene> Checked(std::variant<Ref<Scene>, AssetError> result)
        {
            if (auto error = std::get_if<AssetError>(&result))
                throw std::invalid_argument(error->Message);
            return std::get<Ref<Scene>>(result);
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
            if (pattern == "RigidBodyComponent.Mass")
            {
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
            if (kind == "layer mask")
                range(0, UINT32_MAX);
            if (pattern.size() > 6 && pattern.substr(pattern.size() - 6) == ".Layer")
                range(0, 31);
            if (pattern == "AudioSourceComponent.Pan")
                range(-1, 1);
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
            auto file =
                root /
                "Scripts/obj/KansSources/KansScriptCore.Generators/Kans.Generators.ScriptGenerator/ScriptFields.g.cs";
            std::ifstream input(file);
            Require(input.good(), "Build scripts to generate field metadata");
            J           rows = J::array();
            std::string line;
            while (std::getline(input, line))
            {
                auto marker = line.find("//");
                if (marker == std::string::npos)
                    continue;
                auto row = J::parse(line.substr(marker + 2));
                if (row.at("class") == args.at("script"))
                    rows.push_back(std::move(row));
            }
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
                Require(level == OperationAccess::Run || op["access"] != "run", "Operation requires --access all");
                Require(args.is_object(), "Expected object");
                auto& schema = op["schema"];
                for (auto& key : schema["required"])
                    Require(args.contains(key.get<std::string>()), "Missing " + key.dump());
                for (auto& [key, v] : args.items())
                {
                    if (!schema["properties"].contains(key))
                    {
                        J keys = J::array();
                        for (auto& [k, x] : schema.at("properties").items())
                            keys.push_back(k);
                        throw std::invalid_argument("Unknown argument " + key + " for " + name + Suggest(key, keys));
                    }
                    auto type = schema["properties"][key].value("type", "");
                    Require(type.empty() || type == v.type_name() ||
                                (type == "integer" && v.is_number_integer() && v >= 0 &&
                                 v <= ((key == "offset" || key == "limit") ? 67108864 : 65535)),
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
                return actual.get<float>() == requested.get<float>();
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
            Location(Scene& scene, Entity e) : Transform(e.GetComponent<TransformComponent>())
            {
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
        };
        Change RememberMove(Scene& scene, Entity e)
        {
            return [id = e.GetUUID(), location = Location(scene, e)](Scene& current) mutable {
                auto     item = current.GetEntityByUUID(id);
                Location other(current, item);
                current.SetParent(
                    item, current.GetEntityByUUID(location.Parent), current.GetEntityByUUID(location.Before), false);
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
                    current.SetParent(
                        live, current.GetEntityByUUID(where.Parent), current.GetEntityByUUID(where.Before), false);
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
        J Execute(Scene&             scene,
                  const std::string& op,
                  const J&           a,
                  Journal*           journal = nullptr,
                  std::vector<UUID>* touched = nullptr)
        {
            std::string path = a.value("path", ""), component = a.value("component", ""), name = a.value("name", "");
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
                    {"AimConstraintComponent", "Rotate toward weighted targets."},
                    {"AreaLightComponent", "Emit light from a rectangle or disc."},
                    {"AudioListenerComponent", "Receive spatial sound."},
                    {"AudioReverbZoneComponent", "Blend reverb inside a box or sphere."},
                    {"AudioSourceComponent", "Play a clip, event or generated sound."},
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
                    Types().at(component).Add(e);
                }
                auto row = Row(e);
                return Describe(Value(Field(row, component), component), "." + component);
            }
            auto visit = [&](auto&& self, Entity e, std::string prefix, auto& fn) -> void {
                auto full = prefix + "/" + e.GetComponent<TagComponent>().Tag;
                fn(e, full);
                for (auto child : scene.GetChildren(e))
                    self(self, child, full, fn);
            };
            auto walk = [&](auto fn) {
                for (auto root : scene.GetRootEntities())
                    visit(visit, root, "", fn);
            };
            auto resolve = [&](std::string ref) {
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
                walk([&](Entity e, const std::string& full) {
                    if (ref == Id(e) || ref == full || ref == e.GetComponent<TagComponent>().Tag)
                    {
                        match = e;
                        ++count;
                    }
                });
                Require(count == 1, (count ? "Ambiguous entity " : "Unknown entity ") + ref);
                return match;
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
                walk([&](Entity e, const std::string& full) {
                    auto tag = e.GetComponent<TagComponent>().Tag;
                    if (tag.find(a.value("tag", "")) == std::string::npos ||
                        lower(tag).find(name) == std::string::npos || (!path.empty() && full != path))
                        return;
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
                return {{"id", Id(e)}, {"old", nullptr}, {"new", {{"name", name}, {"kind", kind}}}};
            }
            if (op == "place")
            {
                auto id = AssetID::FromString(a.at("asset").get<std::string>());
                Require(id.IsValid(), "Expected prefab product id");
                auto parent   = optional("parent");
                auto instance = scene.InstantiatePrefab(id, {}, parent ? parent.GetUUID() : UUID(0));
                Require(bool(instance), "Could not instantiate prefab");
                if (journal)
                    journal->push_back(RememberBranch(scene, instance, *touched, false));
                return {{"id", Id(instance)}, {"old", nullptr}, {"new", id.ToString()}};
            }
            if (op == "uses")
            {
                auto id    = a.at("asset").get<std::string>();
                J    paths = J::array();
                auto scan  = [&](auto&& self, const Node& node, std::string location) -> void {
                    if (node.IsMap())
                    {
                        for (auto pair : node)
                            self(self, pair.second, location + "." + pair.first.Scalar());
                    }
                    else if (node.IsSequence())
                    {
                        for (size_t i = 0; i < node.size(); i++)
                            self(self, node[i], location + "." + std::to_string(i));
                    }
                    else if (node.IsScalar() && node.Scalar() == id &&
                             Kind(Pattern(location.substr(location.find('.') + 1))).find("asset:") == 0)
                        paths.push_back(location);
                };
                auto root = SceneSerializer::SerializeNode(scene);
                for (auto item : root["Entities"])
                    scan(scan, item, item["Entity"].Scalar());
                root.remove("Entities");
                scan(scan, root, "scene");
                return {{"references", paths}};
            }
            auto e = optional("entity");
            if (op == "overrides" || op == "revert_override")
            {
                Require(e && e.HasComponent<PrefabInstanceComponent>(), "Expected prefab instance root");
                auto values = [&]() {
                    return Value(Row(e)["PrefabInstanceComponent"]["Overrides"], "PrefabInstanceComponent.Overrides");
                };
                auto previous = values();
                if (op == "overrides")
                    return {{"overrides", previous}};
                auto nodeKey = a.at("key").get<std::string>();
                Require(e.GetComponent<PrefabInstanceComponent>().Overrides.count(nodeKey) != 0,
                        "Unknown override key");
                scene.ClearPrefabOverride(e, nodeKey);
                return {{"old", previous}, {"new", values()}};
            }
            if (op == "read" || op == "write" || op == "insert" || op == "erase" || op == "reorder")
            {
                auto row = e ? Row(e) : Settings(scene);
                if (op == "read")
                {
                    auto read = [&](const std::string& p) { return Value(Field(row, p), p); };
                    if (a.contains("paths"))
                    {
                        Require(path.empty(), "Specify path or paths");
                        J fields = J::object();
                        for (auto& p : a.at("paths"))
                        {
                            auto k    = p.get<std::string>();
                            fields[k] = read(k);
                        }
                        return {{"value", fields}};
                    }
                    J result = read(path);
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
                auto node = Field(row, path);

                J    old = Value(node, path), next = old;
                auto rule    = Describe(old, "." + path);
                auto pattern = Pattern(path);
                if (op == "write")
                {
                    next = a.at("value");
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
                        Require(next.is_string(), path + " expects entity id, name or hierarchy path");
                        if (next != "0")
                        {
                            auto target = resolve(next.get<std::string>());
                            auto needed = rule.at("component").get<std::string>();
                            Require(Lookup(needed).Has(target), path + " requires " + needed);
                            next = Id(target);
                        }
                    }
                    Require(old.type() == next.type() || (old.is_number() && next.is_number()) ||
                                (rule["type"] == "integer" && (old.is_null() || next.is_null())),
                            path + " expects " + rule["type"].get<std::string>());
                }
                else if (next.is_array())
                {
                    auto index = a.at("index").get<size_t>();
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
                            auto to = a.at("to").get<size_t>();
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

                if (Equivalent(old, next))
                    return {{"old", old}, {"new", old}};
                if (auto envelope = ScriptEnvelope(node, pattern); !envelope.is_null())
                {
                    envelope["value"] = next;
                    node              = envelope.dump();
                }
                else if (rule.contains("firstIndex"))
                {
                    auto& options = rule.at("choices");
                    int   ordinal =
                        int(std::find(options.begin(), options.end(), next) - options.begin()) + Base(pattern);
                    if (pattern == "MotionColliderComponent.Shape.Type")
                    {
                        MotionColliderComponent collider;
                        switch (ordinal)
                        {
                            case 1:
                                collider.Shape = Physics::Capsule {};
                                break;
                            case 2:
                                collider.Shape = Physics::Plane {};
                                break;
                            case 3:
                                collider.Shape = Physics::Box {};
                                break;
                        }
                        row[top]["Shape"] = PhysicsYaml::Encode(collider)["Shape"];
                    }
                    else
                        node = ordinal;
                }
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
                        for (auto k : {"Entity", "TagComponent", "TransformComponent", top.c_str()})
                            edit[k] = row[k];
                        if (top == "TransformComponent" && path != "TransformComponent.Mobility" &&
                            path != "TransformComponent.Matrix")
                            edit[top].remove("Matrix");
                        root["Entities"].push_back(edit);
                    }
                    else
                        root = row;
                    auto candidate = Checked(SceneSerializer::DeserializeNodeChecked(root, true));
                    auto source    = e ? candidate->GetEntityByUUID(e.GetUUID()) : Entity {};
                    auto actual    = Value(Field(e ? Row(source) : Settings(*candidate), path), path);
                    Require(Equivalent(actual, next), "Value would change to " + actual.dump());
                    if (e)
                    {
                        auto& commands = Lookup(top);
                        Require(commands.Has(source), "Decoder omitted " + top);
                        if (journal && op == "write" && top != "ScriptComponent" &&
                            ((old.is_primitive() && actual.is_primitive()) || Kind(pattern) == "vector" ||
                             Kind(pattern) == "colour"))
                        {
                            journal->emplace_back(SceneHistory::FieldChange {
                                [id = Id(e), path, value = old, expected = actual](Scene& current) mutable {
                                    J input = {{"entity", id}, {"path", path}};
                                    Require(Equivalent(Execute(current, "read", input).at("value"), expected),
                                            path + " changed");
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
            else if (op == "add" || op == "remove" || op == "reset")
            {
                auto& type = Lookup(component);
                if (op == "add" && component == "GeometryCacheComponent")
                    Require(e.HasComponent<MeshComponent>(), "GeometryCacheComponent requires MeshComponent");
                Require(Types().count(component) != 0 || (op == "reset" && component == "TransformComponent"),
                        "Required component " + component);
                Require(op != "reset" || type.Reset, "Inspector does not offer reset for " + component);
                if (e.HasComponent<PrefabOwnedComponent>())
                {
                    Require(op != "remove" || (component != "MeshComponent" && component != "PrefabInstanceComponent"),
                            "Cannot remove generated prefab data");
                    Require(op != "add" || component != "EditableMeshComponent",
                            "Cannot add editable mesh to prefab part");
                }
                Require(type.Has(e) == (op != "add"), "Component already present or missing: " + component);
                if (journal)
                    journal->push_back(type.Remember(e));
                if (op == "reset")
                    type.Reset(e);
                else if (op == "remove")
                    type.Remove(e);
                else
                    type.Add(e);
            }
            else
                throw std::invalid_argument("Unsupported step " + op);
            return {{"old", old}, {"new", summary(scene.GetEntityByUUID(UUID(std::stoull(id))))}, {"id", id}};
        }
    } // namespace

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
        static const J catalog = J::parse(R"ops([
{"name":"search","description":"Find operations","access":"read","schema":{"type":"object","properties":{"query":{"type":"string"}},"required":[],"additionalProperties":false}},
{"name":"describe","description":"Show one operation","access":"read","schema":{"type":"object","properties":{"name":{"type":"string"}},"required":["name"],"additionalProperties":false}},
{"name":"new","description":"Start an empty scene","access":"edit","schema":{"type":"object","properties":{"scene":{"type":"string"}},"required":["scene"],"additionalProperties":false}},
{"name":"open","description":"Load or select a scene","access":"read","schema":{"type":"object","properties":{"scene":{"type":"string"}},"required":["scene"],"additionalProperties":false}},
{"name":"list","description":"List documents and unsaved state","access":"read","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"close","description":"Close current scene","access":"read","schema":{"type":"object","properties":{"discard":{"type":"boolean"}},"required":[],"additionalProperties":false}},
{"name":"save","description":"Persist current scene","access":"edit","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"save_as","description":"Save to an unused path","access":"edit","schema":{"type":"object","properties":{"scene":{"type":"string"}},"required":["scene"],"additionalProperties":false}},
{"name":"revert","description":"Reload from disk","access":"edit","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"undo","description":"Undo last step","access":"edit","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"redo","description":"Redo last undone step","access":"edit","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"history","description":"List steps. Page undo and redo independently.","access":"read","schema":{"type":"object","properties":{"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":[],"additionalProperties":false}},
{"name":"find","description":"Match entities by substring, exact path, component and position bounds. Page with offset and limit.","access":"read","schema":{"type":"object","properties":{"name":{"type":"string"},"path":{"type":"string"},"component":{"type":"string"},"lower":{"type":"array"},"upper":{"type":"array"},"tag":{"type":"string"},"asset":{"type":"string"},"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":[],"additionalProperties":false}},
{"name":"read","description":"Read entity or scene fields. Page direct children.","access":"read","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"depth":{"type":"integer"},"paths":{"type":"array","items":{"type":"string"}},"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":[],"additionalProperties":false}},
{"name":"components","description":"List addable components and creation presets","access":"read","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"fields","description":"Describe component defaults, scene settings or a built script class","access":"read","schema":{"type":"object","properties":{"component":{"type":"string"},"script":{"type":"string"}},"required":[],"additionalProperties":false}},
{"name":"create","description":"Create empty entity or preset","access":"edit","schema":{"type":"object","properties":{"name":{"type":"string"},"kind":{"type":"string"},"parent":{"type":"string"}},"required":["name"],"additionalProperties":false}},
{"name":"delete","description":"Delete subtree","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"}},"required":["entity"],"additionalProperties":false}},
{"name":"duplicate","description":"Duplicate subtree","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"}},"required":["entity"],"additionalProperties":false}},
{"name":"move","description":"Reparent or reorder","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"parent":{"type":"string"},"before":{"type":"string"},"keepWorld":{"type":"boolean"}},"required":["entity"],"additionalProperties":false}},
{"name":"active","description":"Set active state","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"value":{"type":"boolean"}},"required":["entity","value"],"additionalProperties":false}},
{"name":"rename","description":"Change tag","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"name":{"type":"string"}},"required":["entity","name"],"additionalProperties":false}},
{"name":"add","description":"Add component","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"component":{"type":"string"}},"required":["entity","component"],"additionalProperties":false}},
{"name":"remove","description":"Remove component","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"component":{"type":"string"}},"required":["entity","component"],"additionalProperties":false}},
{"name":"reset","description":"Restore component defaults","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"component":{"type":"string"}},"required":["entity","component"],"additionalProperties":false}},
{"name":"write","description":"Set dotted field or indexed element","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"value":{}},"required":["path","value"],"additionalProperties":false}},
{"name":"insert","description":"Insert list element or map entry","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"index":{},"value":{}},"required":["path","index","value"],"additionalProperties":false}},
{"name":"erase","description":"Erase list element or map entry","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"index":{}},"required":["path","index"],"additionalProperties":false}},
{"name":"reorder","description":"Move list element","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"index":{},"to":{"type":"integer"}},"required":["path","index","to"],"additionalProperties":false}},
{"name":"batch","description":"Atomic edits with optional as alias referenced as $alias","access":"edit","schema":{"type":"object","properties":{"steps":{"type":"array"}},"required":["steps"],"additionalProperties":false}},
{"name":"place","description":"Instantiate prefab by asset id or unambiguous source name","access":"edit","schema":{"type":"object","properties":{"asset":{"type":"string"},"parent":{"type":"string"}},"required":["asset"],"additionalProperties":false}},
{"name":"overrides","description":"List prefab overrides","access":"read","schema":{"type":"object","properties":{"entity":{"type":"string"}},"required":["entity"],"additionalProperties":false}},
{"name":"revert_override","description":"Revert a prefab node","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"key":{"type":"string"}},"required":["entity","key"],"additionalProperties":false}},
{"name":"asset","description":"Resolve a unique product by ID, path or name. A write or insert can use a value object containing only asset for this lookup.","access":"read","schema":{"type":"object","properties":{"type":{"type":"string"},"asset":{"type":"string"}},"required":["asset"],"additionalProperties":false}},
{"name":"assets","description":"Search project products by name and type. Page with offset and limit.","access":"read","schema":{"type":"object","properties":{"name":{"type":"string"},"type":{"type":"string"},"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":[],"additionalProperties":false}},
{"name":"uses","description":"Find product references in open documents and saved project scenes. Page with offset and limit.","access":"read","schema":{"type":"object","properties":{"asset":{"type":"string"},"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":["asset"],"additionalProperties":false}},
{"name":"text","description":"Read UTF-8 source asset. Page by Unicode character.","access":"read","schema":{"type":"object","properties":{"asset":{"type":"string"},"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":["asset"],"additionalProperties":false}}
])ops");
        return catalog;
    }
    SceneOperations::SceneOperations(fs::path root, OperationAccess level) : Root(fs::canonical(root)), Level(level) {}
    Ref<Scene> SceneOperations::Preview() const
    {
        Require(Documents.count(Selected) != 0, "Open a scene first");
        auto result = CreateRef<Scene>();
        result->Restore(Documents.at(Selected).Current->Capture());
        return result;
    }
    J SceneOperations::Apply(SceneDocument& d, const std::string& name, const J& args, OperationAccess level)
    {
        return Apply(*d.Current, d.History, name, args, level);
    }

    static J ApplyAt(const fs::path&    root,
                     Scene&             scene,
                     SceneHistory&      history,
                     const std::string& name,
                     const J&           args,
                     OperationAccess    level)
    {
        auto definition = Check(name, args, level);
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
        if (definition["access"] == "read" && !ProjectPath(name, args))
            return Execute(scene, name, args);
        auto local = [](const std::string& op, const J& a) {
            if (ProjectPath(op, a))
                return true;
            if (op == "create" || op == "place" || op == "delete" || op == "duplicate" || op == "move")
                return true;
            return (a.contains("entity") || a.value("path", "").find("Environment.") == 0 ||
                    a.value("path", "").find("PostProcess.") == 0) &&
                   (op == "write" || op == "insert" || op == "erase" || op == "reorder" || op == "add" ||
                    op == "remove" || op == "reset" || op == "rename" || op == "active");
        };
        bool granular = local(name, args);
        if (name == "batch")
            granular = std::all_of(args.at("steps").begin(), args.at("steps").end(), [&](auto& step) {
                return local(step.value("op", ""), step);
            });
        Journal       changes;
        auto          journal = granular ? &changes : nullptr;
        SceneSnapshot before;
        if (!granular)
            before = scene.Capture();
        std::vector<UUID>        ids;
        std::vector<std::string> fields;
        bool                     structural = false;
        auto                     run        = [&](const std::string& op, const J& input) {
            J row;
            if (ProjectPath(op, input))
            {
                Require(granular, "Cannot combine settings with snapshot operations");
                if (!project)
                    project.emplace(root);
                row = project->Edit(op, input);
            }
            else
                row = Execute(scene, op, input, journal, granular ? &ids : nullptr);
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
                J                                  rows = J::array();
                std::map<std::string, std::string> refs;
                for (auto step : args.at("steps"))
                {
                    auto op = step.at("op").get<std::string>();
                    step.erase("op");
                    auto alias = step.value("as", "");
                    step.erase("as");
                    for (auto key : {"entity", "parent", "before", "value"})
                        if (step.contains(key) && step[key].is_string())
                        {
                            auto s = step[key].get<std::string>();
                            if (refs.count(s) && (std::string_view(key) != "value" ||
                                                  SceneOperations::EntityReference(step.value("path", ""))))
                                step[key] = refs.at(s);
                        }
                    Check(op, step, level);
                    auto row = run(op, step);
                    if (!alias.empty())
                        Require(refs.emplace("$" + alias, row.at("id").get<std::string>()).second, "Duplicate alias");
                    rows.push_back(row);
                }
                result = {{"results", rows}};
            }
            else
                result = run(name, args);
            if (project)
                project->Commit(changes);
            if (!granular || !changes.empty())
            {
                scene.CapturePrefabOverrides();
                auto label = "AI " + name;
                if (name == "rename" || name == "create")
                    label += " " + args.at("name").get<std::string>().substr(0, 80);
                else if (name == "delete" || name == "duplicate" || name == "move")
                    label += " " + args.at("entity").get<std::string>().substr(0, 80);
                if (name == "batch")
                    label += " (" + std::to_string(args.at("steps").size()) + " edits)";
                else if (name != "rename" && !fields.empty() && fields.front() != name)
                    label += " " + fields.front();
                history.RecordTool(scene, label, fields, changes, ids, before, structural);
            }
            return result;
        }
        catch (...)
        {
            if (!granular)
                scene.Restore(before);
            for (auto it = changes.rbegin(); it != changes.rend(); ++it)
                (*it)(scene);
            throw;
        }
    }
    J SceneOperations::Apply(Scene&             scene,
                             SceneHistory&      history,
                             const std::string& name,
                             const J&           args,
                             OperationAccess    level)
    {
        return ApplyAt(KansFileSystem::GetProjectRoot(), scene, history, name, args, level);
    }

    J SceneOperations::Call(const std::string& name, const J& args)
    {
        Check(name, args, Level);
        if (name == "search" || name == "describe")
        {
            J rows = J::array();
            for (auto& op : Catalog())
            {
                if (name == "describe")
                {
                    if (op["name"] == args.at("name"))
                        return op;
                }
                else if (op["name"].get<std::string>().find(args.value("query", "")) != std::string::npos ||
                         op["description"].get<std::string>().find(args.value("query", "")) != std::string::npos)
                    rows.push_back(
                        {{"name", op["name"]}, {"description", op["description"]}, {"access", op["access"]}});
            }
            Require(name == "search", "Unknown operation. Call search");
            return {{"operations", rows}};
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
            auto id = args.at("asset").get<std::string>();
            if (!AssetID::FromString(id).IsValid())
                id = Call("asset", {{"asset", id}}).at("id").get<std::string>();
            Require(AssetID::FromString(id).IsValid(), "Expected imported product id");
            J    usages = J::array(), errors = J::array();
            auto collect = [&](const std::string& scenePath, Scene& scene) {
                auto found = Execute(scene, "uses", {{"asset", id}});
                for (auto& path : found.at("references"))
                    usages.push_back({{"scene", scenePath}, {"path", path}});
            };
            for (auto& [scenePath, document] : Documents)
                collect(scenePath, *document.Current);
            if (!AssetDirectory.empty() && fs::exists(AssetDirectory))
                for (const auto& entry : fs::recursive_directory_iterator(AssetDirectory))
                {
                    if (entry.path().extension() != ".kans" || !entry.is_regular_file())
                        continue;
                    auto file     = fs::canonical(entry.path());
                    auto relative = file.lexically_relative(Root);
                    if (relative.empty() || *relative.begin() == "..")
                        continue;
                    auto key = relative.generic_u8string();
                    if (Documents.count(key))
                        continue;
                    auto result = SceneSerializer::DeserializeChecked(file);
                    if (auto failure = std::get_if<AssetError>(&result))
                        errors.push_back({{"scene", key}, {"error", failure->Message}});
                    else
                        collect(key, *std::get<Ref<Scene>>(result));
                }
            auto page      = Page(args, "references", std::move(usages));
            page["errors"] = errors;
            return page;
        }
        if (name == "asset" || name == "assets" || name == "text" || name == "place")
        {
            auto id = args.value("asset", "");
            if (name == "place" && !AssetRows && AssetID::FromString(id).IsValid())
            {
                Require(Documents.count(Selected) != 0, "Open a scene first");
                return Apply(Documents.at(Selected), name, args, Level);
            }
            Require(bool(AssetRows), "Project asset source unavailable");
            auto                  products = AssetRows();
            J                     matches  = J::array();
            std::set<std::string> sources;
            for (auto& item : products)
            {
                if (args.contains("type") && args.at("type") != item.at("type"))
                    continue;
                auto source = item.at("source_path").get<std::string>();
                auto path   = fs::u8path(source);
                if (name == "assets")
                {
                    if (source.find(args.value("name", "")) != std::string::npos &&
                        (!args.contains("type") || args.at("type") == item.at("type")))
                        matches.push_back(item);
                }
                else if (id == source || id == item.at("id") || id == item.at("source_id") ||
                         id == path.filename().u8string() || id == path.stem().u8string())
                {
                    if (name == "text" && !sources.insert(source).second)
                        continue;
                    matches.push_back(item);
                }
            }
            if (name == "place")
                matches.erase(
                    std::remove_if(matches.begin(), matches.end(), [](auto& v) { return v.at("type") != "Model"; }),
                    matches.end());
            if (name == "assets")
                return Page(args, "assets", std::move(matches));
            Require(matches.size() == 1, "Unknown or ambiguous asset " + id + ". Call assets and specify an id");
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

                Documents.emplace(key, std::move(d));
            }
            else
                Require(name == "open", "Scene already open");
            Selected = key;
            return status();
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
        if (name == "write" || name == "insert" || name == "batch")
        {
            auto normalized = args;
            auto prepare    = [&](const std::string& operation, J& step) {
                if (operation == "place" && step.contains("asset") && AssetRows)
                {
                    auto item     = Call("asset", {{"asset", step.at("asset")}, {"type", "Model"}});
                    step["asset"] = item.at("id");
                }
                if ((operation == "write" || operation == "insert") && step.contains("value"))
                {
                    auto& v = step.at("value");

                    auto path    = Pattern(step.value("path", ""));
                    auto type    = Kind(path + (operation == "insert" ? ".*" : ""));
                    auto product = [&](J& value, const std::string& expected) {
                        if (value.is_object() && value.contains("asset"))
                            value = J(value.at("asset"));
                        if (!value.is_string() || value == "" || value == AssetID {}.ToString())
                            return;
                        if (!AssetRows && AssetID::FromString(value.get<std::string>()).IsValid())
                            return;
                        auto item = Call("asset", {{"asset", value}, {"type", expected}});
                        Require(item.at("type") == expected, path + " expects " + expected);
                        value = item.at("id");
                    };
                    if (type.find("asset:") == 0)
                        product(v, type.substr(6));
                    else if (v.is_array() && Kind(path + ".*").find("asset:") == 0)
                        for (auto& value : v)
                            product(value, Kind(path + ".*").substr(6));
                    else if (v.is_object() && v.size() == 1 && v.contains("asset"))
                        v = Call("asset", v).at("id");
                }
            };
            if (name == "batch")
                for (auto& step : normalized.at("steps"))
                    prepare(step.at("op").get<std::string>(), step);
            else
                prepare(name, normalized);
            return ApplyAt(Root, *d.Current, d.History, name, normalized, Level);
        }
        return Apply(d, name, args, Level);
    }
} // namespace Kans
