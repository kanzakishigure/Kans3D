#include "SceneOperations.h"
#include <exception>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <type_traits>
#include <utility>
#include "Kans3D/Renderer/View/Sorting.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include <algorithm>
#include <cfloat>
#include <charconv>
#include <fstream>
#include <set>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Core/Utilities/YamlFields.h"
#include "Kans3D/Project/ProjectFile.h"
#include "Kans3D/Project/SourceTransaction.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Agent/EditorLink.h"
#include "EntityCreation.h"
#include "SceneFieldTypes.h"
#include "KansEditorCore/Assets/SourceEditing.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#include "SceneCommandFields.h"
#include "SceneCommandExecution.h"

namespace Kans
{
    using namespace SceneCommand;

    namespace SceneCommand
    {
        std::string Contents(const fs::path& path)
        {
            std::ifstream in(path, std::ios::binary);
            Require(in.good() && fs::file_size(path) <= 67108864, "Cannot read scene");
            return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        }

        bool ProjectPath(const std::string& op, const J& args)
        {
            return (op == "read" || op == "write") && !args.contains("entity") &&
                   args.value("path", "").rfind("Project.", 0) == 0;
        }
    } // namespace SceneCommand

    namespace
    {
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
    } // namespace
} // namespace Kans

namespace Kans::SceneCommand
{
    J MatchAssets(const J& products, const std::string& name, const J& args)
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
} // namespace Kans::SceneCommand

namespace Kans
{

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
} // namespace Kans

namespace Kans::SceneCommand
{
    J ApplyAt(const fs::path&              root,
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
} // namespace Kans::SceneCommand

namespace Kans
{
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
} // namespace Kans
