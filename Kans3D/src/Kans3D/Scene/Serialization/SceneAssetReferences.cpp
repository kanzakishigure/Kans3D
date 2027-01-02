#include "kspch.h"
#include "SceneAssetReferences.h"
#include <yaml-cpp/yaml.h>
#include "Kans3D/Audio/Scene/AudioComponents.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "../../../../vendor/json/single_include/nlohmann/json.hpp"
#include "Kans3D/Scene/Components/ComponentRegistry.h"
#include "Kans3D/Scene/Scene.h"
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
            if (++visits > 16 * 1024 * 1024)
                throw std::runtime_error("Scene YAML graph visit limit (16777216 nodes)");
            if (path.size() > 256)
                throw std::runtime_error("Scene YAML nesting limit (256 levels)");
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
        return CollectSceneAssetReferences(SceneSerializer::SerializeNode(scene, true, false, true));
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
        void ScriptAssets(const Json&               value,
                          const std::string&        location,
                          const Visitor&            visit,
                          unsigned                  depth  = 0,
                          std::vector<std::string>* scenes = nullptr,
                          std::string               type   = {})
        {
            if (depth > 256)
                throw std::runtime_error(location + " is too deeply nested");
            if (scenes && value.is_string())
            {
                const auto& path = value.get_ref<const std::string&>();
                if (path.size() >= 5 && path.compare(path.size() - 5, 5, ".kans") == 0 && path.find('\0') == path.npos)
                    scenes->push_back(path);
            }
            if (value.is_object() && value.contains("type") && value["type"].is_string())
                type = value["type"].get<std::string>();
            if (value.is_array())
            {
                if (type.rfind("List<", 0) == 0 && type.back() == '>')
                    type = type.substr(5, type.size() - 6);
                else if (type.size() >= 2 && type.substr(type.size() - 2) == "[]")
                    type.resize(type.size() - 2);
            }
            if (value.is_object() && value.contains("$asset"))
                visit(value.at("$asset").get<std::string>(), location, type);
            if (value.is_structured())
                for (const auto& item : value.items())
                    ScriptAssets(item.value(), location + "." + item.key(), visit, depth + 1, scenes, type);
        }
    } // namespace

    void VisitStoredScriptAssets(const std::string& value, const std::function<void(const std::string&)>& visit)
    {
        ScriptAssets(
            Json::parse(value), "Script field", [&](const std::string& text, const std::string&, const std::string&) {
                if (AssetID::FromString(text).IsValid())
                    visit(text);
            });
    }

    SceneReferenceSummary
    VisitSceneReferences(const YAML::Node& document, const SceneReferenceVisitor& visit, SceneReferenceMode mode)
    {
        const bool published = mode == SceneReferenceMode::PublishedScripts;
        const bool exporting = published || mode == SceneReferenceMode::Export || mode == SceneReferenceMode::NoScripts;
        ValidateSceneGraph(document);
        SceneReferenceSummary summary;
        SceneReference        ref;
        const auto addError = [&](std::string message) {
            summary.Errors.push_back(std::move(message));
            summary.ErrorOwners.push_back(ref.Owner());
        };
        const auto            emit = [&](const std::string& text, const std::string& location) {
            ref.ID    = AssetID::FromString(text);
            ref.Field = location;
            if (ref.ID.IsValid())
                visit(ref);
            else if (exporting && !text.empty() && text != AssetID {}.ToString())
                addError(ref.Name + " " + ref.Owner() + " " + location + ": Invalid asset ID " + text);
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
            ScriptAssets(
                value,
                location,
                [&](const std::string& id, const std::string& path, const std::string& type) {
                    ref.Type = AssetType::None;
                    if (published)
                        for (int index = 1; index < int(AssetType::Count); ++index)
                            if (type == std::string("Kans.") + AssetTypeName(AssetType(index)) + "Asset")
                            {
                                ref.Type = AssetType(index) == AssetType::Prefab ? AssetType::Model : AssetType(index);
                                break;
                            }
                    emit(id, path);
                },
                0,
                exporting || mode == SceneReferenceMode::PluginCheck ? &summary.Scenes : nullptr);
        };
        const auto stored = [&](const std::string& text, const std::string& location) {
            if (text.empty())
                return;
            const auto value = Json::parse(text, nullptr, false);
            if (value.is_discarded())
            {
                const auto error = ref.Name + " " + ref.Owner() + " " + location + " has invalid JSON";
                if (mode == SceneReferenceMode::ValidatePrefab)
                    throw std::runtime_error(error);
                if (exporting)
                    addError(error);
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
            if (const YAML::Node audio = node["AudioSourceComponent"])
            {
                summary.UsesHrtf |= audio["Spatializer"].as<int>(0) == 1;
                summary.HasAudioGenerator |= audio["Kind"].as<int>(0) == int(AudioSourceKind::Generator);
            }
            const auto parentPart = ref.Part;
            if (node["Node"] && !ref.Owner().empty())
            {
                const auto key = node["Node"].Scalar();
                ref.Part       = key == "@" ?
                                     ref.Owner() :
                                     std::to_string(uint64_t(Scene::PrefabEntityUUID(UUID(std::stoull(ref.Owner())), key)));
            }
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
                    if (mode == SceneReferenceMode::PluginCheck || exporting)
                    {
                        auto check = [&](const YAML::Node& value) {
                            const auto tag = value.Tag();
                            const auto owner = tag.rfind("kans:", 0) == 0 ? tag.substr(5) : std::string {};
                            const bool available = component != components.end() && component->Deserialize &&
                                                   (owner.empty() || component->PluginModule == owner);
                            if (mode == SceneReferenceMode::PluginCheck)
                                summary.PluginComponents.emplace_back(entry.first.Scalar(),
                                    available ? component->PluginModule : owner);
                            else if (!available)
                                throw std::runtime_error("The plugin for " + entry.first.Scalar() +
                                    (owner.empty() ? "" : " (" + owner + ")") + " is missing or disabled.");
                        };
                        if (entry.second.IsSequence())
                            for (const auto& value : entry.second)
                                check(value);
                        else
                            check(entry.second);
                    }
                    if (component == components.end() || !component->Deserialize)
                        continue;
                    if (component->AssetFields.empty())
                    {
                        if (exporting)
                        {
                            const auto text =
                                entry.second.IsScalar() ? entry.second.Scalar() : YAML::Dump(entry.second);
                            for (size_t i = text.find(':'); i != std::string::npos; i = text.find(':', i + 1))
                                if (i >= 16 && text.size() - i >= 17 &&
                                    AssetID::FromString(text.substr(i - 16, 33)).IsValid())
                                {
                                    summary.Warnings.push_back(component->PluginModule + " component " +
                                                               component->Name +
                                                               " saves an asset ID but declares no asset fields. The "
                                                               "asset may be missing from the game.");
                                    break;
                                }
                        }
                        continue;
                    }
                    const auto scan = [&](const YAML::Node& value) {
                        const auto tag = value.Tag();
                        if (tag.rfind("kans:", 0) == 0 && tag.substr(5) != component->PluginModule)
                            return;
                        const auto payload = value.IsScalar() ? YAML::Load(value.Scalar()) : value;
                        ValidateSceneGraph(payload);
                        for (const auto& path : component->AssetFields)
                            field(field, payload, path, "PluginComponents." + component->Name);
                    };
                    if (entry.second.IsSequence())
                        for (const auto& value : entry.second)
                            scan(value);
                    else
                        scan(entry.second);
                }
            if (const YAML::Node scripts = node["ScriptComponent"]; scripts && scripts.IsMap())
            {
                YAML::Node entries = scripts["ClassName"] ? YAML::Node(YAML::NodeType::Sequence) : scripts["Entries"];
                if (scripts["ClassName"])
                    entries.push_back(scripts);
                if (entries && entries.IsSequence())
                    for (size_t index = 0; index < entries.size(); ++index)
                    {
                        const YAML::Node                   entry  = entries[index];
                        const auto                         name   = entry["ClassName"].as<std::string>("");
                        const auto                         prefix = "ScriptComponent." + name + ".";
                        std::map<std::string, std::string> fields;
                        if (entry["Fields"])
                            fields = entry["Fields"].as<decltype(fields)>();
                        if (published && entry["Patch"].as<bool>(false))
                            for (auto it = fields.begin(); it != fields.end();)
                                if (it->second.empty())
                                    it = fields.erase(it);
                                else
                                    ++it;
                        if (mode == SceneReferenceMode::NoScripts && !name.empty())
                            addError(ref.Name + " needs " + name +
                                                     " but Scripts/GameScripts.csproj is missing");
                        if (published && !name.empty())
                        {
                            // The scene loader also requests assets from unchanged, obsolete fields.
                            for (const auto& [fieldName, text] : fields)
                            {
                                ref.Type = AssetType::None;
                                VisitStoredScriptAssets(text,
                                                        [&, &fieldName = fieldName](const std::string& id) {
                                                            emit(id, prefix + fieldName);
                                                        });
                            }
                            auto result = ScriptEngine::ProjectCommand(
                                "export:" + Json {{"class", name}, {"fields", fields}}.dump());
                            auto rows = Json::parse(result, nullptr, false);
                            if (!rows.is_array())
                                addError(ref.Name + " " + name + ": " +
                                                         (result.empty() ? "Cannot inspect script fields" : result));
                            else
                                for (const auto& item : rows)
                                    script(item.at("authored"), prefix + item.at("name").get<std::string>());
                            continue;
                        }
                        if (mode == SceneReferenceMode::Export && ScriptEngine::IsInitialized() && !name.empty())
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
                        {
                            ref.StoredPath = scripts["ClassName"] ?
                                                 "ScriptComponent.Fields." + key :
                                                 "ScriptComponent.Entries." + std::to_string(index) + ".Fields." + key;
                            stored(text, prefix + key);
                            ref.StoredPath.clear();
                        }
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
                if (const YAML::Node slots = node["Materials"]; slots && slots.IsSequence())
                    for (const YAML::Node slot : slots)
                    {
                        ref.StoredPath = "Materials." + slot["Slot"].as<std::string>("");
                        field(field, slot, "Material", "Materials", AssetType::Material);
                        ref.StoredPath.clear();
                    }
                if (const YAML::Node edits = node["Fields"]; edits && edits.IsSequence())
                    for (const YAML::Node edit : edits)
                    {
                        const YAML::Node path  = edit["Path"];
                        const YAML::Node value = edit["Value"];
                        if (!value || !path.IsSequence() || !path.size() || path.size() > 256)
                            continue;
                        const auto component = path[0].as<std::string>();
                        std::string saved;
                        for (const YAML::Node key : path)
                            saved += (saved.empty() ? "" : ".") + key.Scalar();
                        if (component == "ScriptComponent")
                        {
                            const auto scan = [&](auto&&             descend,
                                                  const YAML::Node&  item,
                                                  bool               inFields,
                                                  const std::string& address) -> void {
                                if (item.IsScalar() && inFields)
                                {
                                    ref.StoredPath = address;
                                    stored(item.Scalar(), address);
                                    ref.StoredPath.clear();
                                }
                                else if (item.IsMap())
                                    for (const auto& pair : item)
                                        descend(descend,
                                                pair.second,
                                                inFields || pair.first.Scalar() == "Fields",
                                                address + "." + pair.first.Scalar());
                                else if (item.IsSequence())
                                    for (size_t i = 0; i < item.size(); ++i)
                                        descend(descend, item[i], inFields, address + "." + std::to_string(i));
                            };
                            bool inFields = false;
                            for (const YAML::Node key : path)
                                inFields |= key.Scalar() == "Fields";
                            scan(scan, value, inFields, saved);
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
                            {
                                if (value.IsScalar())
                                    ref.StoredPath = saved;
                                self(self, branch);
                                ref.StoredPath.clear();
                            }
                        }
                    }
                deformation(node["Deformation"]);
                self(self, node["Components"]);
                if (const auto nested = node["Nested"]; nested && nested.IsSequence())
                    for (const auto& change : nested)
                        self(self, change);
            }
            ref.Part = parentPart;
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
