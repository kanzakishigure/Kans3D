#include "Tools.h"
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

        const char* TypeName(AssetType type)
        {
            static constexpr const char* names[] = {"None",
                                                    "Scene",
                                                    "Texture",
                                                    "Material",
                                                    "StaticMesh",
                                                    "Mesh",
                                                    "MeshSource",
                                                    "EnvMap",
                                                    "Model",
                                                    "Shader",
                                                    "Skeleton",
                                                    "AnimationClip",
                                                    "AnimationController",
                                                    "AudioClip",
                                                    "Font",
                                                    "UI",
                                                    "Expression",
                                                    "Action",
                                                    "Timeline",
                                                    "PhysicsMaterial",
                                                    "Cloth",
                                                    "Ragdoll",
                                                    "VfxSystem",
                                                    "VfxEmitter",
                                                    "VfxModule",
                                                    "VectorField",
                                                    "MaterialParameterCollection",
                                                    "AudioBusLayout",
                                                    "VideoClip",
                                                    "AudioEvent",
                                                    "AudioAttenuation",
                                                    "AudioHRTF",
                                                    "MusicSet",
                                                    "VolumeProfile",
                                                    "RetargetProfile",
                                                    "GeometryCache",
                                                    "UIStyle"};
            const auto                   index   = static_cast<size_t>(type);
            return index < std::size(names) ? names[index] : "Unknown";
        }

        std::string Lower(std::string text)
        {
            std::transform(
                text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            return text;
        }

        std::regex Glob(const std::string& text)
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

        std::vector<SourceAssetMetadata> Sources(const Project& project)
        {
            auto sources = project.GetSourceAssetDatabase().GetAllSources();
            std::sort(sources.begin(), sources.end(), [](const auto& left, const auto& right) {
                return left.Path.ToString() < right.Path.ToString();
            });
            return sources;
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

        bool Stale(const Project& project, const SourceAssetMetadata& source, const ProductBuildRecord& build)
        {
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
                    fs::last_write_time(project.GetProductDirectory() / record->Location.RelativeFile.GetPath(),
                                        error) > publication ||
                    error)
                    return true;
            }
            return false;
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
                     {{"paths", paths}, {"all", Field("boolean", "Import all sources instead of selecting paths.")}})},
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
        for (const auto& source : Sources(opened))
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
        Json       rows       = Json::array();
        auto&      project    = m_Session.GetProject();
        const auto importers  = project.GetPluginHost().CreateImporters();
        const auto typeFilter = Lower(arguments.value("type", std::string()));
        const auto pathFilter = Glob(arguments.value("path", std::string("**")));
        for (const auto& source : Sources(project))
        {
            const auto path = source.Path.ToString();
            if (!std::regex_match(path, pathFilter))
                continue;
            const auto        build   = project.GetProductStore().FindBuild(source.sourceAssetID, EditorAssetTarget);
            const auto        failure = m_ImportFailures.find(source.sourceAssetID);
            const std::string state   = !source.Exists || failure != m_ImportFailures.end() ? "failed" :
                                        !build || Stale(project, source, *build)            ? "stale" :
                                                                                              "current";
            auto              append  = [&](const std::string& type, const std::string& id) {
                if (!typeFilter.empty() && Lower(type) != typeFilter)
                    return;
                Json row = {{"id", id},
                            {"source_id", source.sourceAssetID.ToString()},
                            {"source_path", path},
                            {"type", type},
                            {"state", state}};
                if (state == "failed")
                    row["error"] =
                        Error("import_failed", !source.Exists ? "Source file is missing" : failure->second).at("error");
                rows.push_back(std::move(row));
            };
            if (build && !build->Products.empty())
                for (const auto& product : build->Products)
                    append(TypeName(product.Metadata.Type), product.Metadata.assetID.ToString());
            else
            {
                auto importer = source.Import.Importer;
                if (importer.empty())
                    if (const auto* registry = std::get_if<ImporterRegistry>(&importers))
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
        }
        return {{"assets", std::move(rows)}};
    }

    Json HeadlessTools::ProjectInfo() const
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
            if (row.at("state") == "stale" && pendingIds.insert(id).second)
                pending.push_back(row.at("source_path"));
            if (row.at("state") == "failed" && failedIds.insert(id).second)
                failed.push_back({{"path", row.at("source_path")}, {"error", row.at("error")}});
        }
        counts["Scene"] = scenes.size();
        return {{"name", config.Name},
                {"root", config.RootDirectory.generic_u8string()},
                {"engine_version", PluginEngineVersion},
                {"scenes", std::move(scenes)},
                {"asset_counts", std::move(counts)},
                {"pending_imports", std::move(pending)},
                {"failed_imports", std::move(failed)}};
    }

    Json HeadlessTools::Build(const std::vector<SourceAssetID>& sources, bool force)
    {
        auto& project            = m_Session.GetProject();
        auto  worker             = std::async(std::launch::async, [&project, &sources, force] {
            Json                                 results = Json::array();
            std::map<SourceAssetID, std::string> failures;
            AssetBuildOptions                    options;
            options.Target            = EditorAssetTarget;
            options.Force             = force;
            options.RebuildDependents = true;
            using Clock               = std::chrono::steady_clock;
            std::map<SourceAssetID, Clock::time_point> starts;
            std::map<SourceAssetID, double>            elapsed;
            options.SourceProgress = [&](const AssetSourceProgress& progress) {
                const auto now   = Clock::now();
                const auto start = starts.try_emplace(progress.Source, now).first;
                if (!progress.Finished)
                    return;
                elapsed[progress.Source] = std::chrono::duration<double, std::milli>(now - start->second).count();
                if (force)
                    std::fprintf(stderr,
                                 "%llu/%llu %s\n",
                                 static_cast<unsigned long long>(progress.Completed),
                                 static_cast<unsigned long long>(progress.Total),
                                 progress.Path.c_str());
            };
            auto        registry  = project.GetPluginHost().CreateImporters();
            const auto* importers = std::get_if<ImporterRegistry>(&registry);
            const auto  outcomes =
                importers ? project.BuildAssets(sources, options, *importers) :
                            std::vector<Project::BuildOutcome>(sources.size(), std::get<AssetError>(registry));
            for (size_t i = 0; i < sources.size(); ++i)
            {
                const auto  id     = sources[i];
                const auto& built  = outcomes[i];
                Json        result = {{"source_id", id.ToString()},
                                      {"source_path", project.GetSourceAssetDatabase().FindByID(id).Path.ToString()},
                                      {"milliseconds", elapsed[id]}};
                if (const auto* error = std::get_if<AssetError>(&built))
                {
                    result["state"] = "failed";
                    result["error"] = Error("import_failed", error->Message).at("error");
                    failures[id]    = error->Message;
                }
                else
                {
                    const auto& root   = std::get<AssetBuildGraphResult>(built).Root;
                    result["state"]    = root.Disposition == AssetBuildDisposition::Published ? "imported" : "current";
                    result["warnings"] = root.Warnings;
                }
                results.push_back(std::move(result));
            }
            return std::make_pair(std::move(results), std::move(failures));
        });
        auto [results, failures] = worker.get();
        bool statusChanged       = !failures.empty();
        for (const auto id : sources)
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

    Json HeadlessTools::AssetsImport(const Json& arguments)
    {
        std::vector<SourceAssetID> selected;
        Json                       missing = Json::array();
        auto&                      project = m_Session.GetProject();
        const auto                 sources = Sources(project);
        const auto                 importers = project.GetPluginHost().CreateImporters();
        if (const auto* error = std::get_if<AssetError>(&importers))
            return Error("import_failed", error->Message);
        const auto canImport = [&](const auto& source) {
            return !source.Import.Importer.empty() ||
                   std::get<ImporterRegistry>(importers).Supports(source.Path.GetPath());
        };
        if (arguments.value("all", false))
        {
            for (const auto& source : sources)
                if (canImport(source))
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
                else if (!canImport(*found))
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
        auto result = Build(selected, true);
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
        std::vector<SourceAssetID> changed;
        for (const auto& source : Sources(project))
        {
            const auto id       = source.sourceAssetID;
            auto       revision = Revision(project, source);
            if (m_SourceRevisions[id] != revision)
            {
                m_ImportFailures.erase(id);
                if (source.Exists && tool != Tool::AssetsImport)
                    changed.push_back(id);
                m_SourceRevisions[id] = std::move(revision);
            }
        }
        if (!changed.empty())
            Build(changed, false);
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
                if (!source.Exists || !product || !build || Stale(project, source, *build))
                    sources.insert(id);
            }
        }
        return sources.empty() ? Json::object() : Build({sources.begin(), sources.end()}, false);
    }
} // namespace Kans::CLI
