#include "kspch.h"
#include "ExportService.h"
#include <fstream>
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/WorkCancellation.h"
#include "Kans3D/Project/PlayerSettings.h"
#include "ExportDestination.h"
#include "ExportProtection.h"
#include "ExportReport.h"
#include "KansEditorCore/EditorAssetImportService.h"
#include "KansEditorCore/HeadlessSession.h"
#include "KansEditorCore/ScriptSession.h"
#include "PlayerResources.h"
#ifdef _WIN32
#include <Windows.h>
#include "Kans3D/Asset/Storage/ExportKeys.h"
#include "Kans3D/Project/GamePackage.h"
#include "Kans3D/Project/PlayerAssets.h"
#include "Kans3D/Renderer/Shading/ShaderCook.h"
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

            Assignment(const std::string& identity, const std::string& fallback) :
                File(Player::UserDirectory("Kans3D") / "Export" / (identity + ".id")), ID(fallback)
            {
                if (!fs::exists(File))
                    return;
                auto bytes = Player::Require(ReadProductFile(File, 32), File);
                if (bytes.size() != 32)
                    throw std::runtime_error("Invalid key assignment: " + File.u8string());
                ID.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                if (ID.find_first_not_of("0123456789abcdef") != std::string::npos)
                    throw std::runtime_error("Invalid key assignment: " + File.u8string());
            }

            void Select(const std::string& id)
            {
                fs::create_directories(File.parent_path());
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
        auto       identity = ExportDestination::ProjectIdentity(project, settings.ExportKeyId);
        auto       lock     = JobLock(identity);
        Assignment current(identity, settings.ExportKeyId);
        auto       keys = KeyStore(settings);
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
            config.Validate();
            if (!config.Icon.empty())
            {
                auto file = root / config.Icon;
                if (!fs::is_regular_file(file))
                    throw std::runtime_error("Cannot find the game icon: " + file.u8string());
                settingsFiles[file] = fingerprint(file);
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
            if (!project.PluginStartupError().empty())
                throw std::runtime_error(project.PluginStartupError());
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
            report.Errors = plan.Errors;
            result.Targets = std::move(plan.Targets);
            poll();
            if (!plan.Errors.empty())
                throw std::runtime_error(plan.Errors.front());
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
            if (config.Icon.empty() && fs::exists(inputs.Resources / "Icon/Kans3D.ico"))
            {
                auto defaults = config;
                defaults.Icon = "Icon/Kans3D.ico";
                WritePlayerResources(exe, inputs.Resources, defaults);
            }
            else
                WritePlayerResources(exe, root, config);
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
            result.Phase = "Done";
            report.Installed(target.Sizes);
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
