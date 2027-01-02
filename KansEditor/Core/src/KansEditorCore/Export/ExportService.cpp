#include "kspch.h"
#include "ExportService.h"
#include <chrono>
#include <deque>
#include <fstream>
#include <iostream>
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Core/Engine.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/WorkCancellation.h"
#include "Kans3D/Project/PlayerSettings.h"
#include "CheckProgress.h"
#include "ExportDestination.h"
#include "ExportProtection.h"
#include "ExportReport.h"
#include "PluginChecks.h"
#include "KansEditorCore/Agent/HeadlessSession.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Script/ScriptSession.h"
#include "PlayerResources.h"
#include "SplashPicture.h"
#ifdef _WIN32
#include <ShlObj.h>
#include <Windows.h>
#include "Kans3D/Asset/Storage/ExportKeys.h"
#include "Kans3D/Project/GamePackage.h"
#include "Kans3D/Project/PlayerAssets.h"
#include "Kans3D/Renderer/Shading/Library/ShaderCook.h"
namespace Kans
{
    namespace fs = std::filesystem;
    namespace
    {
        auto JobLock(const std::string& id)
        {
            auto                                          name   = "Local\\KansExport-" + id;
            auto                                          handle = CreateMutexA(nullptr, FALSE, name.c_str());
            auto                                          error  = GetLastError();
            std::unique_ptr<void, decltype(&CloseHandle)> owner(handle, CloseHandle);
            if (!handle || error == ERROR_ALREADY_EXISTS)
                throw std::runtime_error("An export is already running for this project or folder");
            return owner;
        }
        ExportKeys KeyStore(const ProjectFile& settings)
        {
            // Existing projects with explicit IDs use the system store, as in PackGame.
            return settings.ExportKeyId.empty() ? ExportKeys(Player::UserDirectory("Kans3D") / "ExportKeys") :
                                                  ExportKeys();
        }

        // The local assignment may change without changing destination ownership or rewriting a project.
        struct Assignment
        {
            fs::path    File;
            std::string ID;

            bool Damaged = false;
            Assignment(const std::string& identity, const std::string& fallback, bool recover = false) :
                File(Player::UserDirectory("Kans3D") / "Export" / (identity + ".id")), ID(fallback)
            {
                if (!fs::exists(File))
                    return;
                if (fs::file_size(File) == 32)
                {
                    auto bytes = Player::Require(ReadProductFile(File, 32), File);
                    if (!bytes.empty())
                        ID.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                    else
                        ID.clear();
                    if (ID.size() == 32 && ID.find_first_not_of("0123456789abcdef") == std::string::npos)
                        return;
                }
                if (!recover)
                    throw std::runtime_error("Invalid key assignment: " + File.u8string());
                ID.clear();
                Damaged = true;
            }

            void Select(const std::string& id)
            {
                fs::create_directories(File.parent_path());
                if (Damaged)
                {
                    auto backup = File;
                    backup += ".damaged";
                    for (unsigned n = 1; fs::exists(backup); ++n)
                    {
                        backup = File;
                        backup += ".damaged." + std::to_string(n);
                    }
                    fs::copy_file(File, backup);
                }
                WriteExportFile(File, id, true);
                ID = id;
            }
        };
    } // namespace

    ExportProtection ExportProtection::Access(const fs::path&    project,
                                              Action             action,
                                              const fs::path&    backup,
                                              const std::string& password,
                                              bool               confirmed)
    {
        auto       settings = Player::Require(LoadProjectFile(project), project);
        if (auto error = ProjectVersionProblem(settings))
            throw std::runtime_error(error->Message);
        auto       identity = ExportDestination::ProjectIdentity(project, settings.ExportKeyId);
        auto       lock     = JobLock(identity);
        Assignment current(
            identity, settings.ExportKeyId, action == Action::Import || (action == Action::Replace && confirmed));
        auto keys = KeyStore(settings);
        switch (action)
        {
            case Action::Inspect:
                break;
            case Action::Backup:
                if (backup.empty())
                    throw std::runtime_error("Choose a backup file");
                keys.BackupKey(current.ID, backup, password);
                break;
            case Action::Import:
                current.Select(keys.ImportKey(backup, password, current.ID, confirmed));
                break;
            case Action::Replace:
                if (!confirmed)
                    throw std::runtime_error("Confirm changing the project key");
                current.Select(current.ID.empty() ? keys.CreateKey() : keys.RotateKey(current.ID, true));
                break;
        }
        return {current.ID, keys.GetKeyStatus(current.ID) == KeyStatus::Ready};
    }

    namespace
    {
        PROCESS_INFORMATION
        LaunchPlayer(const fs::path& program, const fs::path& log, unsigned frames, const fs::path& input, bool trace)
        {
            auto command = L"\"" + program.wstring() + L"\"";
            if (!log.empty())
                command += L" --export-log \"" + log.wstring() + L"\"";
            if (frames)
                command += L" --exit-after-frames " + std::to_wstring(frames);
            if (!input.empty())
                command += L" --input \"" + input.wstring() + L"\"";
            if (trace)
                command += L" --trace-files";
            STARTUPINFOW        startup {sizeof(STARTUPINFOW)};
            PROCESS_INFORMATION process {};

            if (!CreateProcessW(program.c_str(),
                                command.data(),
                                nullptr,
                                nullptr,
                                FALSE,
                                CREATE_NO_WINDOW,
                                nullptr,
                                program.parent_path().c_str(),
                                &startup,
                                &process))
                throw std::system_error(GetLastError(), std::system_category(), "Cannot start the game");
            CloseHandle(process.hThread);

            return process;
        }
        fs::path LaunchLog(const std::string& id)
        {
            if (id.empty() || id.find_first_not_of("abcdefABCDEF0123456789-") != std::string::npos)
                throw std::invalid_argument("Invalid build ID");
            return Player::UserDirectory("Kans3D") / "Export" / fs::u8path(id + ".log");
        }
    } // namespace
    nlohmann::json ExportService::CheckGame(const fs::path& folder, unsigned frames, const fs::path& input, bool trace)
    {
        auto program = ExportDestination::VerifyGame(fs::canonical(folder));
        auto data    = Player::UserDirectory(program.stem().u8string());
        auto id      = SourceAssetID::Generate().ToString();
        auto log     = data / "logs" / ("check-" + id + ".log");
        fs::create_directories(log.parent_path());
        auto                                          process = LaunchPlayer(program, log, frames, input, trace);
        std::unique_ptr<void, decltype(&CloseHandle)> handle(process.hProcess, CloseHandle);
        ExportCheck::Progress                         progress;
        DWORD                                         code    = 0;
        bool                                          timeout = false;
        // The driver controls startup. After play, only completed validation work renews the deadline.
        const auto budget = std::chrono::seconds((std::max)(120u, frames));
        for (;;)
        {
            const auto state = WaitForSingleObject(handle.get(), 250);
            if (state == WAIT_OBJECT_0)
                break;
            if (state != WAIT_TIMEOUT)
                throw std::system_error(GetLastError(), std::system_category(), "Cannot wait for the game");
            progress.Poll(log);
            if (progress.TimedOut(budget))
            {
                timeout = true;
                if (!TerminateProcess(handle.get(), ERROR_TIMEOUT) ||
                    WaitForSingleObject(handle.get(), 10000) != WAIT_OBJECT_0)
                    throw std::runtime_error("Cannot stop timed out game during " + progress.Phase + " " + log.u8string());
                break;
            }
        }
        if (!GetExitCodeProcess(handle.get(), &code))
            throw std::system_error(GetLastError(), std::system_category(), "Cannot wait for the game");
        return ReadCheckLog(program, log, frames, code, trace, timeout);
    }

    nlohmann::json ExportService::ReadCheckLog(const fs::path& program, const fs::path& log,
                                               unsigned frames, unsigned code, bool trace, bool timeout)
    {
        using Json = nlohmann::json;
        ExportCheck::Progress progress;
        const auto data = log.parent_path().parent_path();
        Json result = {
            {"log", log.u8string()}, {"playerExitCode", code}, {"missingShaderVariants", 0}, {"errors", Json::array()}};
        std::string        prefix   = " [info] Player file ";
        const std::string  libraryPrefix  = " [info] Player library ";
        const std::string  assemblyPrefix = " [info] Player assembly ";
        fs::path           defender;
        bool               complete = false, managedRequired = false, managedComplete = false;
        std::set<fs::path> roots;
        if (trace)
        {
            wchar_t system[MAX_PATH];
            auto    length = GetWindowsDirectoryW(system, MAX_PATH);
            if (!length || length >= MAX_PATH)
                throw std::runtime_error("Cannot locate Windows");
            roots                  = {program.parent_path(), fs::canonical(data), fs::canonical(system)};
            result["foreignFiles"] = Json::array();
            PWSTR common           = nullptr;
            if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &common)))
                throw std::runtime_error("Cannot locate Windows program data");
            std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owner(common, CoTaskMemFree);
            defender             = fs::weakly_canonical(fs::path(common) / "Microsoft/Windows Defender/Platform");
            result["libraries"]  = Json::array();
            result["assemblies"] = Json::array();
            result["files"]      = Json::array();
            result["coverage"]   = "Engine file opens, loaded libraries and .NET assemblies. Files opened directly by "
                                   "scripts through .NET are not covered.";
        }
        std::deque<std::string> tail;
        std::ifstream stream(log);
        std::string   marker = " [info] Export check ";
        for (std::string line; std::getline(stream, line);)
        {
            auto record = ExportCheck::LogRecord(line);
            progress.Observe(record, false);
            tail.push_back(line.substr(0, 1024));
            if (tail.size() > 10)
                tail.pop_front();
            if (trace)
            {
                if (record == " [info] Managed file trace required")
                    managedRequired = true;
                else if (record == " [info] Managed file trace complete")
                    managedComplete = true;
                else if (record == prefix + "trace complete")
                    complete = true;
                else if (record.find(prefix) == 0 || record.find(assemblyPrefix) == 0 ||
                         record.find(libraryPrefix) == 0)
                {
                    fs::path   path;
                    const bool library = record.find(libraryPrefix) == 0;
                    if (library || record.find(prefix) == 0)
                    {
                        auto length = library ? libraryPrefix.size() : prefix.size();
                        path        = fs::u8path(Json::parse(std::string(record.substr(length))).get<std::string>());
                        result[library ? "libraries" : "files"].push_back(path.u8string());
                    }
                    else
                    {
                        auto assembly = Json::parse(std::string(record.substr(assemblyPrefix.size())));
                        result["assemblies"].push_back(assembly.at(0));
                        path = fs::u8path(assembly.at(1).get<std::string>());
                        if (path.empty())
                            continue; // Loaded from the package in memory.
                    }
                    auto canonical = fs::weakly_canonical(path);
                    auto inside    = [&](const fs::path& root) {
                        auto it = canonical.begin();
                        for (auto& part : root)
                        {
                            if (it == canonical.end() ||
                                CompareStringOrdinal(part.c_str(), -1, it->c_str(), -1, TRUE) != CSTR_EQUAL)
                                return false;
                            ++it;
                        }
                        return true;
                    };
                    // CoreCLR loads Windows Defender's scan provider from ProgramData.
                    if (!path.is_absolute() ||
                        (!std::any_of(roots.begin(), roots.end(), inside) && !(library && inside(defender))))
                        result["foreignFiles"].push_back(path.u8string());
                }
            }
            if (record.find(marker) == 0)
            {
                auto stats = Json::parse(std::string(record.substr(marker.size())));
                result["failedPipelines"] = stats.value("failedPipelines", 0u);
                if (stats.contains("missingPipelines"))
                    result["missingPipelines"] = stats.at("missingPipelines");
                if (stats.contains("unannouncedPluginPipelines"))
                    result["unannouncedPluginPipelines"] = stats.at("unannouncedPluginPipelines");
                for (auto key : {"frames",
                                 "firstFrameMs",
                                 "frameTimesMs",
                                 "missingShaderVariants",
                                 "queuedInputEvents",
                                 "inputEvents",
                                 "pipelinesDuringPlay",
                                 "shaderCompilerCalls"})
                    result[key] = stats.at(key);
            }
            if (record.find(" [error] ") == 0 || record.find(" [critical] ") == 0)
                result["errors"].push_back(line);
        }
        const bool unreadable = stream.bad() || !stream.eof();
        complete &= !managedRequired || managedComplete;
        std::string failure;
        if (trace)
            result["traceComplete"] = complete;
        if (timeout)
            failure = "Timed out after " + std::to_string((std::max)(120u, frames)) + " seconds without progress";
        else if (unreadable)
            failure = "Cannot read " + log.u8string();
        else if (trace && !result["foreignFiles"].empty())
            failure = "Opened a file outside the game: " + result["foreignFiles"].front().get<std::string>();
        else if (trace && !complete)
            failure = result["errors"].empty() ? "Incomplete file trace. Check the player log." :
                                                 result["errors"].front().get<std::string>();
        else if (code)
            failure = "Player exited with code " + std::to_string(code);
        else if (result.value("frames", 0u) != frames)
            failure = "Game finished " + std::to_string(result.value("frames", 0u)) + " of " +
                      std::to_string(frames) + " requested frames";
        else if (result.at("queuedInputEvents") != result.at("inputEvents"))
            failure = "Game ended before all scripted input was delivered";
        else if (!result["errors"].empty())
            failure = result["errors"].front().get<std::string>();
        else if (result["missingShaderVariants"] != 0 || result["shaderCompilerCalls"] != 0)
            failure = "Shader library is incomplete";
        else if (result.value("failedPipelines", 0u))
            failure = "Background pipeline compilation failed";
        else if (result.value("missingPipelines", 0u) || result.value("pipelinesDuringPlay", 0u))
            failure = "Pipeline library is incomplete";
        if (!failure.empty())
        {
            result["error"] = {{"code", "check_failed"}, {"stage", progress.Phase},
                               {"message", failure + " during " + progress.Phase}, {"logTail", tail}};
        }
        result["checkExitCode"] = failure.empty() ? 0 : 1;
        result["status"] = failure.empty() ? "succeeded" : "failed";
        return result;
    }
    fs::path ExportService::PlayerProgram()
    {
        auto bin     = KansFileSystem::GetExecutableDirectory();
        auto program = bin / "KansPlayer.exe";
        if (EngineInstallation().Source && !fs::exists(program))
            program = bin.parent_path().parent_path() / "KansPlayer" / bin.filename() / "KansPlayer.exe";
        return program;
    }
    unsigned ExportService::RunGame(const fs::path& program, const fs::path& log, unsigned frames)
    {
        auto process = LaunchPlayer(program, log, frames, {}, false);
        CloseHandle(process.hProcess);
        return process.dwProcessId;
    }
    nlohmann::json ExportService::Status(const ExportRequest& request)
    {
        auto          id     = request.Options.at("status").get<std::string>();
        auto          folder = request.File.parent_path() / request.Output;
        std::ifstream marker(folder / ".kans-export.json");
        if (!marker || nlohmann::json::parse(marker).at("buildId") != id)
            throw std::runtime_error("This folder does not contain the requested build");
        auto          log = LaunchLog(id);
        std::ifstream input(log);
        bool          ready = false;
        for (std::string line; std::getline(input, line);)
            if (ExportCheck::LogRecord(line) == R"( [info] Export ready {"firstFrame":true})")
            {
                ready = true;
                break;
            }
        if (input.bad() || (!input.is_open() && fs::exists(log)))
            throw std::runtime_error("Cannot read " + log.u8string());
        return {{"buildId", id}, {"log", log.u8string()}, {"firstFrame", ready}};
    }
    nlohmann::json ExportService::Reply(const ExportResult& result)
    {
        auto reply = result.Summary;
        if (!reply.is_object())
            reply = nlohmann::json::object();
        if (!result.Error.empty() && !reply.contains("error"))
        {
            reply["error"]  = {{"stage", result.Phase}, {"code", "export_failed"}, {"message", result.Error}};
            reply["status"] = "failed";
        }
        // Keep the protocol envelope (including its duplicate text) small. The report has every issue.
        if (reply.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace).size() > 160000)
        {
            for (auto field : {"errors", "warnings", "largest", "files", "phases", "settings"})
                reply.erase(field);
            if (reply.contains("error"))
            {
                size_t bytes = (std::min)(result.Error.size(), size_t(4096));
                while (bytes && bytes < result.Error.size() && (result.Error[bytes] & 0xc0) == 0x80)
                    --bytes;
                reply["error"]["message"] = result.Error.substr(0, bytes);
            }
            reply["warningCount"] = result.Warnings.size();
            reply["truncated"]    = true;
        }
        return reply;
    }
    void ExportService::Cancel()
    {
        m_Cancelled = true;
        m_Build.Cancel();
    }
    ExportResult ExportService::Run(const ExportRequest& request, EditorAssetImportService* editor)
    {
        return Execute(request, editor, nullptr);
    }

    std::shared_ptr<ExportTask> ExportService::Start(ExportRequest request, EditorAssetImportService& editor)
    {
        if (auto error = editor.CheckIdle())
            throw std::runtime_error(error->Message);
        auto task         = std::make_shared<ExportTask>();
        auto job          = CreateRef<EditorAssetImportService::Job>();
        job->CancelExport = [task] { task->Service.Cancel(); };
        job->FinishExport = [task](const AssetError* error) {
            if (error)
                task->Result.Error = error->Message;
            task->Finished = true;
        };
        job->Export = [task, pending = std::move(request)](Project& project, const ExportDispatch& dispatch) mutable {
            // Dispatch owns the coordinator job. Keep it on the worker stack to avoid a reference cycle.
            auto request     = std::move(pending);
            request.Dispatch = dispatch;
            request.Progress = [task](const ExportProgress& progress) {
                std::lock_guard lock(task->Mutex);
                task->Progress = progress;
            };
            task->Result = task->Service.Execute(request, nullptr, &project);
        };
        editor.StartJob({}, {}, {}, {}, {}, {}, job);
        editor.m_Exporting = true;
        return task;
    }

    ExportResult ExportService::Execute(const ExportRequest& request, EditorAssetImportService* editor, Project* worker)
    {
        WorkCancellation cancellation(m_Cancelled);
        ExportResult     result;
        ExportReport     report;
        auto             poll = [&] {
            if (m_Cancelled)
                throw std::runtime_error("Export cancelled");
        };
        auto progress = [&](const std::string& name, uint64_t number, uint64_t total = 0) {
            if (request.Progress)
                request.Progress({result.Phase, name, number, total});
        };
        auto phase = [&](const char* name, const fs::path& path) {
            report.WarningStages.resize(result.Warnings.size(), result.Phase);
            report.Phase(name);
            result.Phase = name;
            progress(path.filename().u8string(), 0);
            poll();
        };
        ExportScratch scratch;
        try
        {
            report.Data["output"]  = request.Output.u8string();
            report.Data["buildId"] = SourceAssetID::Generate().ToString();
            phase("Check", request.Output);
            auto checkEditor = [&] {
                if (!editor && !worker)
                    return;
                if (!request.EditorState)
                    throw std::runtime_error("Check the editor state before exporting");
                ExportEditorState state {};
                poll();
                if (worker)
                    request.Dispatch([&] { state = request.EditorState(); });
                else
                    state = request.EditorState();
                if (state.Playing || state.Testing || state.Building)
                    throw std::runtime_error("Stop Play, tests and builds before exporting");
                if (state.Dirty)
                    throw std::runtime_error("Save all changes before exporting");
            };
            Project* live = nullptr;
            if (editor)
            {
                if (auto error = editor->CheckIdle())
                    throw std::runtime_error(error->Message);
                editor->m_Exporting = true;
                live                = editor->m_Project.get();
            }
            auto release = [editor](Project* project) {
                editor->m_RegistryChange = project->GetRuntimeAssetRegistry();
                editor->m_Exporting      = false;
            };
            std::unique_ptr<Project, decltype(release)> lease(live, release);
            if (worker)
                live = worker;
            checkEditor();
            ExportDestination target(request.File, request.Output, request.Player, poll);
            auto              output      = target.Folder();
            auto              projectLock = JobLock(target.ProjectID());
            auto              location    = output.u8string();
            auto              folderLock  = JobLock(ComputeContentDigest(location.data(), location.size()));
            report.Data                   = {{"buildId", target.BuildID()}, {"output", output.u8string()}};
            auto root                     = request.File.parent_path();
            auto fingerprint              = [](const fs::path& path) {
                if (!fs::exists(path))
                    return std::string();
                return ComputeContentDigest(Player::Require(ReadProductFile(path), path));
            };
            std::map<fs::path, std::string> settingsFiles;
            for (const auto& path : {request.File, root / "Export.yaml", root / "Scripts/GameScripts.csproj"})
                settingsFiles[path] = fingerprint(path);
            auto settings = Player::Require(LoadProjectFile(request.File), request.File);
            auto config   = ExportSettings::Load(root, settings);
            if (request.Development)
            {
                config.Development = *request.Development;
                if (!config.Development)
                    config.Encrypt = true;
            }
            if (request.Scripts)
                config.Scripts = *request.Scripts;
            const auto& overrides = request.Options;
            config.Name           = overrides.value("name", config.Name);
            config.Version        = overrides.value("version", config.Version);
            if (overrides.contains("icon"))
                config.Icon = fs::u8path(overrides.at("icon").get<std::string>());
            if (overrides.contains("startup"))
                config.StartupScene = fs::u8path(overrides.at("startup").get<std::string>());
            if (overrides.value("no-encryption", false))
                config.Encrypt = false;
            config.Validate();
            if (!config.Icon.empty())
            {
                auto file = root / config.Icon;
                if (!fs::is_regular_file(file))
                    throw std::runtime_error("Cannot find the game icon: " + file.u8string());
                settingsFiles[file] = fingerprint(file);
            }
            SplashSource splash;
            if (!config.Splash.Picture.empty())
            {
                try
                {
                    splash                     = ReadSplashSource(root, config.Splash.Picture);
                    settingsFiles[splash.File] = ComputeContentDigest(splash.Bytes);
                }
                catch (const std::exception& error)
                {
                    result.Warnings.push_back(SplashWarning(config.Splash.Picture, error));
                    config.Splash.Picture.clear();
                }
            }
            settings.Name            = config.Name;
            settings.RunInBackground = config.RunInBackground;
            if (!config.StartupScene.empty())
                settings.StartupScene = config.StartupScene;
            if (settings.StartupScene.empty())
                throw std::runtime_error("Choose a start scene");
            report.Data["settings"] = {{"name", settings.Name},
                                       {"version", config.Version},
                                       {"icon", config.Icon.generic_u8string()},
                                       {"startupScene", settings.StartupScene.generic_u8string()},
                                       {"configuration", config.Development ? "Development" : "Release"},
                                       {"encrypted", config.Encrypt},
                                       {"runInBackground", settings.RunInBackground}};
            std::unique_ptr<HeadlessSession> session;
            if (!live)
            {
                session = std::make_unique<HeadlessSession>(request.File);
                live    = &session->GetProject();
            }
            auto& project = *live;
            auto checks = CheckExportPlugins(root, settings, &project);
            result.Warnings.insert(result.Warnings.end(), checks.Warnings.begin(), checks.Warnings.end());
            report.Errors = std::move(checks.Errors);
            if (!report.Errors.empty())
                throw std::runtime_error(report.Errors.front());
            if (!fs::equivalent(project.GetConfig().RootDirectory, root))
                throw std::runtime_error("The open project does not match the selected project");
            auto work = output.parent_path() / (".kans-build-" + target.BuildID());
            scratch.Create(work);
            auto stage = work / "game";
            fs::create_directory(stage);
            GameInputs inputs {session ? KansFileSystem::GetResoucesFolder() : request.Resources,
                               session ? KansFileSystem::GetFontsFolder() : request.Fonts};
            phase("Scripts", root / "Scripts/GameScripts.csproj");
            ScriptSession::Project scripts;
            scripts.File   = root / "Scripts/GameScripts.csproj";
            scripts.Core   = KansFileSystem::GetExecutableDirectory() / "Resources/Scripts/Game";
            scripts.Assets = root / project.GetConfig().AssetDirectory;
            std::optional<ScriptSession::Inputs> scriptInputs;
            if (fs::exists(scripts.File))
                scriptInputs = ScriptSession::Scan(scripts);
            uint64_t           lines = 0;
            std::exception_ptr callbackError;
            inputs.Scripts = PublishScripts(
                root,
                work / "scripts",
                config.Scripts,
                [&](std::string_view line) {
                    try
                    {
                        progress(std::string(line), ++lines);
                    }
                    catch (...)
                    {
                        callbackError = std::current_exception();
                    }
                },
                &m_Build);
            if (callbackError)
                std::rethrow_exception(callbackError);
            report.Scripts(inputs.Scripts, result);
            if (scriptInputs)
            {
                auto scratchRoot = fs::canonical(work / "scripts");
                bool recorded    = false;
                for (const auto& entry : fs::recursive_directory_iterator(scratchRoot / "artifacts/isolated"))
                {
                    poll();
                    if (entry.path().filename() != "inputs.list")
                        continue;
                    recorded = true;
                    std::ifstream stream(entry.path());
                    for (std::string line; std::getline(stream, line);)
                    {
                        poll();
                        if (line.empty())
                            continue;
                        auto path     = fs::canonical(fs::u8path(line));
                        auto relative = path.lexically_relative(scratchRoot);
                        if ((relative.empty() || *relative.begin() == "..") && !settingsFiles.count(path))
                            settingsFiles[path] = fingerprint(path);
                    }
                    if (!stream.eof())
                        throw std::runtime_error("Cannot read script inputs: " + entry.path().u8string());
                }
                if (!recorded)
                    throw std::runtime_error("Cannot verify script inputs: " + scripts.File.u8string());
            }
            phase("Collect", request.File);
            struct InspectionHost
            {
                bool Owned = false;
                ~InspectionHost()
                {
                    if (Owned)
                        ScriptEngine::ShutDown();
                }
            } host;
            if (session && inputs.Scripts.Backend != ScriptBackend::Disabled && !ScriptEngine::IsInitialized())
            {
                host.Owned = ScriptEngine::Init(ScriptInitOptions::Editor());
                if (!host.Owned)
                    throw std::runtime_error("Cannot start script inspection: " + ScriptEngine::GetLastError());
            }
            std::function<void()> recheck;
            auto                  plan = PlanExport(
                project,
                request.File,
                inputs.Resources,
                inputs.Fonts,
                [&](const AssetSourceProgress& item) { progress(item.Path, item.Completed, item.Total); },
                [&] { return m_Cancelled.load(); },
                request.Dispatch,
                &inputs.Scripts,
                settings.StartupScene,
                &recheck);
            result.Warnings.insert(result.Warnings.end(), plan.Warnings.begin(), plan.Warnings.end());
            report.Errors  = plan.Errors;
            result.Targets = std::move(plan.Targets);
            poll();
            if (!plan.Errors.empty())
                throw std::runtime_error(plan.Errors.front());
            report.Data["plugins"] = nlohmann::json::array();
            for (const auto& name : project.GetPlugins().Order)
            {
                const auto& manifest = project.GetPlugins().Plugins.at(name).Manifest;
                if (manifest.Type != PluginType::Runtime)
                    continue;
                uint64_t bytes = 0;
                for (const auto& file : plan.PluginFiles)
                    if (file.Plugin == name)
                        bytes += file.Bytes;
                report.Data["plugins"].push_back({{"name", name}, {"version", manifest.Version}, {"bytes", bytes}});
            }
            phase("Shaders", "Builtins");
            ShaderCook cook;
            {
                size_t jobs     = 0;
                cook.Checkpoint = [&] {
                    if (++jobs % 32 == 0)
                        progress("Shader programs", cook.Library.Size());
                    poll();
                };
                auto products = project.GetProductDirectory();
                cook.Game(plan, *Player::Require(LooseFileAssetProvider::Open(products), products));
                cook.Checkpoint = {};
                result.Warnings.insert(result.Warnings.end(), cook.Warnings.begin(), cook.Warnings.end());
                report.Data["shaders"]   = cook.Library.Size();
                report.Data["pipelines"] = cook.Pipelines.Records().size();
                inputs.Shaders           = &cook;
            }
            auto archive = stage / "Game.kpak";
            phase("Package", archive);
            PackageOptions options {config.Development, config.Encrypt, [&] { return m_Cancelled.load(); }};
            auto           keys = KeyStore(settings);
            if (options.Encrypt)
            {
                inputs.Keys = &keys;
                Assignment current(target.ProjectID(), settings.ExportKeyId);
                if (current.ID.empty())
                    current.Select(keys.CreateKey());
                settings.ExportKeyId = current.ID;
            }
            size_t entries = 0;
            options.Stored = [&](const std::string& name, uint64_t size) {
                report.Stored(name, size);
                progress(name, ++entries);
            };
            auto key = PackGame(archive, project, settings, plan, inputs, options);
            phase("Runtime", request.Player);
            auto   files = RuntimeFiles(request.Player, plan, inputs.Scripts);
            auto   exe   = stage / fs::u8path(settings.Name + ".exe");
            size_t index = 0;
            for (const auto& file : files)
            {
                progress(file.Destination.generic_u8string(), ++index, files.size());
                poll();
                auto destination = file.Source == request.Player ? exe : stage / file.Destination;
                fs::create_directories(destination.parent_path());
                if (!CopyFileExW(
                        file.Source.c_str(),
                        destination.c_str(),
                        [](LARGE_INTEGER,
                           LARGE_INTEGER,
                           LARGE_INTEGER,
                           LARGE_INTEGER,
                           DWORD,
                           DWORD,
                           HANDLE,
                           HANDLE,
                           LPVOID context) -> DWORD {
                            return static_cast<std::atomic<bool>*>(context)->load() ? PROGRESS_CANCEL :
                                                                                      PROGRESS_CONTINUE;
                        },
                        &m_Cancelled,
                        nullptr,
                        COPY_FILE_FAIL_IF_EXISTS))
                    throw std::runtime_error("Cannot copy " + file.Source.u8string() + ": " +
                                             std::system_category().message(GetLastError()));
            }
            for (const auto& binary : plan.PluginFiles)
                if (fingerprint(stage / binary.Destination) != binary.Digest)
                    throw std::runtime_error("Plugin " + binary.Plugin + " changed during export.");
            std::optional<PackageKey> splashKey;
            if (!config.Splash.Picture.empty())
            {
                SplashPicture picture;
                try
                {
                    // Collection may create import metadata. Record the bytes used by the decoder.
                    auto sidecar = splash.File;
                    sidecar += ".kmeta";
                    std::string digest;
                    picture                = PrepareSplashPicture(splash.Decode(&digest), config.Splash.Background);
                    settingsFiles[sidecar] = std::move(digest);
                }
                catch (const std::exception& error)
                {
                    result.Warnings.push_back(SplashWarning(config.Splash.Picture, error));
                    config.Splash.Picture.clear();
                }
                if (!picture.Pixels.empty())
                {
                    poll();
                    PackageContents contents;
                    contents.Manifest = std::to_string(picture.Size.x) + " " + std::to_string(picture.Size.y);
                    contents.Entries.push_back(
                        {PackageKind::SplashPicture, "Picture", {}, [&] { return picture.Pixels; }});
                    std::optional<ProjectKey> master;
                    if (options.Encrypt)
                        master = keys.Load(settings.ExportKeyId);
                    auto splashOptions   = options;
                    splashOptions.Stored = {};
                    splashKey            = ExportPackageWriter::Write(
                        stage / "Splash.kpak", std::move(contents), master ? &*master : nullptr, splashOptions);
                }
            }
            WritePlayerResources(exe, root, config, &settings);
            if (splashKey)
                PersonalizePlayer(exe, *splashKey, options.Development, PlayerContent::Splash);
            PersonalizePlayer(exe, key, options.Development);
            phase("Verify", archive);
            GamePackage::Open(archive, key, options.Development);
            phase("Publish", output);
            recheck();
            checkEditor();
            if (scriptInputs && *scriptInputs != ScriptSession::Scan(scripts))
                throw std::runtime_error("Script inputs changed during export: " + scripts.File.u8string());
            for (const auto& [file, digest] : settingsFiles)
            {
                poll();
                if (fingerprint(file) != digest)
                    throw std::runtime_error("This file changed during export: " + file.u8string());
            }
            poll();
            target.Publish(stage, result.Warnings);
            report.Installed(target.Sizes);
            if (request.Launch)
            {
                phase("Launch", output);
                auto log = LaunchLog(target.BuildID());
                fs::create_directories(log.parent_path());
                auto program = output / exe.filename();
                poll();
                report.Data["pid"]      = RunGame(program, log, request.Options.value("frames", 0u));
                report.Data["log"]      = log.u8string();
                report.Data["launched"] = true;
            }
            result.Phase = "Done";
        }
        catch (const std::exception& error)
        {
            result.Cancelled = m_Cancelled;
            result.Error     = result.Cancelled ? "Export cancelled" : error.what();
        }
        scratch.Clean(result.Warnings);
        report.Finish(result);
        return result;
    }
} // namespace Kans
#endif
