#include "Kans3D/Core/Engine.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Project/ProjectFile.h"
#include "Kans3D/Scene/Runtime/ScenePlaySession.h"
#include "KansEditorCore/Agent/EditorLink.h"
#include "KansEditorCore/Plugin/PluginPermission.h"
#include "Tools.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <set>
#include <thread>
#include "Kans3D/Core/Log/Log.h"
#include "KansEditorCore/Launcher/EditorProcess.h"
#include "Kans3D/Project/ProjectSelection.h"
#include "KansEditorCore/Launcher/LauncherModel.h"
#include "KansEditorCore/Profiling/BenchmarkProgress.h"
#include "KansEditorCore/Profiling/BenchmarkRun.h"
#include "KansEditorCore/Scene/SceneQueries.h"

#ifdef _WIN32
#include <io.h>
#include <Windows.h>
#include "KansEditorCore/Export/ExportService.h"
#else
#include <unistd.h>
#endif

namespace Kans::CLI
{
    namespace
    {
        constexpr auto Usage =
            "KansCLI --version\n"
            "Use --allow-project-plugins to run native plugins for this command. Only allow trusted projects.\n"
            "KansCLI project info <project>\n"
            "KansCLI project version|check <project>   Check exits 1 when an upgrade or newer editor is needed.\n"
            "KansCLI project upgrade <project> [--copy]   Keep a sibling copy with --copy.\n"
            "KansCLI project create <new folder>\n"
            "KansCLI export plan <project>\n"
#ifdef _WIN32
            "KansCLI export check <folder> [--frames count] [--input events.json] [--trace-files]\n"
            "KansCLI export|export_run <project> --out <folder> [--configuration Development|Release] "
            "[--scripts CoreCLR|NativeAot] [--name name] [--version version] [--icon file] [--startup scene] "
            "[--no-encryption] [--json]\n"
            "KansCLI export_run <project> --out <folder> [--frames count | --status buildId]\n"
#endif
            "KansCLI assets list <project> [--type T] [--path glob]\n"
            "KansCLI assets import <project> [paths...|--all] [--force]\n"
            "KansCLI scene validate <project> <scene>\n"
            "KansCLI scene inspect <project> <scene> [--entity uuid|--tag name] [--depth n]\n"
            "KansCLI render <project> <scene> --time s --size WxH --out file.png "
            "[--camera uuid] [--quality low|medium|high|epic] [--frames n] [--settle s]\n"
            "KansCLI benchmark <project> <scene|builtin:complex> [--benchmark-* options]\n"
            "KansCLI mcp <project> [--editor|--headless] [--access read|edit|run|all]\n"
            "KansCLI operations <project> <JSON array of {name,args}> [--access read|edit|run|all]\n"
            "With all, C# can do anything you can. Undo covers only scene and asset edits through editor operations.\n"
            "Benchmark options\n"
            "  --benchmark-resolution WxH --benchmark-quality LEVEL --benchmark-start SECONDS\n"
            "  --benchmark-frames N --benchmark-warmup N --benchmark-frames-in-flight N\n"
            "  --benchmark-target-gpu-ms MS --benchmark-load-timeout SECONDS\n"
            "  --benchmark-out FILE --benchmark-pass-frames --benchmark-progress FILE\n"
            "  --benchmark-baseline FILE --benchmark-threshold PERCENT\n"
            "  builtin:complex also takes --benchmark-instances N --benchmark-lights N\n"
            "  --benchmark-shadowed-lights N --benchmark-seed N\n"
            "Use --format text for a human-readable response. Project paths may be .kproj files or directories.";

        // Reserve the original stdout for protocol data. Dependencies that write directly
        // to stdout (including native libraries) then share stderr with engine logs.
        FILE* OpenOutput()
        {
#ifdef _WIN32
            const int descriptor = _dup(_fileno(stdout));
            if (descriptor < 0)
                return nullptr;
            if (_dup2(_fileno(stderr), _fileno(stdout)) == 0)
                if (auto* output = _fdopen(descriptor, "wb"))
                    return output;
            _close(descriptor);
#else
            const int descriptor = dup(STDOUT_FILENO);
            if (descriptor < 0)
                return nullptr;
            if (dup2(STDERR_FILENO, STDOUT_FILENO) >= 0)
                if (auto* output = fdopen(descriptor, "w"))
                    return output;
            close(descriptor);
#endif
            return nullptr;
        }

        Json ParseValue(const Json& field, const std::string& text)
        {
            if (field.at("type") == "object" || field.at("type") == "array")
                return Json::parse(text);
            if (field.at("type") == "integer" || field.at("type") == "number")
            {
                const auto value = Json::parse(text, nullptr, false);
                if (value.is_discarded())
                    throw std::invalid_argument("Expected a number, got " + text);
                return value;
            }
            return text;
        }

        Json Bench(const Launcher::LaunchArguments& args)
        {
            const auto&               options = *args.Benchmark;
            HeadlessSession           session(args.Project);
            Benchmark::ProgressWriter progress(options.Progress);
            progress.Report(Benchmark::Phase::Loading, 0, 0);
            const auto&     device = session.Device(options.FramesInFlight);
            auto            report =
                options.Scene == Benchmark::ComplexScene ?
                    Benchmark::RunComplex(options, device) :
                    Benchmark::RunProjectScene(
                        session.GetProject(), session.ResolveScene(fs::u8path(options.Scene)), options, device);
            progress.Report(Benchmark::Phase::Writing, 0, 0);
            const int code = Benchmark::Finish(options, report);
            progress.Report(Benchmark::Phase::Done, 0, 0);
            Json result = {{"path", fs::absolute(options.Output).generic_u8string()}};
            if (code)
                result["error"] =
                    Error("benchmark_regression", "Benchmark exceeded the regression threshold").at("error");
            return result;
        }

        Launcher::LaunchArguments ParseBenchmark(const std::vector<std::string>& args)
        {
            std::vector<std::string> flags {"KansCLI"};
            if (args.size() >= 4 && args[2].rfind("--", 0) != 0)
            {
                flags.insert(flags.end(), {"--project", args[2], "--benchmark", args[3]});
                flags.insert(flags.end(), args.begin() + 4, args.end());
            }
            else
                flags.insert(flags.end(), args.begin() + 2, args.end());
            std::vector<const char*> pointers;
            for (const auto& flag : flags)
                pointers.push_back(flag.c_str());
            auto parsed = Launcher::ParseLaunchArguments(static_cast<int>(pointers.size()), pointers.data());
            if (!parsed.Error.empty())
                throw std::invalid_argument(parsed.Error);
            if (parsed.Project.empty() || !parsed.Benchmark)
                throw std::invalid_argument("Benchmark requires a project and a scene");
            return parsed;
        }

        enum class Mode
        {
            Auto,
            Editor,
            Headless
        };
#ifdef _WIN32
        struct ExportInterrupt
        {
            static inline std::atomic<bool> Requested {false};
            static BOOL WINAPI              Handle(DWORD signal)
            {
                if (signal != CTRL_C_EVENT && signal != CTRL_BREAK_EVENT)
                    return FALSE;
                Requested = true;
                return TRUE;
            }
            ExportInterrupt()
            {
                Requested = false;
                if (!SetConsoleCtrlHandler(Handle, TRUE))
                    throw std::runtime_error("Cannot listen for Ctrl+C");
            }
            ~ExportInterrupt() { SetConsoleCtrlHandler(Handle, FALSE); }
        };
#endif
        struct Backend
        {
            std::unique_ptr<EditorConnection> Link;
            std::shared_ptr<EditorConnection> ExportLink;
            std::unique_ptr<HeadlessTools>    Local;
            fs::path                          Project;
            OperationAccess                   Access;
            Backend(const fs::path& path, bool live, OperationAccess access, Mode mode) : Project(path), Access(access)
            {
                if (mode != Mode::Headless)
                {
                    const auto selection = Launcher::ResolveSelection(path);
                    if (const auto* error = std::get_if<AssetError>(&selection))
                        throw std::runtime_error(error->Message);
                    if (!std::holds_alternative<fs::path>(selection))
                        throw std::runtime_error("No project file in " + path.u8string());
                    Project = fs::canonical(std::get<fs::path>(selection));
                    Link    = std::make_unique<EditorConnection>(Project.parent_path(), mode == Mode::Editor, Project);
                    if (Link->Connected())
                        return;
                    Link.reset();
                }
                Local = std::make_unique<HeadlessTools>(path, live, access);
            }
            PendingExport StartExport(const std::string& name, const Json& args)
            {
#ifdef _WIN32
                if (Local)
                    return Local->StartExport(name, args);
                auto cancel = std::make_shared<std::atomic<bool>>(false);
                // A second connection keeps ordinary requests moving and retains approval for this client.
                if (!ExportLink || !ExportLink->Connected())
                {
                    Link->Call("identify", Json::object(), true);
                    ExportLink       = std::make_shared<EditorConnection>(Project.parent_path(), true, Project);
                    ExportLink->Name = Link->Name;
                }
                auto worker = std::make_shared<std::future<Json>>(
                    std::async(std::launch::async,
                               [connection = ExportLink, full = Access == OperationAccess::All, name, args, cancel] {
                                   return connection->Call(name, args, !full, full, cancel.get());
                               }));
                return [worker, cancel](bool stop) {
                    if (stop)
                        *cancel = true;
                    if (worker->wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                        return Json(Json::value_t::discarded);
                    return worker->get();
                };
#else
                throw std::runtime_error("Windows export requires Windows");
#endif
            }
            Json Invoke(Tool tool, const Json& arguments)
            {
                if (tool == Tool::Operation)
                {
                    auto operation = arguments.at("name").get<std::string>();
                    auto args = arguments.value("args", Json::object());
                    if (operation == "export" || operation == "export_run")
                    {
#ifdef _WIN32
                        ExportInterrupt interrupt;
                        auto&           stop = ExportInterrupt::Requested;
#else
                        constexpr bool stop = false;
#endif
                        auto poll = StartExport(operation, args);
                        for (;;)
                        {
                            auto reply = poll(stop);
                            if (!reply.is_discarded())
                                return reply;
                            std::this_thread::sleep_for(std::chrono::milliseconds(5));
                        }
                    }
                    if ((operation == "cs_run" || operation.rfind("project.", 0) == 0) &&
                        Access != OperationAccess::All)
                        throw std::invalid_argument("Running code requires --access all");
                    for (const auto& entry : SceneOperations::Catalog())
                        if (entry.at("name") == operation && entry.at("access") == "run" &&
                            Access < OperationAccess::Run)
                            throw std::invalid_argument(operation + " requires --access run");
                    if (operation == "capture" && args.contains("asset"))
                    {
                        const auto path = fs::absolute(fs::u8path(args.value("out", "material.png")));
                        args["out"] = path.generic_u8string();
                        if (Link)
                            return Link->Call(operation, args, Access == OperationAccess::Read);
                        return Local->Invoke(tool, {{"name", operation}, {"args", args}});
                    }
                    if (operation == "capture" &&
                        (!Link || args.contains("size") || args.contains("out") ||
                         args.contains("strictRayMaterials") || args.contains("picture") || args.contains("times")))
                    {
                        if (args.contains("panel"))
                            throw std::invalid_argument("Panel capture requires the editor without game view options");
                        auto state = [&] { return Invoke(Tool::Operation, {{"name", "play_state"}}); };
                        auto current = state();
                        Json times = args.value("times", Json::array({current.at("time")}));
                        if (!times.is_array() || times.empty() || times.size() > 8)
                            throw std::invalid_argument("Choose 1 to 8 game times");
                        Json shots = Json::array();
                        auto file = fs::u8path(args.value("out", "capture.png"));
                        if (file.extension() != ".png")
                            throw std::invalid_argument("Choose a .png output file");
                        std::vector<Json> requests;
                        for (size_t i = 0; i < times.size(); ++i)
                        {
                            const auto path = times.size() == 1 ?
                                                  file :
                                                  file.parent_path() / fs::u8path(file.stem().u8string() + "-" +
                                                                                  std::to_string(i) + ".png");
                            requests.push_back({{"scene", "@open"},
                                                {"size", args.value("size", "1280x720")},
                                                {"time", 0},
                                                {"out", fs::absolute(path).generic_u8string()},
                                                {"picture", args.value("picture", false)},
                                                {"strictRayMaterials", args.value("strictRayMaterials", false)}});
                            CheckArguments(Definition(Tool::RenderFrame), requests.back());
                        }
                        SceneQueries::CheckPictureFiles(requests);
                        const bool pause = Link && args.contains("times") && current.at("active") && !current.at("paused");
                        auto control = [&](const char* op) { return Invoke(Tool::Operation, {{"name", op}}); };
                        if (pause)
                            current = control("play_pause");
                        try
                        {
                            for (const auto& t : times)
                            {
                                double delta = t.get<double>() - current.at("time").get<double>();
                                if (delta < -0.02)
                                    throw std::invalid_argument("Capture time has passed. Choose the current or a later time");
                                if (delta > 0.00001)
                                {
                                    auto waited = Invoke(Tool::Operation, {{"name", "wait"}, {"args", {{"seconds", delta}}}});
                                    if (waited.at("timeout") == true)
                                        throw std::runtime_error("Timed out waiting for capture");
                                    current = state();
                                }
                                auto& request           = requests.at(shots.size());
                                request["snapshotOnly"] = true;
                                request["snapshotTime"] = current.at("time");
                                auto shot = Link ? Link->Call("capture",
                                                              {{"size", request.at("size")},
                                                               {"picture", request.at("picture")},
                                                               {"strictRayMaterials", request.at("strictRayMaterials")},
                                                               {"out", request.at("out")}},
                                                              Access == OperationAccess::Read) :
                                                   Invoke(Tool::RenderFrame, request);
                                if (shot.contains("error"))
                                    throw std::runtime_error(shot.at("error").dump());
                                Json picture = {{"path", shot.at("path")}, {"time", shot.at("time")}};
                                if (shot.contains("warnings"))
                                    picture["warnings"] = shot.at("warnings");
                                if (shot.contains("timing_ms"))
                                    picture["timing_ms"] = shot.at("timing_ms");
                                shots.push_back(std::move(picture));
                            }
                        }
                        catch (...)
                        {
                            if (pause)
                                try { control("play_resume"); } catch (...) {}
                            throw;
                        }
                        if (pause)
                            control("play_resume");
                        if (shots.size() == 1)
                            return shots.at(0);
                        return {{"pictures", shots}};
                    }
                }
                if (Local)
                {
                    auto result = Local->Invoke(tool, arguments);
                    if (tool == Tool::ProjectInfo)
                        result["mode"] = "headless";
                    return result;
                }
                const bool read = Access == OperationAccess::Read;
                if (tool == Tool::Operation)
                    return Link->Call(arguments.at("name").get<std::string>(),
                                      arguments.value("args", Json::object()),
                                      read,
                                      Access == OperationAccess::All);
                std::string name     = tool == Tool::Read  ? "read" :
                                       tool == Tool::Write ? "write" :
                                       tool == Tool::Batch ? "batch" :
                                                             Definition(tool).Name;
                auto        response = Link->Call(name, arguments, read);
                // Render and validate an immutable copy outside the UI process.
                if (tool == Tool::SceneValidate || tool == Tool::RenderFrame)
                {
                    auto snapshot = response.at("snapshot").get<std::string>();
                    if (snapshot.empty())
                        throw std::runtime_error("Editor returned an empty snapshot");
                    HeadlessTools worker(Project, false, OperationAccess::Read);
                    return worker.Scenes(tool, arguments, snapshot, response.value("timelines", Json::object()));
                }
                return response;
            }
        };

#ifdef _WIN32
        Json Export(const std::vector<std::string>& args, bool& usage)
        {
            if (args.size() < 3 || args[2].rfind("--", 0) == 0)
                throw std::invalid_argument("Expected export <project> --out <folder>");
            if (args[1] == "export" && args[2] == "check")
            {
                if (args.size() < 4)
                    throw std::invalid_argument("Choose an exported game folder");
                unsigned              frames = 60;
                fs::path              input;
                bool                  trace = false;
                std::set<std::string> seen;
                for (size_t i = 4; i < args.size(); ++i)
                {
                    const auto& option = args[i];
                    if (!seen.insert(option).second)
                        throw std::invalid_argument("Repeated option " + option);
                    if (option == "--trace-files")
                        trace = true;
                    else if (option == "--frames" && ++i < args.size())
                    {
                        auto count = Json::parse(args[i]);
                        if (!count.is_number_unsigned() || count == 0 || count > UINT32_MAX)
                            throw std::invalid_argument("Choose a positive frame count");
                        frames = count.get<unsigned>();
                    }
                    else if (option == "--input" && ++i < args.size())
                        input = fs::absolute(fs::u8path(args[i]));
                    else
                        throw std::invalid_argument("Unknown or incomplete option " + option);
                }
                usage = false;
                return ExportService::CheckGame(fs::u8path(args[3]), frames, input, trace);
            }
            Json options = Json::object();
            for (size_t i = 3; i < args.size(); ++i)
            {
                const auto& option = args[i];
                if (option.rfind("--", 0) != 0 || options.contains(option.substr(2)))
                    throw std::invalid_argument("Unknown or repeated export option: " + option);
                if (option == "--no-encryption")
                    options["no-encryption"] = true;
                else
                {
                    if (++i == args.size() || args[i].rfind("--", 0) == 0)
                        throw std::invalid_argument("Expected a value for " + option);
                    if (option == "--frames")
                        options["frames"] = Json::parse(args[i]);
                    else
                        options[option.substr(2)] = args[i];
                }
            }
            auto request   = SceneOperations::ExportOptions({}, args[1], options, OperationAccess::All);
            usage          = false;
            auto selection = Launcher::ResolveSelection(fs::u8path(args[2]));
            auto file      = std::get_if<fs::path>(&selection);
            if (!file)
                throw std::runtime_error("Cannot open project " + args[2]);
            request.File = fs::canonical(*file);
            if (options.contains("status"))
                return ExportService::Status(request);
            EditorConnection editor(request.File.parent_path(), false, request.File);
            request.Progress = [](const ExportProgress& event) {
                std::fprintf(stderr,
                             "%s %llu %s\n",
                             event.Phase.c_str(),
                             static_cast<unsigned long long>(event.Number),
                             event.Name.c_str());
            };
            // Direct commands run once. Keep the cancellation target alive for console callbacks.
            static ExportService job;
            PHANDLER_ROUTINE     handler = [](DWORD signal) -> BOOL {
                if (signal != CTRL_C_EVENT && signal != CTRL_BREAK_EVENT)
                    return FALSE;
                job.Cancel();
                return TRUE;
            };
            if (!SetConsoleCtrlHandler(handler, TRUE))
                throw std::runtime_error("Cannot listen for Ctrl+C");
            if (editor.Connected())
            {
                try
                {
                    auto response = editor.Call(args[1], options, false, true, job.Cancellation());
                    SetConsoleCtrlHandler(handler, FALSE);
                    return response;
                }
                catch (const std::exception&)
                {
                    SetConsoleCtrlHandler(handler, FALSE);
                    if (*job.Cancellation())
                        return Json {
                            {"status", "cancelled"},
                            {"error", {{"code", "cancelled"}, {"stage", "Export"}, {"message", "Export cancelled"}}}};
                    throw;
                }
            }
            auto result = job.Run(request);
            SetConsoleCtrlHandler(handler, FALSE);
            return result.Summary;
        }
#endif
        Json Run(std::vector<std::string> args, const Output& output, bool& usage)
        {
#ifdef _WIN32
            if (args.size() > 3 && args[1] == "project" && args[2] == "export" && args[3] == "check")
                args.erase(args.begin() + 1);
            if (args.size() > 1 &&
                (args[1] == "export_run" || (args[1] == "export" && (args.size() < 3 || args[2] != "plan"))))
                return Export(args, usage);
#endif
            Mode mode = Mode::Auto;
            for (auto it = args.begin() + 1; it != args.end();)
            {
                if (*it != "--editor" && *it != "--headless")
                {
                    ++it;
                    continue;
                }
                if (mode != Mode::Auto)
                    throw std::invalid_argument("Choose one of --editor or --headless");
                mode = *it == "--editor" ? Mode::Editor : Mode::Headless;
                it   = args.erase(it);
            }
            OperationAccess access = OperationAccess::Edit;
            auto            option = std::find(args.begin(), args.end(), "--access");
            if (option != args.end())
            {
                if (option + 1 == args.end())
                    throw std::invalid_argument("Expected read, edit, run or all");
                auto level = *(option + 1);
                if (level == "read")
                    access = OperationAccess::Read;
                else if (level == "all")
                    access = OperationAccess::All;
                else if (level == "run")
                    access = OperationAccess::Run;
                else if (level != "edit")
                    throw std::invalid_argument("Expected read, edit, run or all");
                args.erase(option, option + 2);
            }
            if (args.size() < 2)
                throw std::invalid_argument("Expected a command. See --help.");
            const auto& command    = args[1];
            const auto  subcommand = args.size() > 2 ? args[2] : std::string();
            if (command == "project" && subcommand == "create")
            {
                if (args.size() != 4)
                    throw std::invalid_argument("Expected project create <new folder>");
                usage     = false;
                auto path = fs::absolute(fs::u8path(args[3])).lexically_normal();
                if (!path.has_filename())
                    path = path.parent_path();
                auto created = CreateProjectFromTemplate(KansFileSystem::GetExecutableDirectory() / "Templates/Blank",
                                                         path.parent_path(),
                                                         path.filename().u8string());
                if (const auto* error = std::get_if<AssetError>(&created))
                    throw std::runtime_error(error->Message);
                return {{"project", std::get<fs::path>(created).generic_u8string()}, {"version", EngineVersion}};
            }
            if (command == "project" && (subcommand == "version" || subcommand == "check" || subcommand == "upgrade"))
            {
                const bool keepCopy = args.size() == 5 && subcommand == "upgrade" && args[4] == "--copy";
                if (args.size() != 4 && !keepCopy)
                    throw std::invalid_argument("Expected a project path. See --help.");
                usage                = false;
                const auto selection = Launcher::ResolveSelection(fs::u8path(args[3]));
                if (const auto* error = std::get_if<AssetError>(&selection))
                    throw std::runtime_error(error->Message);
                const auto* path = std::get_if<fs::path>(&selection);
                if (!path)
                    throw std::runtime_error("Missing .kproj file");
                const auto loaded = ReadProject(*path, ProjectRead::Version);
                if (const auto* error = std::get_if<AssetError>(&loaded))
                    throw std::runtime_error(error->Message);
                const auto& file   = std::get<ProjectFile>(loaded);
                const auto  status = CompareProjectVersion(file.SavedEngineVersion);
                Json        result = {{"version", file.SavedEngineVersion},
                                      {"build", file.SavedEngineBuild},
                                      {"engineVersion", EngineVersion},
                                      {"engineBuild", EngineBuildId()},
                                      {"status",
                                status == ProjectVersion::Legacy     ? "legacy" :
                                       status == ProjectVersion::Compatible ? "compatible" :
                                       status == ProjectVersion::Unordered  ? "unknown" :
                                       status == ProjectVersion::Older      ? "older" :
                                                                              "newer"}};
                if (subcommand == "upgrade" && (status == ProjectVersion::Older || status == ProjectVersion::Legacy))
                {
                    fs::path copy;
                    if (auto error = UpgradeProject(*path, file.SavedEngineVersion, keepCopy, copy))
                        throw std::runtime_error(error->Message);
                    result["status"]          = "upgraded";
                    result["previousVersion"] = file.SavedEngineVersion;
                    result["version"]         = EngineVersion;
                    result["build"]           = EngineBuildId();
                    result["changes"]         = {"Updated the engine version and build.", "Check plugins and scripts."};
                    if (keepCopy)
                        result["copy"] = copy.generic_u8string();
                }
                else if (subcommand != "version")
                    if (auto error = ProjectVersionProblem(file))
                        result["error"] = Error("engine_version", error->Message).at("error");
                return result;
            }
            if (command == "benchmark")
            {
                const auto parsed = ParseBenchmark(args);
                usage             = false;
                return Bench(parsed);
            }
            if (command == "operations")
            {
                if (args.size() != 4)
                    throw std::invalid_argument("Expected operations <project> <JSON array of calls>");
                auto calls = Json::parse(args[3]);
                if (!calls.is_array())
                    throw std::invalid_argument("Expected array");
                usage = false;
                Backend backend(fs::u8path(subcommand), true, access, mode);
                Json    rows = Json::array();
                for (auto& call : calls)
                {
                    rows.push_back(backend.Invoke(Tool::Operation, call));
                    const auto& row = rows.back();
                    if (row.contains("error") ||
                        (call.at("name") == "script_build" &&
                         (!row.value("compiled", false) || !row.value("reloaded", false))) ||
                        (call.at("name") == "test_run" && row.at("failed") != 0))
                    {
                        auto failure       = Error("operation_failed", call.at("name").get<std::string>() + " failed");
                        failure["results"] = std::move(rows);
                        return failure;
                    }
                }
                return {{"results", rows}};
            }
            if (command == "mcp")
            {
                if (args.size() != 3 || subcommand.rfind("--", 0) == 0)
                    throw std::invalid_argument("Expected mcp <project>");
                usage = false;
                Backend backend(fs::u8path(subcommand), true, access, mode);
                ServeMcp([&](const std::string& name, const Json& args) { return backend.StartExport(name, args); },
                         [&](Tool tool, const Json& arguments) { return backend.Invoke(tool, arguments); },
                         output,
                         backend.Link ? &backend.Link->Name : nullptr);
                return nullptr;
            }
            if (command == "export" && subcommand == "plan")
            {
                if (args.size() != 4)
                    throw std::invalid_argument("Expected export plan <project>");
                usage = false;
                Backend backend(fs::u8path(args[3]), false, access, mode);
                return backend.Invoke(Tool::Operation, {{"name", "export_plan"}, {"args", Json::object()}});
            }
            Tool   tool;
            size_t index = 3;
            if (command == "project" && subcommand == "info")
                tool = Tool::ProjectInfo;
            else if (command == "assets" && subcommand == "list")
                tool = Tool::AssetsList;
            else if (command == "assets" && subcommand == "import")
                tool = Tool::AssetsImport;
            else if (command == "scene" && subcommand == "validate")
                tool = Tool::SceneValidate;
            else if (command == "scene" && subcommand == "inspect")
                tool = Tool::SceneInspect;
            else if (command == "render")
            {
                tool  = Tool::RenderFrame;
                index = 2;
            }
            else
                throw std::invalid_argument("Unknown command. See --help.");

            if (index == args.size() || args[index].rfind("--", 0) == 0)
                throw std::invalid_argument("Expected project path");
            const auto  project    = fs::u8path(args[index++]);
            Json        arguments  = Json::object();
            const auto& definition = Definition(tool);
            const auto& fields     = definition.Schema.at("properties");
            if (fields.contains("scene"))
            {
                if (index == args.size() || args[index].rfind("--", 0) == 0)
                    throw std::invalid_argument("Expected scene path");
                arguments["scene"] = args[index++];
            }
            for (; index < args.size(); ++index)
            {
                const auto& flag = args[index];
                if (flag.rfind("--", 0) != 0 && tool == Tool::AssetsImport)
                {
                    if (!arguments.contains("paths"))
                        arguments["paths"] = Json::array();
                    arguments["paths"].push_back(flag);
                    continue;
                }
                const auto key = flag.size() > 2 ? flag.substr(2) : "";
                if (flag.rfind("--", 0) != 0 || !fields.contains(key) || arguments.contains(key) || key == "paths" ||
                    key == "scene")
                    throw std::invalid_argument("Unexpected argument " + flag);
                const auto& field = fields.at(key);
                if (field.at("type") == "boolean")
                    arguments[key] = true;
                else
                {
                    if (++index == args.size() || args[index].rfind("--", 0) == 0)
                        throw std::invalid_argument("Expected a value for " + flag);
                    arguments[key] = ParseValue(field, args[index]);
                }
            }
            CheckArguments(definition, arguments);
            usage = false;
            Backend backend(project, false, access, mode);
            return backend.Invoke(tool, arguments);
        }
    } // namespace
} // namespace Kans::CLI

int main(int argc, char** argv)
{
    using namespace Kans;
    using namespace Kans::CLI;
    const std::unique_ptr<FILE, decltype(&std::fclose)> stream(OpenOutput(), &std::fclose);
    if (!stream)
        return 1;
    Log::Init();
    struct ReaderShutdown
    {
        ~ReaderShutdown() { ScenePlaySession::ShutdownReader(); }
    } readerShutdown;
    bool         plain = false, usage = true, formatSpecified = false;
    const Output output = [&](const Json& result) {
        const auto line = result.dump(plain ? 2 : -1, ' ', false, Json::error_handler_t::replace);
        std::fwrite(line.data(), 1, line.size(), stream.get());
        std::fputc('\n', stream.get());
        std::fflush(stream.get());
    };
    try
    {
        const auto               input = EditorProcess::Arguments(argc, argv);
        std::vector<std::string> args {input.front()};
        for (size_t index = 1; index < input.size(); ++index)
        {
            if (input[index] == "--allow-project-plugins")
                PluginPermission::AllowForCommand();
            else if (input[index] == "--json" && !formatSpecified)
                formatSpecified = true;
            else if (input[index] != "--format")
                args.push_back(input[index]);
            else
            {
                if (formatSpecified || ++index == input.size() || (input[index] != "json" && input[index] != "text"))
                    throw std::invalid_argument("Expected --format json or --format text");
                plain           = input[index] == "text";
                formatSpecified = true;
            }
        }
        if (args.size() == 2 && args[1] == "--version")
        {
            output({{"version", EngineVersion}, {"build", EngineBuildId()}});
            return 0;
        }
        if (std::find(args.begin() + 1, args.end(), "--help") != args.end())
        {
            if (plain)
                std::fprintf(stream.get(), "%s\n", Usage);
            else
                output({{"usage", Usage}});
            return 0;
        }
        if (args.size() > 1 && args[1] == "mcp" && plain)
            throw std::invalid_argument("MCP uses JSON output");
        const auto result = Run(args, output, usage);
        if (!result.is_null())
            output(result);
        if (args.size() > 2 && args[1] == "export" && args[2] == "plan" && result.contains("errors") &&
            !result.at("errors").empty())
            return 1;
        if (args.size() > 1 && (args[1] == "export" || args[1] == "export_run") &&
            result.value("status", "") == "cancelled")
            return 130;
        return result.contains("error") ? 1 : 0;
    }
    catch (const std::exception& error)
    {
        output(Error(usage ? "bad_usage" : "operation_failed", error.what()));
        return usage ? 2 : 1;
    }
}
