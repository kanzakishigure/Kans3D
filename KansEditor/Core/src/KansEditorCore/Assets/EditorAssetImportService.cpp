#include "kspch.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include <charconv>
#include <chrono>
#include <regex>
#include <nlohmann/json.hpp>
#include "Kans3D/Asset/AssetScanner.h"
#include "Kans3D/Asset/Importer/Model/EmbeddedImage.h"
#include "Kans3D/Asset/Importer/Sprite/SpriteImport.h"
#include "Kans3D/Asset/Importer/Texture/TextureImportSettings.h"
#include "Kans3D/Asset/Importer/Texture/TextureSource.h"
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Asset/Product/MeshProduct.h"
#include "Kans3D/Asset/Product/ModelProduct.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/Utilities/YamlFields.h"
#include "Kans3D/Project/ExportPlan.h"
#include "Kans3D/Project/PlayerAssets.h"
#include "Kans3D/Scene/Serialization/SceneAssetReferences.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"
#include "KansEditorCore/Assets/AssetChoiceNames.h"
#include "KansEditorCore/Export/ExportSettings.h"
#include "KansEditorCore/Export/PluginChecks.h"
#include "KansEditorCore/Export/SplashPicture.h"
#include "KansEditorCore/Panels/Import/ImportSettingsDraft.h"

namespace Kans
{
    using Json   = nlohmann::json;
    namespace fs = std::filesystem;

    static std::string Lower(std::string text)
    {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return text;
    }

    static std::regex Glob(const std::string& text)
    {
        std::string expression = "^";
        for (size_t i = 0; i < text.size(); ++i)
        {
            const auto ch = text[i];
            if (ch == '*')
            {
                if (i + 1 < text.size() && text[i + 1] == '*')
                {
                    ++i;
                    if (i + 1 < text.size() && text[i + 1] == '/')
                    {
                        ++i;
                        expression += "(?:.*/)?";
                    }
                    else
                        expression += ".*";
                }
                else
                    expression += "[^/]*";
            }
            else if (ch == '?')
                expression += "[^/]";
            else
            {
                if (std::string_view(".^$|()[]{}+\\").find(ch) != std::string_view::npos)
                    expression += '\\';
                expression += ch;
            }
        }
        return std::regex(expression + '$');
    }

    std::vector<SourceAssetMetadata> EditorAssetImportService::SortedSources(const Project& project)
    {
        auto sources = project.GetSourceAssetDatabase().GetAllSources();
        std::sort(sources.begin(), sources.end(), [](const auto& left, const auto& right) {
            return left.Path.ToString() < right.Path.ToString();
        });
        return sources;
    }

    bool EditorAssetImportService::Stale(const Project&             project,
                                         const SourceAssetMetadata& source,
                                         const ProductBuildRecord&  build,
                                         const ImporterRegistry&    importers)
    {
        if (project.GetScanFailures().count(source.Path.ToString()))
            return true;
        auto publication = fs::file_time_type::max();
        for (const auto& product : build.Products)
        {
            std::error_code error;
            const auto      file = project.GetProductDirectory() / product.Location.RelativeFile.GetPath();
            if (fs::file_size(file, error) != product.Location.ByteSize || error)
                return true;
            publication = (std::min)(publication, fs::last_write_time(file, error));
            if (error)
                return true;
        }
        if (source.last_edit_time > publication)
            return true;
        for (const auto input : build.SourceInputs)
        {
            const auto metadata = project.GetSourceAssetDatabase().FindByID(input);
            if (metadata.IsValid() && (!metadata.Exists || metadata.last_edit_time > publication))
                return true;
        }
        for (const auto input : build.ProductInputs)
        {
            const auto      record = project.GetRuntimeAssetRegistry()->Find(input, EditorAssetTarget);
            std::error_code error;
            if (!record ||
                fs::last_write_time(project.GetProductDirectory() / record->Location.RelativeFile.GetPath(), error) >
                    publication ||
                error)
                return true;
        }
        AssetBuildInputs inputs;
        inputs.Source     = source;
        inputs.SourceFile = project.ResolveSourcePath(source.Path);
        auto importer     = importers.Resolve(inputs.SourceFile, source.Import.Importer);
        if (std::holds_alternative<AssetError>(importer))
            return true;
        inputs.Importer         = std::get<RegisteredImporter>(std::move(importer));
        inputs.PreviousLocalIDs = source.LocalIDs;
        if (const auto stored = project.GetProductStore().FindSource(source.sourceAssetID))
            inputs.PreviousLocalIDs.insert(stored->LocalIDs.begin(), stored->LocalIDs.end());
        inputs.ProductInputs = build.ProductInputs;
        if (inputs.Importer.Name == "SpriteAtlasImporter" || inputs.Importer.Name == "TextureImporter")
            for (auto product : inputs.ProductInputs)
            {
                const auto picture = project.GetSourceAssetDatabase().FindByID(product.GetSourceID());
                if (!picture.Exists)
                    return true;
                auto path = project.ResolveSourcePath(picture.Path);
                if (inputs.Importer.Name == "SpriteAtlasImporter")
                    inputs.AddAtlasPicture(picture, path, product);
                else
                    inputs.ProductsBySource.emplace(path.lexically_normal(), product);
            }
        FileDigestCache digests;
        AssetBuildOptions options;
        options.Target = EditorAssetTarget;
        if (inputs.Importer.Name == "ModelImporter")
        {
            auto path = [&](SourceAssetID id) {
                const auto metadata = project.GetSourceAssetDatabase().FindByID(id);
                return metadata.Exists ? project.ResolveSourcePath(metadata.Path) : fs::path {};
            };
            const auto registry = project.GetRuntimeAssetRegistry();
            if (!CurrentModelBuild(inputs, build, path, options, *registry, digests))
                return true;
            for (const auto& entry : inputs.ProductsBySource)
            {
                const auto id      = entry.second.GetSourceID();
                const auto texture = project.GetProductStore().FindBuild(id, EditorAssetTarget);
                if (!texture || Stale(project, project.GetSourceAssetDatabase().FindByID(id), *texture, importers))
                    return true;
            }
            return false;
        }
        auto            seed = [&](SourceAssetID id, const fs::path& file) {
            if (const auto stamp = build.Files.find(id); stamp != build.Files.end())
                digests.Seed(file, stamp->second);
        };
        seed(source.sourceAssetID, inputs.SourceFile);
        bool checkedModules = false;
        for (const auto id : build.SourceInputs)
        {
            const auto metadata = project.GetSourceAssetDatabase().FindByID(id);
            if (metadata.IsValid())
            {
                const auto file = project.ResolveSourcePath(metadata.Path);
                inputs.SourceInputs.emplace(file, id);
                seed(id, file);
            }
            else if (!checkedModules)
            {
                // Built-in modules have no project sidecar.
                ImportContext context;
                context.SourceID   = source.sourceAssetID;
                context.SourceFile = inputs.SourceFile;
                context.AssetRoot  = project.GetConfig().AssetDirectory;
                context.Settings   = source.Import.Settings;
                context.Target     = EditorAssetTarget;
                auto found         = inputs.Importer.Importer->DiscoverInputs(context);
                if (std::holds_alternative<AssetError>(found))
                    return true;
                const auto& modules = std::get<ImportInputs>(found).BuiltinSourceFiles;
                inputs.SourceInputs.insert(modules.begin(), modules.end());
                checkedModules = true;
            }
        }
        auto key = PrepareImportKey(inputs, options, *project.GetRuntimeAssetRegistry(), digests);
        if (std::holds_alternative<AssetError>(key))
            return true;
        const auto fingerprint = ComputeImportFingerprint(std::get<ImportFingerprintInput>(key));
        return !std::holds_alternative<std::string>(fingerprint) ||
               std::get<std::string>(fingerprint) != build.Fingerprint;
    }

    bool EditorAssetImportService::CanImport(const ImporterRegistry& importers, const SourceAssetMetadata& source)
    {
        return !source.Import.Importer.empty() || importers.Supports(source.Path.GetPath());
    }

    namespace
    {
        std::string SettingsRevision(const SourceAssetMetadata& source)
        {
            const auto  data  = Json::array({source.sourceAssetID.ToString(),
                                             source.Path.ToString(),
                                             source.last_edit_time.time_since_epoch().count(),
                                             source.FileSize,
                                             source.Import.Importer,
                                             source.Import.Settings})
                                    .dump();
            return ComputeContentDigest(data.data(), data.size());
        }

        ImportSettingsDraft SettingsFor(const ImporterRegistry& registry, const SourceAssetMetadata& source)
        {
            auto schema = registry.GetSettingsSchemaForSource(source.Path.GetPath(), source.Import.Importer);
            if (const auto* error = std::get_if<AssetError>(&schema))
                throw std::invalid_argument(error->Message);
            ImportSettingsDraft draft;
            draft.Reset(std::get<ImportSettingsSchema>(std::move(schema)), source.Import.Settings);
            return draft;
        }

        std::variant<SourceInventory, AssetError>
        InspectInventory(Project& project, const ImporterRegistry& registry, const SourceAssetMetadata& metadata)
        {
            auto resolved = registry.Resolve(metadata.Path.GetPath(), metadata.Import.Importer);
            if (auto* error = std::get_if<AssetError>(&resolved))
                return *error;
            ImportContext context;
            context.SourceID   = metadata.sourceAssetID;
            context.AssetRoot  = project.GetConfig().AssetDirectory;
            context.SourceFile = project.ResolveSourcePath(metadata.Path);
            for (const auto& [prefix, directory] : project.GetContentMounts())
                if (metadata.Path.ToString().rfind(prefix + "/", 0) == 0)
                    context.AssetRoot = directory;
            for (const auto& [name, plugin] : project.GetPlugins().Plugins)
                if (plugin.Enabled && !plugin.Manifest.Shaders.empty() &&
                    std::filesystem::is_directory(plugin.Directory / plugin.Manifest.Shaders))
                    context.ShaderIncludeRoots.emplace(name, plugin.Directory / plugin.Manifest.Shaders);
            context.Settings = metadata.Import.Settings;
            context.Target   = EditorAssetTarget;
            return std::get<RegisteredImporter>(resolved).Importer->Inspect(context);
        }

        Json SettingValue(const ImportSettingDesc& item, const std::string& text)
        {
            using Type = ImportSettingDesc::Type;
            if (item.Kind == Type::Bool && (text == "true" || text == "false"))
                return text == "true";
            const auto* end = text.data() + text.size();
            if (item.Kind == Type::Int)
            {
                int64_t    number = 0;
                const auto parsed = std::from_chars(text.data(), end, number);
                if (parsed.ec == std::errc {} && parsed.ptr == end)
                    return number;
            }
            if (item.Kind == Type::Float)
            {
                double     number = 0;
                const auto parsed = std::from_chars(text.data(), end, number);
                if (parsed.ec == std::errc {} && parsed.ptr == end && std::isfinite(number))
                    return number;
            }
            return text; // Includes "inherit" and values from the raw developer section.
        }

        Json DescribeSettings(Project&                   project,
                              const ImporterRegistry&    registry,
                              const SourceAssetMetadata& source,
                              bool                       describe)
        {
            const auto draft = SettingsFor(registry, source);
            if (!describe)
            {
                Json values = Json::object();
                for (const auto& [key, text] : draft.Settings())
                    if (const auto* item = draft.Schema().Find(key); item && item->KeyPattern)
                        values[key] = SettingValue(*item, text);
                for (const auto& item : draft.Schema().Settings)
                    if (!item.KeyPattern && draft.Visible(item))
                        values[item.Key] = SettingValue(item, draft.Get(item.Key));
                return {{"revision", SettingsRevision(source)}, {"values", values}, {"overrides", draft.Settings()}};
            }
            Json fields = Json::object(), presets = Json::object();
            for (const auto& preset : draft.Schema().Presets)
                presets[preset.Name] = {{"description", preset.Description}, {"values", preset.Settings}};
            for (const auto& item : draft.Schema().Settings)
            {
                static constexpr const char* kinds[] = {"boolean", "integer", "number", "enum", "string", "asset"};
                auto&                        field   = fields[item.Key];
                field                                = {{"group", item.Group},
                                                        {"label", item.Label},
                                                        {"type", kinds[static_cast<size_t>(item.Kind)]},
                                                        {"default", SettingValue(item, item.Default)},
                                                        {"description", item.Description}};
                if (item.KeyPattern)
                    field["pattern"] = true;
                else
                    field["value"] = SettingValue(item, draft.Get(item.Key));
                if (!item.InheritFrom.empty())
                    field["inherit"] = item.InheritFrom;
                if (!draft.Visible(item))
                    field["visible"] = false;
                if (item.Advanced)
                    field["advanced"] = true;
                if (item.Min)
                    field["minimum"] = *item.Min;
                if (item.Max)
                    field["maximum"] = *item.Max;
                if (item.Step)
                    field["step"] = *item.Step;
                if (item.AssetKind != AssetType::None)
                    field["assetType"] = AssetTypeName(item.AssetKind);
                for (const auto& choice : item.Options)
                    field["options"].push_back(choice.Value);
            }
            Json result = {{"revision", SettingsRevision(source)},
                           {"groups", draft.Groups()},
                           {"fields", fields},
                           {"presets", presets},
                           {"overrides", draft.Settings()}};
            if (const auto* preset = draft.MatchingPreset())
                result["preset"] = preset->Name;
            if (std::any_of(draft.Schema().Settings.begin(),
                            draft.Schema().Settings.end(),
                            [](const ImportSettingDesc& item) { return item.KeyPattern; }))
            {
                const auto inspected = InspectInventory(project, registry, source);
                if (const auto* error = std::get_if<AssetError>(&inspected))
                    result["inspectionError"] = error->Message;
                else
                {
                    const auto& inventory = std::get<SourceInventory>(inspected);
                    auto&       contents  = result["contents"];
                    contents = {{"morphTargets", inventory.MorphTargets}, {"warnings", inventory.Warnings}};
                    for (const auto& mesh : inventory.Meshes)
                        contents["meshes"].push_back({{"name", mesh.Name}, {"key", mesh.ObjectKey}});
                    for (const auto& clip : inventory.Clips)
                        contents["clips"].push_back({{"name", clip.Name}, {"key", clip.ObjectKey}});
                    for (const auto& slot : inventory.Materials)
                        contents["slots"].push_back({{"name", slot.SourceName}, {"key", slot.Key}});
                    if (inventory.Skeleton)
                        contents["skeleton"] = {{"root", inventory.Skeleton->RootName},
                                                {"joints", inventory.Skeleton->JointCount}};
                }
            }
            return result;
        }

        std::string SettingText(const ImportSettingDesc& item, const Json& value, const AssetRegistry& assets)
        {
            using Type = ImportSettingDesc::Type;
            if (value.is_null() || value == SettingValue(item, item.Default))
                return item.Default;
            if (item.Kind == Type::Bool && value.is_boolean())
                return value.dump();
            if ((item.Kind == Type::Int && value.is_number_integer()) ||
                (item.Kind == Type::Float && value.is_number()))
            {
                const auto number = value.get<double>();
                if (item.Min && number < *item.Min)
                    throw std::invalid_argument(item.Key + " must be at least " +
                                                ImportSettingsDraft::Number(*item.Min));
                if (item.Max && number > *item.Max)
                    throw std::invalid_argument(item.Key + " must be at most " +
                                                ImportSettingsDraft::Number(*item.Max));
                if (item.Kind == Type::Int)
                    return value.dump();
                if (!std::isfinite(static_cast<float>(number)))
                    throw std::invalid_argument(item.Key + " needs a finite number");
                return ImportSettingsDraft::Number(static_cast<float>(number));
            }
            if (value.is_string())
            {
                const auto text = value.get<std::string>();
                if (item.Kind == Type::String)
                    return text;
                if (item.Kind == Type::Enum)
                {
                    std::string allowed;
                    for (const auto& option : item.Options)
                    {
                        if (option.Value == text)
                            return text;
                        allowed += " " + option.Value;
                    }
                    throw std::invalid_argument(item.Key + " allows" + allowed);
                }
                if (item.Kind == Type::Asset)
                {
                    const auto record = assets.Find(AssetID::FromString(text), EditorAssetTarget);
                    if (record && (item.AssetKind == AssetType::None || record->Metadata.Type == item.AssetKind))
                        return text;
                    throw std::invalid_argument(item.Key + " needs an imported " + AssetTypeName(item.AssetKind) +
                                                " ID");
                }
            }
            throw std::invalid_argument("Wrong value for " + item.Key +
                                        ". Check its type in assets_list or use null to reset");
        }

        template<class T>
        std::string Suggest(const std::string& key, const std::vector<T>& options, std::string T::* name)
        {
            std::string best;
            size_t      score = SIZE_MAX;
            for (const auto& candidate : options)
            {
                const auto distance = YamlFields::Distance(key, candidate.*name);
                if (distance < score)
                {
                    score = distance;
                    best  = candidate.*name;
                }
            }
            return best.empty() ? " No choices available." : " Did you mean " + best + "?";
        }

        Json ConfigureSource(Project&                   project,
                             const ImporterRegistry&    registry,
                             const SourceAssetMetadata& source,
                             const Json&                edit)
        {
            if (!edit.is_object() || !edit.contains("revision") || edit.at("revision") != SettingsRevision(source))
                throw std::invalid_argument(
                    "Import settings changed or revision missing. Read settings with assets_list again");
            auto draft = SettingsFor(registry, source);
            for (const auto& entry : edit.items())
                if (entry.key() != "revision" && entry.key() != "preset" && entry.key() != "values")
                    throw std::invalid_argument("Unknown setting group " + entry.key() +
                                                ". Use revision, preset or values");
            if (edit.contains("preset"))
            {
                const auto& presets = draft.Schema().Presets;
                const auto  found   = std::find_if(presets.begin(), presets.end(), [&](const ImportPreset& preset) {
                    return preset.Name == edit.at("preset");
                });
                if (found == presets.end())
                    throw std::invalid_argument(
                        "Unknown preset " + edit.at("preset").dump() + "." +
                        Suggest(edit.at("preset").is_string() ? edit.at("preset").get<std::string>() : "",
                                presets,
                                &ImportPreset::Name));
                draft.ApplyPreset(*found);
            }
            if (edit.contains("values"))
            {
                const auto& values = edit.at("values");
                if (!values.is_object())
                    throw std::invalid_argument("Use an object of setting names and values");
                for (const auto& [key, value] : values.items())
                {
                    const auto* item = draft.Schema().Find(key);
                    if (!item || (item->KeyPattern && key == item->Key))
                        throw std::invalid_argument("Unknown setting " + key + "." +
                                                    Suggest(key, draft.Schema().Settings, &ImportSettingDesc::Key));
                    draft.Set(key, SettingText(*item, value, *project.GetRuntimeAssetRegistry()));
                }
            }
            Json changes = Json::object();
            for (const auto& key : draft.Changes())
                changes[key] = draft.Get(key);
            if (draft.Settings() != draft.Saved())
            {
                const auto resolved = registry.Resolve(source.Path.GetPath(), source.Import.Importer);
                if (const auto* error = std::get_if<AssetError>(&resolved))
                    throw std::invalid_argument(error->Message);
                const auto checked =
                    std::get<RegisteredImporter>(resolved).Importer->ValidateSettings(draft.Settings());
                if (const auto* error = std::get_if<AssetError>(&checked))
                    throw std::invalid_argument(error->Message);
                auto saved = project.SetSourceImportConfiguration(source.sourceAssetID,
                                                                  {source.Import.Importer, draft.Settings()});
                if (const auto* error = std::get_if<AssetError>(&saved))
                    throw std::invalid_argument(error->Message);
            }
            return changes;
        }

        using Objects = std::map<AssetID, std::string>;

        Objects ImportedObjects(Project& project, const SourceAssetMetadata& source)
        {
            Objects    objects;
            const auto build = project.GetProductStore().FindBuild(source.sourceAssetID, EditorAssetTarget);
            if (build)
            {
                for (const auto& product : build->Products)
                    objects.emplace(product.Metadata.assetID, AssetTypeName(product.Metadata.Type));
                for (const auto& [name, local] : source.LocalIDs)
                    if (auto it = objects.find(AssetID(source.sourceAssetID, local)); it != objects.end())
                    {
                        const auto label = ProductNameFromKey(name);
                        it->second       = label.empty() ? name : std::string(label);
                    }
            }
            if (!source.SpriteRecords.empty())
            {
                auto parsed = ReadSpriteRecords(source.SpriteRecords);
                if (auto* error = std::get_if<AssetError>(&parsed))
                    throw std::invalid_argument(error->Message);
                for (const auto& row : std::get<std::vector<SpriteRegion>>(parsed))
                    if (auto found = objects.find({source.sourceAssetID, row.Local}); found != objects.end())
                        found->second = row.Name;
            }
            return objects;
        }

        Json ObjectChanges(const Objects& before, const Objects& after)
        {
            Json changes = {{"new", Json::array()}, {"gone", Json::array()}, {"renamed", Json::array()}};
            for (const auto& [id, name] : after)
            {
                const auto old = before.find(id);
                if (old == before.end())
                    changes["new"].push_back({{"id", id.ToString()}, {"name", name}});
                else if (old->second != name)
                    changes["renamed"].push_back({{"id", id.ToString()}, {"from", old->second}, {"to", name}});
            }
            for (const auto& [id, name] : before)
                if (!after.count(id))
                    changes["gone"].push_back({{"id", id.ToString()}, {"name", name}});
            return changes;
        }

        using SceneUses = std::map<SourceAssetID, std::set<std::string>>;

        void
        CollectUses(Project& project, const std::vector<SourceAssetMetadata>& sources, SceneUses& uses, Json& errors)
        {
            for (const auto& source : sources)
            {
                if (source.Path.GetPath().extension() != ".kans" || !source.Exists)
                    continue;
                try
                {
                    const auto document = SceneSerializer::ReadChecked(project.ResolveSourcePath(source.Path));
                    if (const auto* error = std::get_if<AssetError>(&document))
                        throw std::runtime_error(error->Message);
                    const auto& scene = *std::get<std::shared_ptr<const YAML::Node>>(document);
                    for (const auto& id : CollectSceneAssetReferences(scene))
                        uses[id.GetSourceID()].insert(source.Path.ToString());
                }
                catch (const std::exception& error)
                {
                    errors.push_back({{"scene", source.Path.ToString()}, {"error", error.what()}});
                }
            }
        }
    } // namespace

    Json EditorAssetImportService::Import(Project&                   project,
                                          const Json&                arguments,
                                          AssetBuildOptions          options,
                                          std::vector<SourceAssetID> selected,
                                          AssetBuildGraphResult*     summary)
    {
        Json       missing   = Json::array();
        const auto sources   = EditorAssetImportService::SortedSources(project);
        const auto importers = project.GetPluginHost().CreateImporters();
        if (const auto* error = std::get_if<AssetError>(&importers))
            throw std::runtime_error(error->Message);
        const auto& registry = std::get<ImporterRegistry>(importers);
        if (arguments.value("all", false))
        {
            for (const auto& source : sources)
                if (CanImport(registry, source) && !project.GetScanFailures().count(source.Path.ToString()))
                    selected.push_back(source.sourceAssetID);
            for (const auto& [path, error] : project.GetScanFailures())
                missing.push_back({{"source_path", path},
                                   {"state", "failed"},
                                   {"error", {{"code", "scan_failed"}, {"message", error.Message}}}});
        }
        else if (arguments.contains("paths"))
        {
            for (const auto& item : arguments.at("paths"))
            {
                const auto  path  = fs::u8path(item.get<std::string>()).lexically_normal();
                const auto& root  = project.GetConfig().RootDirectory;
                const auto  found = std::find_if(sources.begin(), sources.end(), [&](const auto& source) {
                    const auto absolute = project.ResolveSourcePath(source.Path);
                    return source.Path.GetPath() == path || absolute == path ||
                           absolute.lexically_relative(root) == path;
                });
                if (found == sources.end())
                    missing.push_back({{"source_path", path.generic_u8string()},
                                       {"state", "failed"},
                                       {"error",
                                        Json {{"code", "asset_not_found"},
                                              {"message", "Source is not registered"},
                                              {"path", path.generic_u8string()}}}});
                else if (!CanImport(registry, *found))
                {
                    const auto message =
                        path.extension() == ".kans" ?
                            "Scenes are loaded directly. Use KansCLI scene validate to check this scene." :
                            "This source format has no registered importer.";
                    missing.push_back(
                        {{"source_path", path.generic_u8string()},
                         {"state", "failed"},
                         {"error",
                          Json {{"code", "not_importable"}, {"message", message}, {"path", path.generic_u8string()}}}});
                }
                else if (std::find(selected.begin(), selected.end(), found->sourceAssetID) == selected.end())
                    selected.push_back(found->sourceAssetID);
            }
        }

        std::map<SourceAssetID, Objects> previous;
        std::map<SourceAssetID, Json>    settings;
        SceneUses                        uses;
        Json                             sceneErrors = Json::array();
        if (arguments.contains("settings"))
        {
            const auto& edits = arguments.at("settings");
            if (!edits.is_object() || arguments.value("all", false))
                throw std::invalid_argument("Use paths and a settings object keyed by asset-relative path");
            std::map<std::string, SourceAssetID> targets;
            for (const auto id : selected)
                targets.emplace(project.GetSourceAssetDatabase().FindByID(id).Path.ToString(), id);
            for (const auto& entry : edits.items())
                if (!targets.count(entry.key()))
                    throw std::invalid_argument("Include the registered source " + entry.key() + " in paths");
            for (const auto& [path, edit] : edits.items())
            {
                const auto id     = targets.at(path);
                const auto source = project.GetSourceAssetDatabase().FindByID(id);
                try
                {
                    if (const auto failed = project.GetScanFailures().find(path);
                        failed != project.GetScanFailures().end())
                        throw std::invalid_argument(failed->second.Message);
                    previous[id] = ImportedObjects(project, source);
                    settings[id] = ConfigureSource(project, registry, source, edit);
                }
                catch (const std::invalid_argument& error)
                {
                    selected.erase(std::remove(selected.begin(), selected.end(), id), selected.end());
                    missing.push_back({{"source_path", path},
                                       {"state", "failed"},
                                       {"settingsSaved", false},
                                       {"error", {{"code", "invalid_settings"}, {"message", error.what()}}}});
                }
            }
            CollectUses(project, sources, uses, sceneErrors);
        }

        const auto observer       = std::move(options.SourceProgress);
        options.Target            = EditorAssetTarget;
        options.Force             = arguments.value("force", false);
        options.VerifyProducts    = !arguments.empty();
        options.RebuildDependents = true;
        bool failed               = !missing.empty();
        Json results              = Json::array();
        using Clock               = std::chrono::steady_clock;
        std::map<SourceAssetID, Clock::time_point> started;
        std::map<SourceAssetID, double>            elapsed;
        options.SourceProgress = [&](const AssetSourceProgress& progress) {
            const auto now   = Clock::now();
            const auto start = started.try_emplace(progress.Source, now).first;
            if (progress.Finished)
                elapsed[progress.Source] = std::chrono::duration<double, std::milli>(now - start->second).count();
            if (observer)
                observer(progress);
        };
        Project::BuildReport batch;
        auto                 outcomes = project.BuildAssets(selected, options, registry, &batch);
        for (const auto& outcome : outcomes)
            if (auto error = std::get_if<AssetError>(&outcome); error && error->Code == AssetErrorCode::Cancelled)
                throw std::runtime_error(error->Message);
        std::map<SourceAssetID, const AssetBuildResult*> products;
        for (const auto& item : batch.Built)
            products.emplace(item.Source, &item);
        auto path     = [&](SourceAssetID id) { return project.GetSourceAssetDatabase().FindByID(id).Path.ToString(); };
        auto reported = selected;
        reported.insert(reported.end(), batch.Dependents.begin(), batch.Dependents.end());
        for (auto id : reported)
        {
            Json result = {{"source_id", id.ToString()}, {"source_path", path(id)}, {"milliseconds", elapsed[id]}};
            if (auto item = products.find(id); item != products.end())
            {
                result["state"] =
                    item->second->Disposition == AssetBuildDisposition::Published ? "imported" : "current";
                result["warnings"] = item->second->Warnings;
            }
            else
            {
                const auto blocked = batch.Blocked.find(id);
                const auto message = blocked != batch.Blocked.end() ? "Blocked by " + path(blocked->second) :
                                                                      batch.Failed.at(id).Message;
                result["state"]    = blocked != batch.Blocked.end() ? "blocked" : "failed";
                if (blocked != batch.Blocked.end())
                    result["blocked_by"] = blocked->second.ToString();
                result["error"] = Json {{"code", "import_failed"}, {"message", message}};
                failed          = true;
            }
            if (settings.count(id))
            {
                const auto current = project.GetSourceAssetDatabase().FindByID(id);
                result["settingsSaved"] = true;
                if (result.contains("error"))
                    result["error"]["message"] = result["error"]["message"].get<std::string>() +
                                                 ". Settings saved in .kmeta. Previous products remain in use. "
                                                 "Use the returned revision to restore the previous settings.";
                result["settings"] = settings.at(id);
                result["revision"] = SettingsRevision(current);
                result["objects"] = ObjectChanges(previous.at(id), ImportedObjects(project, current));
                result["scenes"] = uses[id];
            }
            results.push_back(std::move(result));
        }

        if (summary)
        {
            summary->Root.Registry    = project.GetRuntimeAssetRegistry();
            summary->Root.Disposition = AssetBuildDisposition::UpToDate;
            for (const auto& item : batch.Built)
                if (item.Disposition == AssetBuildDisposition::Published)
                    summary->Root.Disposition = AssetBuildDisposition::Published;
            summary->CheckedSources = std::move(batch.Built);
        }
        for (auto& item : missing)
            results.push_back(std::move(item));
        Json answer = {{"results", std::move(results)}};
        if (!sceneErrors.empty())
            answer["sceneErrors"] = std::move(sceneErrors);
        if (failed)
            answer["error"] = {{"code", "import_failed"}, {"message", "One or more source imports failed"}};
        return answer;
    }

    Json EditorAssetImportService::ListAssets(Project&                                    project,
                                              const Json&                                 arguments,
                                              const std::map<SourceAssetID, std::string>& failures)
    {
        Json settings = Json::object();
        Json       rows       = Json::array();
        const auto importers  = project.GetPluginHost().CreateImporters();
        const auto typeFilter = Lower(arguments.value("type", std::string()));
        const auto pathFilter = Glob(arguments.value("path", std::string("**")));
        for (const auto& source : SortedSources(project))
        {
            const auto path = source.Path.ToString();
            if (!std::regex_match(path, pathFilter))
                continue;
            const auto build = project.GetProductStore().FindBuild(source.sourceAssetID, EditorAssetTarget);
            std::optional<std::string> failure;
            if (const auto scan = project.GetScanFailures().find(path); scan != project.GetScanFailures().end())
                failure = scan->second.Message;
            else if (!source.Exists)
                failure = "Source file is missing";
            else if (const auto previous = failures.find(source.sourceAssetID); previous != failures.end())
                failure = previous->second;
            const auto* registry = std::get_if<ImporterRegistry>(&importers);
            std::string state    = "current";
            if (failure)
                state = "failed";
            else if (!build || !registry || Stale(project, source, *build, *registry))
                state = "stale";
            const auto initial = rows.size();
            auto append = [&](const std::string& type, const std::string& id) {
                if (!typeFilter.empty() && Lower(type) != typeFilter)
                    return;
                Json row = {{"id", id},
                            {"source_id", source.sourceAssetID.ToString()},
                            {"source_path", path},
                            {"type", type},
                            {"state", state}};
                if (failure)
                    row["error"] = Json {{"code", "import_failed"}, {"message", *failure}};
                rows.push_back(std::move(row));
            };
            if (build && !build->Products.empty())
                for (const auto& product : build->Products)
                    append(AssetTypeName(product.Metadata.Type), product.Metadata.assetID.ToString());
            else
            {
                auto importer = source.Import.Importer;
                if (importer.empty())
                    if (registry)
                    {
                        const auto resolved = registry->Resolve(source.Path.GetPath());
                        if (const auto* entry = std::get_if<RegisteredImporter>(&resolved))
                            importer = entry->Name;
                    }
                constexpr std::string_view suffix = "Importer";
                if (importer.size() >= suffix.size() &&
                    importer.compare(importer.size() - suffix.size(), suffix.size(), suffix) == 0)
                    importer.resize(importer.size() - suffix.size());
                if (source.Path.GetPath().extension() == ".kans")
                    importer = "Scene";
                else if (importer == "Video")
                    importer = "VideoClip";
                else if (importer == "Audio")
                    importer = "AudioClip";
                else if (importer == "RenderTexture")
                    importer = "Texture";
                append(importer.empty() ? "Unknown" : importer, source.sourceAssetID.ToString());
            }
            if (arguments.contains("settings") && rows.size() != initial)
            {
                try
                {
                    if (!registry)
                        throw std::invalid_argument(std::get<AssetError>(importers).Message);
                    settings[path] =
                        DescribeSettings(project, *registry, source, arguments.at("settings") == "describe");
                }
                catch (const std::invalid_argument& error)
                {
                    settings[path] = {{"error", error.what()}};
                }
            }
        }
        Json result = {{"assets", std::move(rows)}};
        if (arguments.contains("settings"))
            result["settings"] = std::move(settings);
        return result;
    }
    void EditorAssetImportService::ReportProgress(const AssetSourceProgress& progress)
    {
        if (!progress.Finished || progress.Total <= 1)
            return;
        std::fprintf(stderr, "Import %llu/%llu %s %s\n",
                     static_cast<unsigned long long>(progress.Completed),
                     static_cast<unsigned long long>(progress.Total), progress.Path.c_str(),
                     progress.Error ? progress.Error->Message.c_str() : "done");
        std::fflush(stderr);
    }

    Json EditorAssetImportService::ReferenceAssets() const
    {
        if (auto error = CheckOwner())
            throw std::runtime_error(error->Message);
        Json rows = Json::array();
        for (const auto& source : GetKnownSources())
        {
            auto build = m_Project->GetProductStore().FindBuild(source.sourceAssetID, EditorAssetTarget);
            if (!build)
                continue;
            for (const auto& product : build->Products)
                rows.push_back({{"id", product.Metadata.assetID.ToString()},
                                {"source_id", source.sourceAssetID.ToString()},
                                {"source_path", source.Path.ToString()},
                                {"type", AssetTypeName(product.Metadata.Type)}});
        }
        return rows;
    }

    Json EditorAssetImportService::ListAssets(const Json& arguments) const
    {
        if (auto error = CheckIdle())
            throw std::runtime_error(error->Message);
        return ListAssets(*m_Project, arguments, m_ToolFailures);
    }

    EditorAssetImportService::EditorAssetImportService(Scope<Project> project) :
        m_Project(std::move(project)), m_Config(m_Project->GetConfig()),
        m_ProductDirectory(m_Project->GetProductDirectory()), m_Owner(std::this_thread::get_id())
    {
        m_ContentMounts = m_Project->GetContentMounts();
        for (const auto& [prefix, directory] : m_ContentMounts)
            if (m_Project->IsReadOnly(AssetPath(std::filesystem::u8path(prefix + "/probe"))))
                m_ReadOnlyMounts.insert(prefix);
    }

    std::filesystem::path EditorAssetImportService::ResolveSourcePath(const AssetPath& path) const
    {
        for (const auto& [prefix, directory] : m_ContentMounts)
        {
            if (path.ToString() == prefix)
                return directory;
            if (path.ToString().rfind(prefix + "/", 0) == 0)
                return directory / std::filesystem::u8path(path.ToString().substr(prefix.size() + 1));
        }
        return m_Config.AssetDirectory / path.GetPath();
    }
    AssetPath EditorAssetImportService::LogicalSourcePath(const std::filesystem::path& file) const
    {
        std::error_code error;
        const auto      normalized = std::filesystem::weakly_canonical(file, error);
        const auto      sourceFile = error ? file.lexically_normal() : normalized;
        for (const auto& [prefix, directory] : m_ContentMounts)
        {
            const auto local = sourceFile.lexically_relative(directory);
            if (local == ".")
                return AssetPath(std::filesystem::u8path(prefix));
            if (AssetPath(local).IsValid())
                return AssetPath(std::filesystem::u8path(prefix) / local);
        }
        return AssetPath(sourceFile.lexically_relative(m_Config.AssetDirectory));
    }
    bool EditorAssetImportService::IsReadOnly(const std::filesystem::path& file) const
    {
        const auto path = LogicalSourcePath(file).ToString();
        for (const auto& prefix : m_ReadOnlyMounts)
            if (path == prefix || path.rfind(prefix + "/", 0) == 0)
                return true;
        return false;
    }

    std::variant<Scope<EditorAssetImportService>, AssetError> EditorAssetImportService::Create(Scope<Project> project)
    {
        if (!project)
            return AssetError {AssetErrorCode::InvalidArgument, "Import service requires a Project"};
        return Scope<EditorAssetImportService>(new EditorAssetImportService(std::move(project)));
    }

    EditorAssetImportService::~EditorAssetImportService()
    {
        if (m_Job)
            m_Job->Stop();
        if (m_Future.valid())
            m_Future.wait();
    }

    std::optional<AssetError> EditorAssetImportService::CheckOwner() const
    {
        if (std::this_thread::get_id() != m_Owner)
            return AssetError {AssetErrorCode::InvalidArgument, "Import service must be used from its owner thread"};
        if (m_Closed)
            return AssetError {AssetErrorCode::Cancelled, "Import service is closed"};
        return {};
    }

    static Json
    MakeExportReport(Project&, const std::filesystem::path&, const AssetBuildOptions&, const ExportDispatch& = {});

    void EditorAssetImportService::StartExportPlan(const std::filesystem::path& file, std::shared_ptr<Json> reply)
    {
        if (auto error = CheckIdle())
            throw std::runtime_error(error->Message);
        AssetBuildOptions options;
        options.Target = EditorAssetTarget;
        auto started   = StartJob({}, options, {}, std::move(reply), file);
        if (auto error = std::get_if<AssetError>(&started))
            throw std::runtime_error(error->Message);
    }

#ifdef _WIN32
    PluginChecks EditorAssetImportService::CheckPlugins(const ProjectFile& settings) const
    {
        return CheckExportPlugins(m_Config.RootDirectory, settings, m_Project.get());
    }
#endif

    nlohmann::json EditorAssetImportService::ExportPlanReport(const std::filesystem::path& projectFile)
    {
        if (auto error = CheckIdle())
            throw std::runtime_error(error->Message);
        auto report      = MakeExportReport(*m_Project, projectFile, {});
        m_RegistryChange = m_Project->GetRuntimeAssetRegistry();
        return report;
    }

    static Json MakeExportReport(Project&                     project,
                                 const std::filesystem::path& file,
                                 const AssetBuildOptions&     options,
                                 const ExportDispatch&        dispatch)
    {
        auto projectSettings = Player::Require(LoadProjectFile(file), file);
        const auto settings        = ExportSettings::Load(file.parent_path(), projectSettings);
#ifdef _WIN32
        if (!settings.StartupScene.empty())
            projectSettings.StartupScene = settings.StartupScene;
        auto checks = CheckExportPlugins(file.parent_path(), projectSettings, &project);
        if (!checks.Errors.empty())
            return {{"entries", Json::array()}, {"bytes", 0}, {"errors", checks.Errors}, {"warnings", checks.Warnings}};
#endif
        auto       plan     = PlanExport(project,
                               file,
                               KansFileSystem::GetResoucesFolder(),
                               KansFileSystem::GetFontsFolder(),
                               options.SourceProgress,
                               options.CancelRequested,
                               dispatch,
                               nullptr,
                               settings.StartupScene.empty() ? projectSettings.StartupScene : settings.StartupScene);

#ifdef _WIN32
        plan.Warnings.insert(plan.Warnings.end(), checks.Warnings.begin(), checks.Warnings.end());
        for (const auto& dll : plan.PluginFiles)
            plan.Entries.push_back({"Plugin DLL", dll.Destination.generic_u8string(), dll.Plugin, dll.Bytes});
#endif
        const auto& picture = settings.Splash.Picture;
        if (!picture.empty())
        {
            try
            {
                auto       source = ReadSplashSource(file.parent_path(), picture);
                const auto bytes  = source.Bytes.size();
                source.Decode();
                plan.Entries.push_back({"Splash picture", picture.generic_u8string(), "Splash screen", bytes});
            }
            catch (const std::exception& error)
            {
                plan.Warnings.push_back(SplashWarning(picture, error));
            }
        }
        auto     entries = nlohmann::json::array();
        uint64_t total   = 0;
        for (const auto& entry : plan.Entries)
        {
            total += entry.Bytes;
            entries.push_back({{"kind", entry.Kind},
                               {"path", entry.Path},
                               {"bytes", entry.Bytes},
                               {"reason", entry.Reason},
                               {"id", entry.ID.IsValid() ? entry.ID.ToString() : ""}});
        }
        return {
            {"entries", std::move(entries)}, {"bytes", total}, {"errors", plan.Errors}, {"warnings", plan.Warnings}};
    }

    std::optional<AssetError> EditorAssetImportService::CheckIdle() const
    {
        if (auto error = CheckOwner())
            return error;
        if (m_Exporting)
            return AssetError {AssetErrorCode::Cancelled, "Project is busy exporting"};
        if (m_Future.valid())
            return AssetError {AssetErrorCode::Cancelled, "Project is busy importing"};
        return {};
    }

    std::variant<std::monostate, AssetError> EditorAssetImportService::Start(SourceAssetID     source,
                                                                             AssetBuildOptions options)
    {
        if (auto error = CheckIdle())
            return *error;
        const auto metadata = m_Project->GetSourceAssetDatabase().FindByID(source);
        if (!metadata.IsValid() || !metadata.Exists)
            return AssetError {AssetErrorCode::NotFound, "Import source is absent or Missing"};
        // A published product can embed another product or read its source directly.
        // Follow both kinds of reverse edges for every editor entry point, including live tools.
        options.RebuildDependents          = true;
        m_Builds[metadata.Path.ToString()] = {AssetFolderWatch::Revision(ResolveSourcePath(metadata.Path)), {}};
        return StartJob(source, std::move(options));
    }

    const EditorAssetImportService::SourceBuild*
    EditorAssetImportService::LastBuild(const std::filesystem::path& file) const
    {
        const auto found = m_Builds.find(LogicalSourcePath(file).ToString());
        return found == m_Builds.end() ? nullptr : &found->second;
    }

    std::variant<std::vector<std::filesystem::path>, AssetError>
    EditorAssetImportService::ImportsForChanges(const AssetFolderWatch::Files& modified,
                                                const std::set<SourceAssetID>& expected) const
    {
        auto importers = CreateImporters();
        if (auto* error = std::get_if<AssetError>(&importers))
            return *error;
        std::vector<std::filesystem::path> files;
        std::set<SourceAssetID>            readers;
        const auto                         sources = GetKnownSources();
        for (const auto& source : sources)
        {
            const auto path   = ResolveSourcePath(source.Path);
            const auto change = modified.find(path);
            if (!source.Exists || change == modified.end())
                continue;
            // An editor save has already submitted this revision. A second edit while it builds must still queue.
            const auto* build = LastBuild(path);
            if (build && build->Revision == change->second)
                continue;
            const auto importer = std::get<ImporterRegistry>(importers).Resolve(path, source.Import.Importer);
            if (std::holds_alternative<RegisteredImporter>(importer) || !source.Import.Importer.empty())
            {
                const auto id        = source.sourceAssetID;
                const auto published = m_Project->GetProductStore().FindBuild(id, EditorAssetTarget);
                if (m_SweepPictures.count(id) || (published && !published->Products.empty()) || expected.count(id) ||
                    (build && build->Failed) ||
                    (m_Snapshot.State == EditorAssetImportState::Building && m_Snapshot.Source == id &&
                     m_Snapshot.Target == EditorAssetTarget) ||
                    !m_Project->GetProductStore().FindDependents(id, EditorAssetTarget).empty())
                    files.push_back(path);
            }
            else
                // Raw inputs such as shader includes have no importer of their own.
                for (auto id : m_Project->GetProductStore().FindDependents(source.sourceAssetID, EditorAssetTarget))
                    readers.insert(id);
        }
        for (const auto& source : sources)
            if (source.Exists && readers.count(source.sourceAssetID))
                files.push_back(ResolveSourcePath(source.Path));
        return files;
    }

    std::variant<std::monostate, AssetError> EditorAssetImportService::StartPictures(PictureBatch batch)
    {
        if (auto error = CheckIdle())
            return *error;
        if (HasPictureDraft && std::any_of(batch.Sources.begin(), batch.Sources.end(), HasPictureDraft))
            return AssetError {AssetErrorCode::InvalidArgument, "Save or discard the open picture settings first."};
        auto parsed = ParseTextureImportSettings(batch.Settings.Settings);
        if (auto* error = std::get_if<AssetError>(&parsed))
            return *error;
        if (!batch.Folder.empty())
        {
            if (IsReadOnly(batch.Folder) || !LogicalSourcePath(batch.Folder / "pictures").IsValid())
                return AssetError {AssetErrorCode::InvalidArgument, "Choose a writable project folder"};
            auto saved = AssetScanner::SavePictureDefaults(batch.Folder, batch.Settings);
            if (auto* error = std::get_if<AssetError>(&saved))
                return *error;
        }
        if (batch.Sources.empty())
            return std::monostate {};
        AssetBuildOptions options;
        options.Target            = EditorAssetTarget;
        options.RebuildDependents = true;
        return StartJob({}, options, {}, {}, {}, std::make_shared<PictureBatch>(std::move(batch)));
    }

    std::variant<std::monostate, AssetError> EditorAssetImportService::StartScene(std::vector<SourceAssetID> sources)
    {
        if (auto error = CheckIdle())
            return *error;
        auto job = CreateRef<Job>();
        job->SceneSources = std::move(sources);
        AssetBuildOptions options;
        options.Target = EditorAssetTarget;
        return StartJob({}, options, {}, {}, {}, {}, std::move(job));
    }

    std::variant<std::monostate, AssetError> EditorAssetImportService::StartOutdated(AssetBuildOptions options,
                                                                                     bool importNewPictures)
    {
        if (auto error = CheckIdle())
            return *error;
        if (!IsProductTarget(options.Target))
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid build target"};
        auto job               = CreateRef<Job>();
        job->ImportNewPictures = importNewPictures;
        return StartJob({}, std::move(options), {}, {}, {}, {}, std::move(job));
    }

    std::variant<std::monostate, AssetError> EditorAssetImportService::StartToolImport(const Json&           request,
                                                                                       std::shared_ptr<Json> reply)
    {
        auto refreshed = RefreshSources();
        if (auto* error = std::get_if<AssetError>(&refreshed))
            return *error;
        AssetBuildOptions options;
        options.Target = EditorAssetTarget;
        return StartJob({}, options, std::make_shared<Json>(request), std::move(reply));
    }

    std::variant<std::monostate, AssetError> EditorAssetImportService::StartJob(SourceAssetID         source,
                                                                                AssetBuildOptions     options,
                                                                                std::shared_ptr<Json> request,
                                                                                std::shared_ptr<Json> reply,
                                                                                std::filesystem::path exportFile,
                                                                                std::shared_ptr<PictureBatch> pictures,
                                                                                Ref<Job> job)
    {
        if (!job)
            job = CreateRef<Job>();
        job->Reply       = std::move(reply);
        job->Pictures    = pictures;
        auto observer    = std::move(options.Progress);
        options.Progress = [job, observer = std::move(observer)](PublicationPhase phase) {
            {
                std::lock_guard lock(job->Mutex);
                job->Phase = phase;
            }
            const bool observed = !observer || observer(phase);
            return observed && !job->Cancel.load();
        };
        auto sourceObserver    = std::move(options.SourceProgress);
        options.SourceProgress = [job,
                                  sourceObserver = std::move(sourceObserver)](const AssetSourceProgress& progress) {
            if (progress.Error && progress.Error->Code != AssetErrorCode::Cancelled && Log::GetCoreLogger())
                CORE_ERROR("Import failed for {}: {}", progress.Path, progress.Error->Message);
            {
                std::lock_guard lock(job->Mutex);
                job->Progress = progress;
                if (!progress.Finished)
                    job->Phase.reset();
                if (progress.Error && progress.Error->Code != AssetErrorCode::Cancelled && !job->FirstError)
                    job->FirstError = progress.Error;
            }
            ReportProgress(progress);
            if (sourceObserver)
                sourceObserver(progress);
        };
        auto cancelObserver     = std::move(options.CancelRequested);
        options.CancelRequested = [job, cancelObserver = std::move(cancelObserver)] {
            return job->Cancel.load() || (cancelObserver && cancelObserver());
        };
        if (job->Export)
        {
            // Preserve the last import, including the progress held by its completed job.
            m_Snapshot = std::get<EditorAssetImportSnapshot>(GetSnapshot());
        }
        else
        {
            m_Snapshot         = {};
            m_Snapshot.Session = m_NextSession++;
            m_Snapshot.State   = EditorAssetImportState::Building;
            m_Snapshot.Source  = source;
            m_Snapshot.Target  = options.Target;
        }
        if (source.IsValid())
        {
            m_Snapshot.SourcePath = m_Project->GetSourceAssetDatabase().FindByID(source).Path.ToString();
            m_Snapshot.Total      = 1;
            job->Progress         = {source, m_Snapshot.SourcePath, 0, 1, false, {}};
        }
        m_Job             = job;
        m_JobSources      = m_Project->GetSourceAssetDatabase().GetAllSources();
        if (job->ImportNewPictures && options.Target == EditorAssetTarget)
        {
            auto importers = CreateImporters();
            if (const auto* registry = std::get_if<ImporterRegistry>(&importers))
                for (const auto& entry : m_JobSources)
                    if (entry.Exists && !m_Project->IsReadOnly(entry.Path))
                    {
                        auto type = registry->Resolve(entry.Path.GetPath(), entry.Import.Importer);
                        if (auto* registered = std::get_if<RegisteredImporter>(&type);
                            registered && registered->Name == "TextureImporter")
                            m_SweepPictures.insert(entry.sourceAssetID);
                    }
        }
        m_Future = std::async(
            std::launch::async, [project = m_Project.get(), source, options, request, job, exportFile, pictures,
                                 prepare = PrepareStartupAssets]() {
                try
                {
                    if (!job->SceneSources.empty())
                        return project->BuildPublishedAssets(options, false, &job->SceneSources);
                    if (pictures)
                    {
                        auto registry = project->GetPluginHost().CreateImporters();
                        if (auto* error = std::get_if<AssetError>(&registry))
                            return Project::BuildOutcome(*error);
                        auto                  results = project->BuildAssets(pictures->Sources,
                                                            options,
                                                            std::get<ImporterRegistry>(registry),
                                                            nullptr,
                                                            &pictures->Settings);
                        AssetBuildGraphResult summary;
                        summary.Root.Registry    = project->GetRuntimeAssetRegistry();
                        summary.Root.Disposition = AssetBuildDisposition::UpToDate;
                        for (auto& result : results)
                        {
                            if (auto* error = std::get_if<AssetError>(&result))
                            {
                                if (error->Code == AssetErrorCode::Cancelled)
                                    return Project::BuildOutcome(*error);
                                std::lock_guard lock(job->Mutex);
                                if (!job->FirstError)
                                    job->FirstError = *error;
                                summary.Root.Warnings.push_back(error->Message);
                                continue;
                            }
                            auto& built = std::get<AssetBuildGraphResult>(result);
                            auto  add   = [&](AssetBuildResult& item) {
                                if (item.Disposition == AssetBuildDisposition::Published)
                                    summary.Root.Disposition = item.Disposition;
                                summary.Root.Warnings.insert(
                                    summary.Root.Warnings.end(), item.Warnings.begin(), item.Warnings.end());
                                summary.CheckedSources.push_back(std::move(item));
                            };
                            add(built.Root);
                            for (auto& item : built.Dependents)
                                add(item);
                        }
                        return Project::BuildOutcome(std::move(summary));
                    }
                    auto dispatch = [job](std::function<void()> inspect) {
                        // Script fields and plugin deserialization access editor-owned state.
                        std::packaged_task<void()> task(std::move(inspect));
                        auto                       done = task.get_future();
                        {
                            std::lock_guard lock(job->Mutex);
                            if (job->Cancel.load())
                                throw std::runtime_error("Export plan cancelled");
                            job->Inspect = std::move(task);
                        }
                        job->InspectionReady.notify_one();
                        while (done.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready)
                        {
                            if (job->Cancel.load())
                            {
                                std::lock_guard lock(job->Mutex);
                                // If Poll already took the callback, its captures must stay alive until it
                                // returns.
                                if (job->Inspect.valid())
                                {
                                    job->Inspect = {};
                                    throw std::runtime_error("Export plan cancelled");
                                }
                            }
                        }
                        done.get();
                    };
                    if (job->Export)
                    {
                        job->Export(*project, dispatch);
                        return Project::BuildOutcome(AssetBuildGraphResult {});
                    }
                    if (!exportFile.empty())
                    {
                        auto plan = MakeExportReport(*project, exportFile, options, dispatch);
                        if (job->Cancel.load())
                            return Project::BuildOutcome(
                                AssetError {AssetErrorCode::Cancelled, "Export plan cancelled"});
                        job->Report = std::make_shared<Json>(std::move(plan));
                        AssetBuildGraphResult summary;
                        summary.Root.Registry = project->GetRuntimeAssetRegistry();
                        return Project::BuildOutcome(std::move(summary));
                    }
                    if (request)
                    {
                        AssetBuildGraphResult summary;
                        job->Report = std::make_shared<Json>(Import(*project, *request, options, {}, &summary));
                        if (job->Report->contains("error"))
                            return Project::BuildOutcome(
                                AssetError {AssetErrorCode::InvalidData,
                                            job->Report->at("error").at("message").get<std::string>()});
                        return Project::BuildOutcome(std::move(summary));
                    }
                    if (source.IsValid())
                        return project->BuildAsset(source, options);
                    auto outcome = project->BuildPublishedAssets(options, job->ImportNewPictures);
                    if (prepare && job->ImportNewPictures && !job->Cancel)
                        prepare(*project);
                    return outcome;
                }
                catch (const std::exception& error)
                {
                    return std::variant<AssetBuildGraphResult, AssetError>(AssetError {
                        job->Cancel.load() ? AssetErrorCode::Cancelled : AssetErrorCode::IoError, error.what()});
                }
            });
        return std::monostate {};
    }

    std::function<void(const ProductRecord&, const AssetError&)> EditorAssetImportService::RepairOnDamage() const
    {
        return [repairs = m_Repairs](const ProductRecord& product, const AssetError& error) {
            std::lock_guard lock(repairs->Mutex);
            if (repairs->Pending.try_emplace(product.Metadata.assetID.GetSourceID(), product).second)
                CORE_WARN("Queued for rebuild. {}", error.Message);
        };
    }

    std::variant<bool, AssetError> EditorAssetImportService::Poll()
    {
        if (auto error = CheckOwner())
            return *error;
        if (!m_Future.valid())
        {
            std::unique_lock lock(m_Repairs->Mutex);
            while (!m_Repairs->Pending.empty())
            {
                auto        pending = m_Repairs->Pending.extract(m_Repairs->Pending.begin());
                const auto& product = pending.mapped();
                const auto  current = GetRuntimeAssetRegistry()->Find(product.Metadata.assetID, product.Target);
                if (!current || current->Location.RelativeFile != product.Location.RelativeFile)
                    continue;
                lock.unlock();
                AssetBuildOptions options;
                options.Force  = true;
                options.Target = product.Target;
                auto started   = Start(pending.key(), options);
                if (auto* error = std::get_if<AssetError>(&started))
                    return AssetError {error->Code, product.Location.RelativeFile.ToString() + ": " + error->Message};
                return false;
            }
            return false;
        }
        // Once a document arrives, give the worker the rest of this slice to
        // hand off more. Never wait for the first document or run callbacks locked.
        const auto       deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(4);
        std::unique_lock lock(m_Job->Mutex);
        while (m_Job->Inspect.valid() && !m_Job->Cancel.load())
        {
            auto inspect = std::move(m_Job->Inspect);
            lock.unlock();
            inspect();
            if (std::chrono::steady_clock::now() >= deadline)
                break;
            lock.lock();
            m_Job->InspectionReady.wait_until(
                lock, deadline, [&] { return m_Job->Inspect.valid() || m_Job->Cancel.load(); });
        }
        if (lock.owns_lock())
            lock.unlock();
        if (m_Future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
            return false;
        auto result = m_Future.get();
        if (m_Job->Export)
        {
            // Publish the registry, but never treat a game export as an import editing the scene.
            m_RegistryChange = m_Project->GetRuntimeAssetRegistry();
            m_Job->FinishExport(std::get_if<AssetError>(&result));
            m_Job.reset();
            m_Exporting = false;
            return false;
        }
        const bool pictureBatch = bool(m_Job->Pictures);
        if (pictureBatch)
        {
            const auto&             ids = m_Job->Pictures->Sources;
            std::set<SourceAssetID> selected(ids.begin(), ids.end());
            for (auto& previous : m_JobSources)
                if (selected.count(previous.sourceAssetID))
                {
                    auto current = m_Project->GetSourceAssetDatabase().FindByID(previous.sourceAssetID);
                    RememberPictureEdit(previous, current.Import);
                }
            m_Job->Pictures.reset();
            if (PicturesFinished)
                PicturesFinished();
        }
        if (m_Job->Reply)
        {
            if (m_Job->Report)
            {
                if (m_Job->Report->contains("entries"))
                    m_RegistryChange = m_Project->GetRuntimeAssetRegistry();
                else
                    for (const auto& row : m_Job->Report->at("results"))
                        if (row.contains("source_id"))
                        {
                            const auto id = SourceAssetID::FromString(row.at("source_id").get<std::string>());
                            if (row.contains("error"))
                                m_ToolFailures[id] = row.at("error").at("message").get<std::string>();
                            else
                                m_ToolFailures.erase(id);
                        }
                *m_Job->Reply = std::move(*m_Job->Report);
            }
            else
                *m_Job->Reply = {
                    {"error", {{"code", "import_failed"}, {"message", std::get<AssetError>(result).Message}}}};
            m_Job->Reply.reset();
        }
        if (auto* error = std::get_if<AssetError>(&result))
        {
            m_Snapshot.State = error->Code == AssetErrorCode::Cancelled ? EditorAssetImportState::Cancelled :
                                                                          EditorAssetImportState::Failed;
            m_Snapshot.Error = std::move(*error);
        }
        else
        {
            m_Snapshot.State  = EditorAssetImportState::Succeeded;
            m_Snapshot.Result =
                std::make_shared<const AssetBuildGraphResult>(std::get<AssetBuildGraphResult>(std::move(result)));
            if (pictureBatch && m_Job->FirstError)
            {
                m_Snapshot.State = EditorAssetImportState::Failed;
                m_Snapshot.Error = m_Job->FirstError;
            }
            if (m_Snapshot.Target == EditorAssetTarget)
            {
                const auto& graph = *m_Snapshot.Result;
                m_ToolFailures.erase(graph.Root.Source);
                for (const auto& item : graph.CheckedSources)
                    m_ToolFailures.erase(item.Source);
            }
        }
        if (m_Snapshot.Source.IsValid())
        {
            auto& build  = m_Builds.at(m_Snapshot.SourcePath);
            build.Failed = m_Snapshot.State == EditorAssetImportState::Failed && m_Snapshot.Target == EditorAssetTarget;
            auto& status = build.Status;
            if (m_Snapshot.State == EditorAssetImportState::Cancelled)
                status = "Saved; build cancelled.";
            else if (m_Snapshot.Error)
                status = "Saved; build failed: " + m_Snapshot.Error->Message;
            else
            {
                const auto& graph     = *m_Snapshot.Result;
                const auto  published = [](const AssetBuildResult& build) {
                    return build.Disposition == AssetBuildDisposition::Published;
                };
                const auto count = published(graph.Root) +
                                   std::count_if(graph.Dependencies.begin(), graph.Dependencies.end(), published) +
                                   std::count_if(graph.Dependents.begin(), graph.Dependents.end(), published);
                status           = "Saved.";
                if (!graph.Dependents.empty() || !graph.Root.Warnings.empty() || count > 1)
                    status += " Rebuilt " + std::to_string(count) + (count == 1 ? " asset." : " assets.");
                for (const auto& warning : graph.Root.Warnings)
                    status += " " + warning;
            }
        }
        return true;
    }

    std::variant<std::monostate, AssetError> EditorAssetImportService::Cancel()
    {
        if (auto error = CheckOwner())
            return *error;
        if (m_Future.valid())
            m_Job->Stop();
        return std::monostate {};
    }

    std::variant<std::monostate, AssetError> EditorAssetImportService::CancelAndWait()
    {
        auto cancelled = Cancel();
        if (std::holds_alternative<AssetError>(cancelled))
            return cancelled;
        if (m_Future.valid())
        {
            m_Future.wait();
            (void)Poll();
        }
        return std::monostate {};
    }

    std::variant<std::monostate, AssetError> EditorAssetImportService::Shutdown()
    {
        if (std::this_thread::get_id() != m_Owner)
            return AssetError {AssetErrorCode::InvalidArgument, "Import shutdown requires its owner thread"};
        if (m_Closed)
            return std::monostate {};
        (void)CancelAndWait();
        m_Closed = true;
        return std::monostate {};
    }

    std::variant<EditorAssetImportSnapshot, AssetError> EditorAssetImportService::GetSnapshot() const
    {
        if (std::this_thread::get_id() != m_Owner)
            return AssetError {AssetErrorCode::InvalidArgument, "Import snapshot requires its owner thread"};
        if (m_Job && m_Job->Export)
        {
            EditorAssetImportSnapshot busy;
            busy.State = EditorAssetImportState::Building;
            return busy;
        }
        auto snapshot = m_Snapshot;
        if (m_Job)
        {
            snapshot.CancelRequested = m_Job->Cancel.load();
            std::lock_guard lock(m_Job->Mutex);
            snapshot.CurrentSource = m_Job->Progress.Source;
            snapshot.SessionError  = m_Job->FirstError;
            snapshot.SourcePath    = m_Job->Progress.Path;
            snapshot.Completed     = m_Job->Progress.Completed;
            snapshot.Total         = m_Job->Progress.Total;
            snapshot.Phase         = m_Job->Phase;
            // Importing/building precedes publication; the four publication
            // checkpoints occupy the remaining evenly spaced milestones.
            snapshot.ItemFraction = snapshot.Phase ? (int(*snapshot.Phase) + 1) / 4.0 : 0.0;
            if (m_Job->Progress.Finished)
                snapshot.ItemFraction = 0.0;
        }
        return snapshot;
    }

    std::variant<ImportSettingsSchema, AssetError>
    EditorAssetImportService::GetSettingsSchema(const std::string& name) const
    {
        if (auto error = CheckOwner())
            return *error;
        auto registry = m_Project->GetPluginHost().CreateImporters();
        if (auto* error = std::get_if<AssetError>(&registry))
            return *error;
        return std::get<ImporterRegistry>(registry).GetSettingsSchema(name);
    }

    std::variant<ImportSettingsSchema, AssetError>
    EditorAssetImportService::GetSettingsSchema(SourceAssetID source) const
    {
        if (auto error = CheckIdle())
            return *error;
        auto metadata = m_Project->GetSourceAssetDatabase().FindByID(source);
        if (!metadata.IsValid() || !metadata.Exists)
            return AssetError {AssetErrorCode::NotFound, "Inspection source is absent or Missing"};
        auto registry = m_Project->GetPluginHost().CreateImporters();
        if (auto* error = std::get_if<AssetError>(&registry))
            return *error;
        return std::get<ImporterRegistry>(registry).GetSettingsSchemaForSource(metadata.Path.GetPath(),
                                                                               metadata.Import.Importer);
    }

    std::variant<SourceInventory, AssetError> EditorAssetImportService::InspectSource(SourceAssetID source) const
    {
        if (auto error = CheckIdle())
            return *error;
        auto metadata = m_Project->GetSourceAssetDatabase().FindByID(source);
        if (!metadata.IsValid() || !metadata.Exists)
            return AssetError {AssetErrorCode::NotFound, "Inspection source is absent or Missing"};
        auto registry = m_Project->GetPluginHost().CreateImporters();
        if (auto* error = std::get_if<AssetError>(&registry))
            return *error;
        auto inspected = InspectInventory(*m_Project, std::get<ImporterRegistry>(registry), metadata);
        if (auto* inventory = std::get_if<SourceInventory>(&inspected); inventory && !inventory->Meshes.empty())
        {
            const auto build    = m_Project->GetProductStore().FindBuild(source, EditorAssetTarget);
            const auto registry = m_Project->GetRuntimeAssetRegistry();
            if (build)
            {
                const auto model = std::find_if(build->Products.begin(), build->Products.end(), [](const auto& item) {
                    return item.Metadata.Type == AssetType::Model;
                });
                if (model != build->Products.end())
                {
                    const auto bytes = ReadRegisteredProduct(m_ProductDirectory, *model);
                    if (const auto* data = std::get_if<std::vector<std::byte>>(&bytes))
                    {
                        const auto decoded = DecodeModelProduct(data->data(), data->size());
                        if (const auto* value = std::get_if<ModelData>(&decoded))
                        {
                            std::map<std::string, const ModelSectionIdentity*> identities;
                            for (const auto& section : value->SectionIdentities)
                                identities.emplace(section.ObjectKey, &section);
                            std::map<AssetID, std::vector<std::vector<uint32_t>>> counts, clusters;
                            for (auto& mesh : inventory->Meshes)
                            {
                                const auto identity = identities.find(mesh.ObjectKey);
                                if (identity == identities.end())
                                    continue;
                                auto product = registry->Find(identity->second->Mesh, EditorAssetTarget);
                                if (product && product->IsMeshAlias() && !product->Metadata.Dependencies.empty())
                                    product = registry->Find(product->Metadata.Dependencies.front(), EditorAssetTarget);
                                if (!product)
                                    continue;
                                const auto [entry, fresh] = counts.try_emplace(product->Metadata.assetID);
                                if (fresh)
                                {
                                    const auto meshBytes = ReadRegisteredProduct(m_ProductDirectory, *product);
                                    if (const auto* payload = std::get_if<std::vector<std::byte>>(&meshBytes))
                                    {
                                        const auto geometry = DecodeMeshProduct(payload->data(), payload->size());
                                        if (const auto* imported = std::get_if<MeshData>(&geometry))
                                        {
                                            entry->second.resize(imported->Sections.size());
                                            auto& sections = clusters[product->Metadata.assetID];
                                            sections.resize(imported->Sections.size());
                                            MeshletData legacy;
                                            if (imported->Meshlets.Records.empty())
                                                legacy = BuildMeshlets(*imported);
                                            const auto& ranges = legacy.Ranges.empty() ? imported->Meshlets.Ranges : legacy.Ranges;
                                            for (size_t i = 0; i < ranges.size(); ++i)
                                                sections[i % sections.size()].push_back(ranges[i].IndexCount);
                                            for (size_t section = 0; section < imported->Sections.size(); ++section)
                                            {
                                                auto& triangles = entry->second[section];
                                                triangles.push_back(imported->Sections[section].IndexCount / 3);
                                                for (const auto& lod : imported->Lods)
                                                    triangles.push_back(lod.SectionCounts[section] / 3);
                                            }
                                        }
                                    }
                                }
                                const auto section = identity->second->Section;
                                if (section < entry->second.size())
                                {
                                    mesh.LodTriangles = entry->second[section];
                                    mesh.LodMeshlets = clusters.at(product->Metadata.assetID)[section];
                                }
                            }
                        }
                    }
                }
            }
        }
        if (auto* inventory = std::get_if<SourceInventory>(&inspected); inventory && !inventory->Materials.empty())
        {
            const auto lower = [](std::string text) {
                std::transform(
                    text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
                return text;
            };
            // Read only published material products. Current remaps take priority;
            // ties use the registry's stable AssetID order, independent of scan order.
            // Own-source materials cannot be remap inputs without a dependency cycle.
            std::map<std::string, AssetID> materials;
            auto                           products = m_Project->GetRuntimeAssetRegistry()->GetAllProducts();
            std::sort(products.begin(), products.end(), [](const auto& a, const auto& b) {
                return a.Metadata.assetID < b.Metadata.assetID;
            });
            for (const auto& product : products)
                if (product.Target == EditorAssetTarget && product.Metadata.Type == AssetType::Material &&
                    product.Metadata.assetID.GetSourceID() != source)
                {
                    auto bytes = ReadRegisteredProduct(m_ProductDirectory, product);
                    if (auto* data = std::get_if<std::vector<std::byte>>(&bytes))
                    {
                        auto decoded = DecodeMaterialProduct(data->data(), data->size());
                        if (auto* material = std::get_if<MaterialData>(&decoded))
                            materials.emplace(lower(material->Name), product.Metadata.assetID);
                    }
                }
            for (auto& slot : inventory->Materials)
                if (!slot.SuggestedMaterial)
                    if (auto found = materials.find(lower(slot.SourceName)); found != materials.end())
                        slot.SuggestedMaterial = found->second;
        }
        return inspected;
    }

    std::variant<std::vector<SourceAssetMetadata>, AssetError> EditorAssetImportService::GetSources() const
    {
        if (auto error = CheckIdle())
            return *error;
        return m_Project->GetSourceAssetDatabase().GetAllSources();
    }

    std::vector<SourceAssetMetadata> EditorAssetImportService::GetKnownSources() const
    {
        return m_Future.valid() ? m_JobSources : m_Project->GetSourceAssetDatabase().GetAllSources();
    }

    std::variant<ImporterRegistry, AssetError> EditorAssetImportService::CreateImporters() const
    {
        return m_Project->GetPluginHost().CreateImporters();
    }

    std::variant<std::monostate, AssetError> EditorAssetImportService::RefreshSources()
    {
        if (auto error = CheckIdle())
            return *error;
        auto refreshed = m_Project->RefreshAssets();
        if (auto* error = std::get_if<AssetError>(&refreshed))
            return *error;
        m_ContentMounts = m_Project->GetContentMounts();
        m_ReadOnlyMounts.clear();
        for (const auto& [prefix, directory] : m_ContentMounts)
            if (m_Project->IsReadOnly(AssetPath(std::filesystem::u8path(prefix + "/probe"))))
                m_ReadOnlyMounts.insert(prefix);
        m_RegistryChange = m_Project->GetRuntimeAssetRegistry();
        return std::monostate {};
    }

    std::variant<std::monostate, AssetError> EditorAssetImportService::MoveSourceAsset(SourceAssetID    source,
                                                                                       const AssetPath& destination)
    {
        if (auto error = CheckIdle())
            return *error;
        return m_Project->MoveSourceAsset(source, destination);
    }

    std::variant<SourceAssetDeletionPlan, AssetError>
    EditorAssetImportService::PlanSourceAssetDeletion(SourceAssetID source)
    {
        if (auto error = CheckIdle())
            return *error;
        return m_Project->PlanSourceAssetDeletion(source);
    }

    std::variant<std::monostate, AssetError> EditorAssetImportService::DeleteSourceAsset(SourceAssetID source)
    {
        if (auto error = CheckIdle())
            return *error;
        auto deleted = m_Project->DeleteSourceAsset(source);
        if (auto* error = std::get_if<AssetError>(&deleted))
            return std::move(*error);
        m_RegistryChange = std::get<Ref<const AssetRegistry>>(std::move(deleted));
        return std::monostate {};
    }

    std::variant<std::monostate, AssetError>
    EditorAssetImportService::SetSourceImportConfiguration(SourceAssetID                    source,
                                                           const SourceImportConfiguration& configuration,
                                                           const std::string*               records)
    {
        if (auto error = CheckIdle())
            return *error;
        auto previous = m_Project->GetSourceAssetDatabase().FindByID(source);
        auto saved    = m_Project->SetSourceImportConfiguration(source, configuration, records);
        if (std::holds_alternative<std::monostate>(saved) &&
            (!previous.SpriteRecords.empty() || configuration.Settings.count("sprites")))
            RememberPictureEdit(previous, configuration, records);
        return saved;
    }

    void EditorAssetImportService::RememberPictureEdit(SourceAssetMetadata&             previous,
                                                       const SourceImportConfiguration& configuration,
                                                       const std::string*               records)
    {
        if ((records && *records != previous.SpriteRecords) || configuration.Settings != previous.Import.Settings ||
            configuration.Importer != previous.Import.Importer)
        {
            auto& history = m_PictureHistory[previous.sourceAssetID];
            history.Undo.push_back({std::move(previous.Import), std::move(previous.SpriteRecords)});
            history.Redo.clear();
        }
    }

    bool EditorAssetImportService::CanRestorePicture(SourceAssetID source, bool redo) const
    {
        auto found = m_PictureHistory.find(source);
        return found != m_PictureHistory.end() && !(redo ? found->second.Redo : found->second.Undo).empty();
    }

    std::variant<std::monostate, AssetError> EditorAssetImportService::RestorePicture(SourceAssetID source, bool redo)
    {
        if (auto error = CheckIdle())
            return *error;
        if (!CanRestorePicture(source, redo))
            return AssetError {AssetErrorCode::InvalidArgument, "No picture change to restore"};
        auto& history  = m_PictureHistory.at(source);
        auto& from     = redo ? history.Redo : history.Undo;
        auto& to       = redo ? history.Undo : history.Redo;
        auto  previous = m_Project->GetSourceAssetDatabase().FindByID(source);
        auto  saved    = m_Project->SetSourceImportConfiguration(source, from.back().Settings, &from.back().Records);
        if (auto* error = std::get_if<AssetError>(&saved))
            return *error;
        to.push_back({std::move(previous.Import), std::move(previous.SpriteRecords)});
        from.pop_back();
        return std::monostate {};
    }

    std::variant<std::vector<ModelMaterialSlot>, AssetError>
    EditorAssetImportService::GetModelMaterialSlots(SourceAssetID source) const
    {
        if (auto error = CheckIdle())
            return *error;
        return m_Project->GetModelMaterialSlots(source, EditorAssetTarget);
    }

    std::variant<std::monostate, AssetError>
    EditorAssetImportService::SetModelMaterialRemap(SourceAssetID          source,
                                                    const std::string&     slot,
                                                    std::optional<AssetID> material)
    {
        if (auto error = CheckIdle())
            return *error;
        return m_Project->SetModelMaterialRemap(source, slot, material, EditorAssetTarget);
    }

    std::variant<ModelMaterialExtractionResult, AssetError>
    EditorAssetImportService::ExtractModelMaterials(SourceAssetID                   source,
                                                    const std::filesystem::path&    directory,
                                                    const std::vector<std::string>& slots)
    {
        if (auto error = CheckIdle())
            return *error;
        auto result      = m_Project->ExtractModelMaterials(source, directory, slots, EditorAssetTarget);
        m_RegistryChange = m_Project->GetRuntimeAssetRegistry();
        return result;
    }

    std::variant<std::optional<Ref<const AssetRegistry>>, AssetError>
    EditorAssetImportService::ConsumeRuntimeRegistryChange()
    {
        if (auto error = CheckOwner())
            return *error;
        if (!m_RegistryChange)
            return std::optional<Ref<const AssetRegistry>> {};
        return std::optional<Ref<const AssetRegistry>>(std::exchange(m_RegistryChange, nullptr));
    }

    std::variant<std::vector<AssetError>, AssetError> EditorAssetImportService::GetProjectWarnings() const
    {
        if (auto error = CheckIdle())
            return *error;
        return m_Project->GetAssetWarnings();
    }
    std::variant<std::monostate, AssetError> EditorAssetImportService::ExtractModelTextures(SourceAssetID source)
    {
        if (auto error = CheckIdle())
            return *error;
        const auto metadata = m_Project->GetSourceAssetDatabase().FindByID(source);
        if (!metadata.IsValid() || m_Project->IsReadOnly(metadata.Path) || CanUndoTextureExtraction(source))
            return AssetError {AssetErrorCode::InvalidArgument, "Cannot extract textures for this source"};
        const auto path   = ResolveSourcePath(metadata.Path);
        auto       parsed = DiscoverModelCpuInputs(path);
        if (auto* error = std::get_if<AssetError>(&parsed))
            return *error;
        auto       config = metadata.Import;
        Extraction undo;
        auto       rollback = [&](AssetError error) {
            std::error_code ec;
            for (const auto& [file, digest] : undo.Files)
            {
                std::filesystem::remove(file, ec);
                std::filesystem::remove(std::filesystem::path(file) += ".kmeta", ec);
            }
            (void)RefreshSources();
            return error;
        };
        for (auto& [ref, image] : std::get<ImportedModelData>(parsed).Images)
        {
            auto key = "texture.extract." + ref;
            if (config.Settings.count(key))
                continue;
            TextureImportSettings settings;
            settings.GenerateMips = false;
            auto decoded = ParseTextureBytes("image." + image.Format, image.Bytes, settings);
            const auto* raster = std::get_if<TextureData>(&decoded);
            if (!raster)
                continue;
            // Only create registered image extensions. Preserve other stb rasters as PNG.
            static const std::set<std::string> formats {"png", "jpg", "jpeg", "bmp", "tga", "dds", "hdr", "ktex"};
            if (!formats.count(image.Format) &&
                (raster->Format != TexturePixelFormat::RGBA8 ||
                 !EncodeEmbeddedPng(image, raster->Width, raster->Height, raster->Mips.front().Pixels.data())))
                return rollback({AssetErrorCode::InvalidData, "Cannot extract " + image.Format});
            auto file = path.parent_path() / std::filesystem::u8path(
                path.stem().u8string() + "_texture_" + ref.substr(1) + "." + image.Format);
            std::error_code ec;
            if (std::filesystem::exists(std::filesystem::path(file) += ".kmeta", ec) || ec)
                return rollback({AssetErrorCode::IoError, "Existing texture metadata for " + file.u8string()});
            auto written = WriteProductFile(file, image.Bytes);
            if (auto* error = std::get_if<AssetError>(&written))
                return rollback(*error);
            undo.Files[file]     = ComputeContentDigest(image.Bytes);
            config.Settings[key] = undo.Overrides[key] = file.filename().u8string();
        }
        if (undo.Files.empty())
            return AssetError {AssetErrorCode::InvalidData, "No supported embedded textures to extract"};
        auto refreshed = RefreshSources();
        if (auto* error = std::get_if<AssetError>(&refreshed))
            return rollback(*error);
        for (const auto& [file, digest] : undo.Files)
            if (!m_Project->GetSourceAssetDatabase().FindIDByPath(LogicalSourcePath(file)).IsValid())
                return rollback(
                    {AssetErrorCode::InvalidData, "Unregistered texture format " + file.extension().string()});
        auto saved = SetSourceImportConfiguration(source, config);
        if (auto* error = std::get_if<AssetError>(&saved))
            return rollback(*error);
        m_Extractions.emplace(source, std::move(undo));
        return std::monostate {};
    }

    std::variant<std::monostate, AssetError> EditorAssetImportService::UndoTextureExtraction(SourceAssetID source)
    {
        if (auto error = CheckIdle())
            return *error;
        if (!CanUndoTextureExtraction(source))
            return AssetError {AssetErrorCode::InvalidArgument, "No extraction to undo"};
        auto        config = m_Project->GetSourceAssetDatabase().FindByID(source).Import;
        const auto& undo   = m_Extractions.at(source);
        for (const auto& [key, name] : undo.Overrides)
        {
            if (config.Settings[key] != name)
                return AssetError {AssetErrorCode::InvalidData, "Texture mapping changed since extraction"};
            config.Settings.erase(key);
        }
        std::vector<SourceAssetID> files;
        for (const auto& [file, digest] : undo.Files)
        {
            auto id    = m_Project->GetSourceAssetDatabase().FindIDByPath(LogicalSourcePath(file));
            auto bytes = ReadProductFile(file);
            if (!id.IsValid() || !std::holds_alternative<std::vector<std::byte>>(bytes) ||
                ComputeContentDigest(std::get<std::vector<std::byte>>(bytes)) != digest)
                return AssetError {AssetErrorCode::InvalidData, "Extracted file changed: " + file.u8string()};
            auto plan = PlanSourceAssetDeletion(id);
            if (auto* error = std::get_if<AssetError>(&plan))
                return *error;
            for (const auto& dependent : std::get<SourceAssetDeletionPlan>(plan).Dependents)
                if (dependent.sourceAssetID != source)
                    return AssetError {AssetErrorCode::InvalidData, "Another source uses " + file.u8string()};
            files.push_back(id);
        }
        auto saved = SetSourceImportConfiguration(source, config);
        if (auto* error = std::get_if<AssetError>(&saved))
            return *error;
        m_Extractions.erase(source);
        for (auto id : files)
        {
            auto deleted = DeleteSourceAsset(id);
            if (auto* error = std::get_if<AssetError>(&deleted))
                return *error;
        }
        return std::monostate {};
    }
} // namespace Kans
