#include "kspch.h"
#include "SceneAssetReferences.h"
#include <yaml-cpp/yaml.h>
#include "Kans3D/Script/ScriptEngine.h"
#include "../../../vendor/json/single_include/nlohmann/json.hpp"
#include "ComponentRegistry.h"
#include "SceneAssetFields.h"
#include "SceneSerializer.h"

namespace Kans
{
    void ValidateSceneGraph(const YAML::Node& document)
    {
        // Aliases share identity. Bound visits as well as depth so a DAG cannot
        // expand into unbounded work, even if it contains no cycle.
        std::vector<YAML::Node> path;
        size_t                  visits = 0;
        auto                    visit  = [&](auto&& self, const YAML::Node& node) -> void {
            if (++visits > 4 * 1024 * 1024 || path.size() > 256)
                throw std::runtime_error("Scene document is too large or too deeply nested");
            if (!node.IsMap() && !node.IsSequence())
                return;
            for (const auto& parent : path)
                if (node.is(parent))
                    throw std::runtime_error("Scene document contains a cyclic alias");
            path.push_back(node);
            if (node.IsMap())
                for (const auto& pair : node)
                {
                    self(self, pair.first);
                    self(self, pair.second);
                }
            else
                for (const auto& child : node)
                    self(self, child);
            path.pop_back();
        };
        visit(visit, document);
    }

    std::set<AssetID> CollectSceneAssetReferences(const Scene& scene)
    {
        KANS_PROFILE_SCOPE("Collect scene asset references");
        return CollectSceneAssetReferences(SceneSerializer::SerializeNode(scene, true));
    }

    std::set<AssetID> CollectSceneAssetReferences(const YAML::Node& document)
    {
        std::set<AssetID> references;
        VisitSceneReferences(document, [&](const SceneReference& ref) { references.insert(ref.ID); });
        return references;
    }

    namespace
    {
        using Json = nlohmann::ordered_json;
        template<class Visitor>
        void ScriptAssets(const Json& value, const std::string& location, const Visitor& visit, unsigned depth = 0)
        {
            if (depth > 256)
                throw std::runtime_error(location + " is too deeply nested");
            if (value.is_object() && value.contains("$asset"))
                visit(value.at("$asset").get<std::string>(), location);
            if (value.is_structured())
                for (const auto& item : value.items())
                    ScriptAssets(item.value(), location + "." + item.key(), visit, depth + 1);
        }
    } // namespace

    void VisitStoredScriptAssets(const std::string& value, const std::function<void(const std::string&)>& visit)
    {
        ScriptAssets(Json::parse(value), "Script field", [&](const std::string& text, const std::string&) {
            if (AssetID::FromString(text).IsValid())
                visit(text);
        });
    }

    SceneReferenceSummary
    VisitSceneReferences(const YAML::Node& document, const SceneReferenceVisitor& visit, SceneReferenceMode mode)
    {
        const bool exporting = mode == SceneReferenceMode::Export;
        ValidateSceneGraph(document);
        SceneReferenceSummary summary;
        SceneReference        ref;
        const auto            emit = [&](const std::string& text, const std::string& location) {
            ref.ID    = AssetID::FromString(text);
            ref.Field = location;
            if (ref.ID.IsValid())
                visit(ref);
            else if (exporting && !text.empty() && text != AssetID {}.ToString())
                summary.Errors.push_back(ref.Name + " " + ref.Entity + " " + location + ": Invalid asset ID " + text);
        };
        const auto field = [&](auto&&            self,
                               const YAML::Node& node,
                               std::string_view  path,
                               std::string       location = "",
                               AssetType         type     = AssetType::None) -> void {
            if (!node)
                return;
            if (node.IsSequence())
            {
                if (path == "*")
                    path = {};
                else if (path.substr(0, 2) == "*.")
                    path.remove_prefix(2);
                for (size_t i = 0; i < node.size(); ++i)
                    self(self, node[i], path, location + "." + std::to_string(i), type);
            }
            else if (path.empty() && node.IsScalar())
            {
                ref.Type = type;
                emit(node.Scalar(), location);
            }
            else if (node.IsMap() && !path.empty())
            {
                const auto        dot = path.find('.');
                const std::string key(path.substr(0, dot));
                self(self,
                     node[key],
                     dot == std::string_view::npos ? std::string_view {} : path.substr(dot + 1),
                     location.empty() ? key : location + "." + key,
                     type);
            }
        };
        const auto script = [&](const Json& value, const std::string& location) {
            ref.Type = AssetType::None;
            ScriptAssets(value, location, emit);
        };
        const auto stored = [&](const std::string& text, const std::string& location) {
            if (text.empty())
                return;
            const auto value = Json::parse(text, nullptr, false);
            if (value.is_discarded())
            {
                const auto error = ref.Name + " " + ref.Entity + " " + location + " has invalid JSON";
                if (mode == SceneReferenceMode::ValidatePrefab)
                    throw std::runtime_error(error);
                if (exporting)
                    summary.Errors.push_back(error);
                return;
            }
            script(value, location);
        };
        const auto deformation = [&](const YAML::Node&  settings,
                                     const std::string& prefix = "MeshComponent.Deformation") {
            for (auto path : {"BlendTexture", "Stack.MaskTexture", "Stack.Shader"})
                field(field,
                      settings,
                      path,
                      prefix,
                      std::string_view(path) == "Stack.Shader" ? AssetType::Shader : AssetType::Texture);
        };
        const auto legacy = [&](const YAML::Node& model, const std::string& prefix = "ProductModelComponent") {
            for (auto path : {"Model", "Overrides.Authored", "Overrides.Replacement"})
                field(field,
                      model,
                      path,
                      prefix,
                      std::string_view(path) == "Model" ? AssetType::Model : AssetType::Material);
        };
        const auto row = [&](auto&& self, const YAML::Node& node) -> void {
            if (!node || !node.IsMap())
                return;
            if (node["TextComponent"])
                summary.HasText = true;
            // Each plugin serializes its own YAML or JSON document into a string.
            if (const YAML::Node plugins = node["PluginComponents"]; plugins && plugins.IsMap())
                for (const auto& entry : plugins)
                {
                    const auto& components = ComponentRegistry::Runtime().Entries();
                    const auto  component =
                        std::find_if(components.begin(), components.end(), [&](const ComponentEntry& item) {
                            return item.Name == entry.first.Scalar();
                        });
                    if (component == components.end() || !component->Deserialize)
                    {
                        if (exporting)
                            throw std::runtime_error(ref.Name + " " + ref.Entity + " unavailable plugin component " +
                                                     entry.first.Scalar());
                        continue;
                    }
                    if (component->AssetFields.empty())
                        continue;
                    const YAML::Node payload =
                        entry.second.IsScalar() ? YAML::Load(entry.second.Scalar()) : entry.second;
                    ValidateSceneGraph(payload);
                    for (const auto& path : component->AssetFields)
                        field(field, payload, path, "PluginComponents." + component->Name);
                }
            if (const YAML::Node scripts = node["ScriptComponent"]; scripts && scripts.IsMap())
            {
                YAML::Node entries = scripts["Entries"];
                if (scripts["ClassName"])
                {
                    entries.reset(YAML::Node(YAML::NodeType::Sequence));
                    entries.push_back(scripts);
                }
                if (entries && entries.IsSequence())
                    for (const YAML::Node entry : entries)
                    {
                        const auto                         name   = entry["ClassName"].as<std::string>("");
                        const auto                         prefix = "ScriptComponent." + name + ".";
                        std::map<std::string, std::string> fields;
                        if (entry["Fields"])
                            fields = entry["Fields"].as<decltype(fields)>();
                        if (exporting && ScriptEngine::IsInitialized() && !name.empty())
                        {
                            const auto rows = Json::parse(
                                ScriptEngine::Fields(
                                    0, entry["InstanceID"].as<uint64_t>(1), name, Json(fields).dump().c_str()),
                                nullptr,
                                false);
                            if (rows.is_array())
                            {
                                for (const auto& item : rows)
                                    if (item.contains("authored"))
                                        script(item.at("authored"), prefix + item.at("name").get<std::string>());
                                continue;
                            }
                        }
                        summary.StoredScriptsOnly = true;
                        for (const auto& [key, text] : fields)
                            stored(text, prefix + key);
                    }
            }
            for (const auto& item : SceneFields::Assets)
                field(field, node, item.Path, {}, item.Type);
            for (const auto& item : std::initializer_list<SceneFields::AssetField> {
                     {"UIScreen.UI", AssetType::UI},
                     {"UIWorld.UI", AssetType::UI},
                     {"AnimatorComponent.InlineController.motions.clip", AssetType::AnimationClip},
                     {"AnimatorComponent.InlineController.motions.profile", AssetType::RetargetProfile},
                     {"CharacterControllerComponent.Material.Asset", AssetType::PhysicsMaterial},
                     {"IrradianceVolumeComponent.Baked", AssetType::Texture},
                     {"ReflectionProbeComponent.Baked", AssetType::Texture}})
                field(field, node, item.Path, {}, item.Type);
            if (const auto mesh = node["MeshComponent"]; mesh && mesh.IsMap())
                deformation(mesh["Deformation"]);
            if (const auto camera = node["CameraComponent"]; camera && camera.IsMap())
                for (const auto& item : SceneFields::Assets)
                {
                    const std::string_view     path   = item.Path;
                    constexpr std::string_view prefix = "PostProcess.";
                    if (path.substr(0, prefix.size()) == prefix)
                        field(field,
                              camera["PostProcessOverride"],
                              path.substr(prefix.size()),
                              "CameraComponent.PostProcessOverride",
                              item.Type);
                }
            legacy(node["ProductModelComponent"]);
            if (const auto prefab = node["PrefabInstanceComponent"]; prefab && prefab.IsMap())
            {
                legacy(prefab["LegacyPending"], "PrefabInstanceComponent.LegacyPending");
                if (const auto overrides = prefab["Overrides"]; overrides && overrides.IsSequence())
                    for (const auto& change : overrides)
                        self(self, change);
            }
            if (node["Node"])
            {
                field(field, node, "Materials.Material", {}, AssetType::Material);
                if (const YAML::Node edits = node["Fields"]; edits && edits.IsSequence())
                    for (const YAML::Node edit : edits)
                    {
                        const YAML::Node path  = edit["Path"];
                        const YAML::Node value = edit["Value"];
                        if (!value || !path.IsSequence() || !path.size() || path.size() > 256)
                            continue;
                        const auto component = path[0].as<std::string>();
                        if (component == "ScriptComponent")
                        {
                            const auto scan = [&](auto&& descend, const YAML::Node& item, bool inFields) -> void {
                                if (item.IsScalar() && inFields)
                                    stored(item.Scalar(), "ScriptComponent." + path[path.size() - 1].Scalar());
                                else if (item.IsMap())
                                    for (const auto& pair : item)
                                        descend(descend, pair.second, inFields || pair.first.Scalar() == "Fields");
                                else if (item.IsSequence())
                                    for (const YAML::Node child : item)
                                        descend(descend, child, inFields);
                            };
                            bool inFields = false;
                            for (const YAML::Node key : path)
                                inFields |= key.Scalar() == "Fields";
                            scan(scan, value, inFields);
                        }
                        else
                        {
                            // Rebuild just the changed branch for the ordinary schema visitor.
                            YAML::Node branch = value;
                            for (size_t i = path.size(); i > 0; --i)
                            {
                                YAML::Node parent;
                                if (i > 1 && path[i - 2].Scalar() == "Materials")
                                    parent.push_back(branch);
                                else
                                    parent[path[i - 1].Scalar()] = branch;
                                branch.reset(parent);
                            }
                            if (component != "Node" && component != "PrefabInstanceComponent")
                                self(self, branch);
                        }
                    }
                deformation(node["Deformation"]);
                self(self, node["Components"]);
                if (const auto nested = node["Nested"]; nested && nested.IsSequence())
                    for (const auto& change : nested)
                        self(self, change);
            }
        };
        if (document.IsMap())
        {
            for (const auto& item : SceneFields::Assets)
                field(field, document, item.Path, {}, item.Type);
            if (const auto entities = document["Entities"]; entities && entities.IsSequence())
                for (const YAML::Node entity : entities)
                {
                    ref.Entity = entity["Entity"].as<std::string>("");
                    ref.Name   = entity["TagComponent"] ? entity["TagComponent"]["Tag"].as<std::string>("") : "";
                    row(row, entity);
                }
        }
        return summary;
    }
} // namespace Kans
