#include "Tools.h"
#include "Kans3D/RHI/Vulkan/VulkanDevice.h"
#include "Kans3D/Asset/Manager/AssetManager.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <future>
#include <regex>
#include "Kans3D/Scene/Scene.h"
#include "KansEditorCore/EditorAssetImportService.h"

namespace Kans::CLI
{
    namespace
    {
        Json Schema(Json properties = Json::object(), Json required = Json::array())
        {
            return {{"type", "object"},
                    {"properties", std::move(properties)},
                    {"required", std::move(required)},
                    {"additionalProperties", false}};
        }

        Json Field(const char* type, const char* description) { return {{"type", type}, {"description", description}}; }

        Json Bounded(const char* type, const char* description, double lower, double upper, double defaultValue)
        {
            auto field       = Field(type, description);
            field["minimum"] = lower;
            field["maximum"] = upper;
            field["default"] = defaultValue;
            return field;
        }

        std::vector<std::string> ScenePaths(const Project& project)
        {
            std::vector<std::string> scenes;
            const auto&              config = project.GetConfig();
            for (const auto& entry : fs::recursive_directory_iterator(config.AssetDirectory))
                if (entry.is_regular_file() && entry.path().extension() == ".kans")
                    scenes.push_back(entry.path().lexically_relative(config.RootDirectory).generic_u8string());
            std::sort(scenes.begin(), scenes.end());
            return scenes;
        }

        std::string Revision(const Project& project, const SourceAssetMetadata& source)
        {
            if (!source.Exists)
                return {};
            const auto path    = project.ResolveSourcePath(source.Path);
            auto       sidecar = path;
            sidecar += ".kmeta";
            std::error_code error;
            const auto      settingsTime = fs::last_write_time(sidecar, error).time_since_epoch().count();
            return std::to_string(source.last_edit_time.time_since_epoch().count()) + '/' +
                   std::to_string(source.FileSize) + '/' + std::to_string(settingsTime) + '/' + source.Path.ToString();
        }

        fs::path ImportStatusFile(const Project& project)
        {
            return project.GetConfig().CacheDirectory / "CliImportFailures.json";
        }
    } // namespace

    const std::vector<ToolDefinition>& Definitions()
    {
        static const auto definitions = [] {
            const auto scene   = Field("string", "Scene path relative to the project root, or an absolute path.");
            const auto entity  = Field("string", "Entity UUID as an unsigned decimal string.");
            auto       paths   = Field("array", "Source paths relative to the assets folder, or absolute paths.");
            paths["items"]     = {{"type", "string"}};
            auto quality       = Field("string", "Rendering quality preset.");
            quality["enum"]    = {"low", "medium", "high", "epic"};
            quality["default"] = "high";
            auto size          = Field("string", "Output dimensions WxH in pixels, each from 1 to 8192.");
            size["pattern"]    = "^[1-9][0-9]{0,3}x[1-9][0-9]{0,3}$";
            auto tools         = std::vector<ToolDefinition> {
                {Tool::ProjectInfo,
                 "project_info",
                 "Report the project name, root, engine version, scenes and asset state.",
                 Schema()},
                {Tool::AssetsList,
                 "assets_list",
                 "List registered sources and their imported products and state.",
                 Schema({{"type", Field("string", "Product type, such as Material or VideoClip.")},
                         {"path", Field("string", "Asset-relative path glob. ** matches across directories.")}})},
                {Tool::AssetsImport,
                 "assets_import",
                 "Import selected assets, or all registered sources, and return per-source results.",
                 Schema(
                     {{"paths", paths}, {"force", Field("boolean", "Rebuild even current products.")},
                      {"all", Field("boolean", "Import all sources instead of selecting paths.")}})},
                {Tool::SceneValidate,
                 "scene_validate",
                 "Resolve scene references and compile the scene render pipelines.",
                 Schema({{"scene", scene}}, {"scene"})},
                {Tool::SceneInspect,
                 "scene_inspect",
                 "Read the scene hierarchy and serialized component fields.",
                 Schema(
                     {{"scene", scene},
                      {"entity", entity},
                      {"tag", Field("string", "Find entities with this exact tag.")},
                      {"depth", Bounded("integer", "Maximum child depth from each selected entity.", 0, 65535, 65535)}},
                     {"scene"})},
                {Tool::RenderFrame,
                 "render_frame",
                 "Evaluate Play mode at a scene time and write the last temporal frame as PNG.",
                 Schema(
                     {{"scene", scene},
                      {"time", Bounded("number", "Scene time in seconds.", 0, 86400, 0)},
                      {"size", size},
                      {"out",
                       Field("string", "Output PNG path relative to the current working directory, or absolute.")},
                      {"camera", entity},
                      {"strictRayMaterials", Field("boolean", "Fail if a shader lacks a supported ray tracing surface.")},
                      {"measure", Field("boolean", "Return brightness, clipping, saturation and hues.")},
                      {"reference", Field("string", "Reference PNG for pixel difference.")},
                      {"view", Field("object", "Free camera with position and target triples.")},
                      {"views", Field("array", "Additional render overrides, each with its own out.")},
                      {"quality", quality},
                      {"frames",
                       Bounded("integer", "Frames to render at the requested time for temporal history.", 1, 1024, 8)},
                      {"settle",
                       Bounded("number", "Seconds of fixed-step simulation before the requested time.", 0, 86400, 2)}},
                     {"scene", "time", "size", "out"})},
                {Tool::Operation,
                 "scene_operation",
                 "Call a session operation. Start with search or describe. Use @open as scene for inspection, "
                 "validation or rendering unsaved changes. In editor mode use selection, select, focus, camera, set_camera, viewport, set_viewport, panels, show_panel, focus_panel, open_asset, play_state or capture.",
                 Schema({{"name", Field("string", "Operation name")}, {"args", Field("object", "Operation arguments")}},
                        {"name"})}};
            auto expose = [&](Tool id, const char* name, const char* description, const char* operation) {
                for (auto& item : SceneOperations::Catalog())
                    if (item.at("name") == operation)
                    {
                        tools.push_back({id, name, description, item.at("schema")});
                        return;
                    }
                throw std::logic_error("Missing operation");
            };
            expose(Tool::Read,
                   "scene_read",
                   "Read a dotted path from the active scene or an entity by string ID, name or hierarchy path.",
                   "read");
            expose(Tool::Write,
                   "scene_write",
                   "Edit a dotted field on the active scene or entity. Use scene_operation save to persist.",
                   "write");
            expose(Tool::Batch,
                   "scene_batch",
                   "Atomic steps with op and arguments. Use as on creation and $alias in later steps.",
                   "batch");
            return tools;
        }();
        return definitions;
    }

    const ToolDefinition& Definition(Tool tool) { return Definitions().at(static_cast<size_t>(tool)); }

    void CheckArguments(const ToolDefinition& tool, const Json& arguments)
    {
        if (!arguments.is_object())
            throw std::invalid_argument("Arguments must be an object");
        if (tool.Id == Tool::Read || tool.Id == Tool::Write || tool.Id == Tool::Batch)
            return; // Core validates operation schemas.
        for (const auto& required : tool.Schema.at("required"))
            if (!arguments.contains(required.get<std::string>()))
                throw std::invalid_argument("Missing argument " + required.get<std::string>());
        const auto& properties = tool.Schema.at("properties");
        for (const auto& [name, value] : arguments.items())
        {
            if (!properties.contains(name))
                throw std::invalid_argument("Unknown argument " + name);
            const auto& field = properties.at(name);
            const auto& type  = field.at("type");
            const bool  matching =
                (type == "string" && value.is_string() && !value.get_ref<const std::string&>().empty()) ||
                (type == "object" && value.is_object()) || (type == "integer" && value.is_number_integer()) ||
                (type == "number" && value.is_number()) || (type == "boolean" && value.is_boolean()) ||
                (name == "views" && value.is_array()) ||
                (type == "array" && value.is_array() && std::all_of(value.begin(), value.end(), [](const auto& item) {
                     return item.is_string() && item != "";
                 }));
            if (!matching)
                throw std::invalid_argument("Invalid value for " + name);
            if (field.contains("minimum"))
            {
                const auto number = value.get<double>();
                if (!std::isfinite(number) || number < field.at("minimum").get<double>() ||
                    number > field.at("maximum").get<double>())
                    throw std::invalid_argument("Out of range argument " + name);
            }
            if (field.contains("enum") &&
                std::find(field["enum"].begin(), field["enum"].end(), value) == field["enum"].end())
                throw std::invalid_argument("Invalid value for " + name);
            if (field.contains("pattern"))
            {
                const auto size = value.get<std::string>();
                if (!std::regex_match(size, std::regex(field["pattern"].get<std::string>())) ||
                    std::stoi(size) > 8192 || std::stoi(size.substr(size.find('x') + 1)) > 8192)
                    throw std::invalid_argument("Expected size WxH, with dimensions from 1 to 8192");
            }
        }
        if (tool.Id == Tool::SceneInspect && arguments.contains("entity") && arguments.contains("tag"))
            throw std::invalid_argument("Choose either entity or tag");
        if (tool.Id == Tool::AssetsImport &&
            arguments.value("all", false) == !arguments.value("paths", Json::array()).empty())
            throw std::invalid_argument("Specify paths or all");
        for (const auto name : {"entity", "camera"})
            if (arguments.contains(name))
            {
                const auto value = arguments.at(name).get<std::string>();
                if (value.find_first_not_of("0123456789") != std::string::npos)
                    throw std::invalid_argument("Expected a decimal UUID for " + std::string(name));
                try
                {
                    static_cast<void>(std::stoull(value));
                }
                catch (const std::out_of_range&)
                {
                    throw std::invalid_argument("UUID out of range for " + std::string(name));
                }
            }
    }

    Json Error(std::string code, std::string message, const fs::path& path)
    {
        Json error = {{"code", std::move(code)}, {"message", std::move(message)}};
        if (!path.empty())
            error["path"] = path.generic_u8string();
        return {{"error", std::move(error)}};
    }

    HeadlessTools::HeadlessTools(const fs::path& project, bool live, OperationAccess access) :
        m_Session(project), m_Operations(m_Session.GetProject().GetConfig().RootDirectory, access), m_Access(access),
        m_Live(live)
    {
        const auto& opened          = m_Session.GetProject();
        m_Operations.GameAssets = [this] {
            auto& project = m_Session.GetProject();
            auto registry = project.GetRuntimeAssetRegistry();
            if (!m_Assets)
            {
                AssetManagerSpecification spec;
                spec.Target = EditorAssetTarget;
                m_Assets = std::make_shared<AssetManager>(project.CreateAssetProvider(), registry, spec);
            }
            else if (registry != m_Assets->GetRegistry())
            {
                auto changes = m_Assets->SetRegistry(registry);
                if (auto error = std::get_if<AssetError>(&changes))
                    throw std::runtime_error(error->Message);
            }
            return m_Assets.get();
        };
        m_Operations.AssetDirectory = opened.GetConfig().AssetDirectory;
        m_Operations.AssetRows      = [this]() { return AssetsList(Json::object()).at("assets"); };
        std::ifstream input(ImportStatusFile(opened));
        const auto    status = input ? Json::parse(input, nullptr, false) : Json();
        if (!live && !status.is_object())
            return;
        for (const auto& source : EditorAssetImportService::SortedSources(opened))
        {
            const auto revision = Revision(opened, source);
            if (live)
                m_SourceRevisions[source.sourceAssetID] = revision;
            const auto id = source.sourceAssetID.ToString();
            if (status.contains(id))
            {
                const auto& entry = status.at(id);
                if (entry.is_object() && entry.contains("revision") && entry.at("revision") == revision &&
                    entry.contains("message") && entry.at("message").is_string())
                    m_ImportFailures[source.sourceAssetID] = entry.at("message").get<std::string>();
            }
        }
    }

    void HeadlessTools::SaveImportFailures() const
    {
        const auto& project   = m_Session.GetProject();
        const auto  path      = ImportStatusFile(project);
        auto        temporary = path;
        temporary += ".tmp";
        Json status = Json::object();
        for (const auto& [id, message] : m_ImportFailures)
            status[id.ToString()] = {{"revision", Revision(project, project.GetSourceAssetDatabase().FindByID(id))},
                                     {"message", message}};
        std::ofstream output(temporary, std::ios::binary);
        output << status.dump(-1, ' ', false, Json::error_handler_t::replace);
        output.close();
        if (!output)
            throw std::runtime_error("Cannot write import status " + path.u8string());
        fs::rename(temporary, path);
    }

    Json HeadlessTools::Invoke(Tool tool, const Json& arguments)
    {
        if (tool == Tool::Read || tool == Tool::Write || tool == Tool::Batch)
            return m_Operations.Call(tool == Tool::Read ? "read" : tool == Tool::Write ? "write" : "batch", arguments);
        if (tool == Tool::Operation)
            return m_Operations.Call(arguments.at("name").get<std::string>(), arguments.value("args", Json::object()));
        if (tool == Tool::AssetsImport && m_Access == OperationAccess::Read)
            return Error("access_denied", "Import requires edit access");
        Reload(tool);
        switch (tool)
        {
            case Tool::ProjectInfo:
                return ProjectInfo();
            case Tool::AssetsList:
                return AssetsList(arguments);
            case Tool::AssetsImport:
                return AssetsImport(arguments);
            case Tool::SceneValidate:
            case Tool::SceneInspect:
            case Tool::RenderFrame:
                return Scenes(tool, arguments);
        }
        throw std::logic_error("Unknown tool");
    }

    Json HeadlessTools::AssetsList(const Json& arguments) const
    {
        return EditorAssetImportService::ListAssets(m_Session.GetProject(), arguments, m_ImportFailures);
    }

    Json HeadlessTools::ProjectInfo()
    {
        const auto&           project = m_Session.GetProject();
        const auto&           config  = project.GetConfig();
        auto                  scenes  = ScenePaths(project);
        Json                  counts = Json::object(), pending = Json::array(), failed = Json::array();
        const auto            listing = AssetsList(Json::object());
        std::set<std::string> pendingIds, failedIds;
        for (const auto& row : listing.at("assets"))
        {
            auto& count   = counts[row.at("type").get<std::string>()];
            count         = count.is_null() ? 1 : count.get<size_t>() + 1;
            const auto id = row.at("source_id").get<std::string>();
            if (row.at("state") == "stale" && row.at("type") != "Unknown" && row.at("type") != "Scene" &&
                pendingIds.insert(id).second)
                pending.push_back(row.at("source_path"));
            if (row.at("state") == "failed" && failedIds.insert(id).second)
                failed.push_back({{"path", row.at("source_path")}, {"error", row.at("error")}});
        }
        counts["Scene"] = scenes.size();
        Json adapter;
        try
        {
            const auto identity = RenderHardware::GetVulkanDeviceIdentity(*m_Session.Device());
            adapter = {{"name", identity.GPU}, {"reason", identity.SelectionReason}};
        }
        catch (const std::exception& error)
        {
            adapter = {{"error", error.what()}};
        }
        return {{"name", config.Name},
                {"adapter", std::move(adapter)},
                {"root", config.RootDirectory.generic_u8string()},
                {"engine_version", PluginEngineVersion},
                {"scenes", std::move(scenes)},
                {"asset_counts", std::move(counts)},
                {"pending_imports", std::move(pending)},
                {"failed_imports", std::move(failed)}};
    }

    Json HeadlessTools::Build(const std::vector<SourceAssetID>& sources, bool force, bool verifyProducts)
    {
        auto& project            = m_Session.GetProject();
        auto  worker             = std::async(std::launch::async, [&project, &sources, force, verifyProducts] {
            Json                                 results = Json::array();
            std::map<SourceAssetID, std::string> failures;
            AssetBuildOptions                    options;
            options.Target            = EditorAssetTarget;
            options.Force             = force;
            options.VerifyProducts    = verifyProducts;
            options.RebuildDependents = true;
            using Clock = std::chrono::steady_clock;
            std::map<SourceAssetID, Clock::time_point> started;
            std::map<SourceAssetID, double> elapsed;
            options.SourceProgress = [&](const AssetSourceProgress& progress) {
                const auto now   = Clock::now();
                const auto start = started.try_emplace(progress.Source, now).first;
                if (progress.Finished)
                    elapsed[progress.Source] = std::chrono::duration<double, std::milli>(now - start->second).count();
                EditorAssetImportService::ReportProgress(progress);
            };
            auto importers = project.GetPluginHost().CreateImporters();
            if (auto error = std::get_if<AssetError>(&importers))
                throw std::runtime_error(error->Message);
            Project::BuildReport batch;
            auto outcomes = project.BuildAssets(sources, options, std::get<ImporterRegistry>(importers), &batch);
            for (const auto& outcome : outcomes)
                if (auto error = std::get_if<AssetError>(&outcome); error && error->Code == AssetErrorCode::Cancelled)
                    throw std::runtime_error(error->Message);
            std::map<SourceAssetID, const AssetBuildResult*> products;
            for (const auto& item : batch.Built)
                products.emplace(item.Source, &item);
            auto path = [&](SourceAssetID id) { return project.GetSourceAssetDatabase().FindByID(id).Path.ToString(); };
            auto reported = sources;
            reported.insert(reported.end(), batch.Dependents.begin(), batch.Dependents.end());
            for (auto id : reported)
            {
                Json result = {{"source_id", id.ToString()}, {"source_path", path(id)}, {"milliseconds", elapsed[id]}};
                if (auto item = products.find(id); item != products.end())
                {
                    result["state"] = item->second->Disposition == AssetBuildDisposition::Published ? "imported" : "current";
                    result["warnings"] = item->second->Warnings;
                }
                else
                {
                    const auto blocked = batch.Blocked.find(id);
                    const auto message = blocked != batch.Blocked.end() ? "Blocked by " + path(blocked->second) :
                                         batch.Failed.at(id).Message;
                    result["state"] = blocked != batch.Blocked.end() ? "blocked" : "failed";
                    if (blocked != batch.Blocked.end())
                        result["blocked_by"] = blocked->second.ToString();
                    result["error"] = Error("import_failed", message).at("error");
                    failures[id] = message;
                }
                results.push_back(std::move(result));
            }
            return std::make_tuple(std::move(results), std::move(failures), std::move(reported));
        });
        auto [results, failures, reported] = worker.get();
        bool statusChanged       = !failures.empty();
        for (const auto id : reported)
        {
            statusChanged |= m_ImportFailures.erase(id) != 0;
            if (m_Live)
                m_SourceRevisions[id] = Revision(project, project.GetSourceAssetDatabase().FindByID(id));
        }
        const bool failed = !failures.empty();
        m_ImportFailures.merge(failures);
        if (statusChanged)
            SaveImportFailures();
        auto result       = failed ? Error("import_failed", "One or more source imports failed") : Json::object();
        result["results"] = std::move(results);
        return result;
    }

    static bool CanImport(const ImporterRegistry& importers, const SourceAssetMetadata& source)
    {
        return !source.Import.Importer.empty() || importers.Supports(source.Path.GetPath());
    }

    Json HeadlessTools::AssetsImport(const Json& arguments)
    {
        std::vector<SourceAssetID> selected;
        Json                       missing   = Json::array();
        auto&                      project   = m_Session.GetProject();
        const auto                 sources   = EditorAssetImportService::SortedSources(project);
        const auto                 importers = project.GetPluginHost().CreateImporters();
        if (const auto* error = std::get_if<AssetError>(&importers))
            return Error("import_failed", error->Message);
        const auto& registry = std::get<ImporterRegistry>(importers);
        if (arguments.value("all", false))
        {
            for (const auto& source : sources)
                if (CanImport(registry, source))
                    selected.push_back(source.sourceAssetID);
        }
        else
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
                    missing.push_back(
                        {{"source_path", path.generic_u8string()},
                         {"state", "failed"},
                         {"error", Error("asset_not_found", "Source is not registered", path).at("error")}});
                else if (!CanImport(registry, *found))
                {
                    const auto message = path.extension() == ".kans"
                        ? "Scenes are loaded directly. Use KansCLI scene validate to check this scene."
                        : "This source format has no registered importer.";
                    missing.push_back(
                        {{"source_path", path.generic_u8string()},
                         {"state", "failed"},
                         {"error", Error("not_importable", message, path).at("error")}});
                }
                else if (std::find(selected.begin(), selected.end(), found->sourceAssetID) == selected.end())
                    selected.push_back(found->sourceAssetID);
            }
        }
        auto result = Build(selected, arguments.value("force", false), true);
        if (!missing.empty())
            result["error"] = Error("import_failed", "One or more source imports failed").at("error");
        for (auto& item : missing)
            result["results"].push_back(std::move(item));
        return result;
    }

    void HeadlessTools::Reload(Tool tool)
    {
        if (!m_Live || m_Access == OperationAccess::Read)
            return;
        auto&      project   = m_Session.GetProject();
        const auto refreshed = project.RefreshAssets();
        if (const auto* error = std::get_if<AssetError>(&refreshed))
            throw std::runtime_error(error->Message);
        std::optional<ImporterRegistry> importers;
        std::set<SourceAssetID>         changed;
        for (const auto& source : EditorAssetImportService::SortedSources(project))
        {
            const auto id       = source.sourceAssetID;
            auto       revision = Revision(project, source);
            if (m_SourceRevisions[id] != revision)
            {
                m_ImportFailures.erase(id);
                if (tool != Tool::AssetsImport)
                {
                    if (!importers)
                    {
                        auto registry = project.GetPluginHost().CreateImporters();
                        if (const auto* error = std::get_if<AssetError>(&registry))
                            throw std::runtime_error(error->Message);
                        importers.emplace(std::get<ImporterRegistry>(std::move(registry)));
                    }
                    if (CanImport(*importers, source))
                    {
                        if (source.Exists)
                            changed.insert(id);
                    }
                    else
                        for (const auto reader : project.GetProductStore().FindDependents(id, EditorAssetTarget))
                            changed.insert(reader);
                }
                m_SourceRevisions[id] = std::move(revision);
            }
        }
        if (!changed.empty())
            Build({changed.begin(), changed.end()}, false, false);
    }

    Json HeadlessTools::LoadSceneSources(const Scene& scene)
    {
        if (m_Access == OperationAccess::Read)
            return Json::object();
        const auto&             project  = m_Session.GetProject();
        const auto              registry = project.GetRuntimeAssetRegistry();
        std::set<SourceAssetID> sources, checked;
        std::set<AssetID>       seen;
        auto                    assets = scene.GetReferencedAssets();
        for (size_t index = 0; index < assets.size(); ++index)
        {
            const auto asset = assets[index];
            if (!seen.insert(asset).second)
                continue;
            const auto id      = asset.GetSourceID();
            const auto product = registry->Find(asset, EditorAssetTarget);
            if (product)
                assets.insert(
                    assets.end(), product->Metadata.Dependencies.begin(), product->Metadata.Dependencies.end());
            if (!product || checked.insert(id).second)
            {
                const auto source = project.GetSourceAssetDatabase().FindByID(id);
                if (!source.IsValid())
                    continue;
                const auto build = project.GetProductStore().FindBuild(id, EditorAssetTarget);
                if (build)
                    assets.insert(assets.end(), build->ProductInputs.begin(), build->ProductInputs.end());
                if (!source.Exists || !product || !build || EditorAssetImportService::Stale(project, source, *build))
                    sources.insert(id);
            }
        }
        return sources.empty() ? Json::object() : Build({sources.begin(), sources.end()}, false, false);
    }
} // namespace Kans::CLI
