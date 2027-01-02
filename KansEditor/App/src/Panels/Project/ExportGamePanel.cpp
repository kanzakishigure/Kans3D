#include "ExportGamePanel.h"
#ifdef _WIN32
#include <Windows.h>
#include <imgui.h>
#include <cmath>
#include <cstring>
#include <set>
#include <misc/cpp/imgui_stdlib.h>
#include "Kans3D/Core/Engine.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Project/PlayerAssets.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Export/ExportDestination.h"
#include "KansEditorCore/Export/PlayerResources.h"
#include "KansEditorCore/Export/SplashPicture.h"
#include "KansEditorCore/Launcher/EditorProcess.h"
#include "UI/Fields/PropertyGrid.h"

namespace Kans
{
    namespace fs   = std::filesystem;
    namespace Grid = PropertyGrid;

    namespace
    {
        std::string SizeText(uint64_t bytes)
        {
            if (bytes < 1024)
                return std::to_string(bytes) + " B";
            char   buffer[64];
            double amount = double(bytes);
            for (auto unit : {"KB", "MB", "GB", "TB", "PB", "EB"})
            {
                amount /= 1024;
                if (amount < 1024)
                {
                    std::snprintf(buffer, sizeof(buffer), "%.1f %s", amount, unit);
                    return buffer;
                }
            }
            return std::to_string(bytes) + " B";
        }
        void Message(const char* label, const std::string& value, bool warning = false)
        {
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  warning ? EditorTheme::Colors().Warning : EditorTheme::Colors().Danger);
            Grid::Text(label, value);
            ImGui::PopStyleColor();
        }
        float ButtonWidth(const char* title)
        {
            return ImGui::CalcTextSize(title).x + 2 * ImGui::GetStyle().FramePadding.x;
        }
        void Field(std::string value, const char* button, float reserve = 0)
        {
            auto width = std::fmax(1.f,
                                   ImGui::GetContentRegionAvail().x - reserve - ButtonWidth(button) -
                                       ImGui::GetStyle().ItemSpacing.x);
            ImGui::SetNextItemWidth(width);
            ImGui::InputText("##path", value.data(), value.size() + 1, ImGuiInputTextFlags_ReadOnly);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", value.c_str());
            ImGui::SameLine();
        }
    } // namespace
    void ExportGamePanel::Bind(const fs::path& file, EditorAssetImportService* service)
    {
        *this = {};
        File  = file;
        m_Service = service;
        try
        {
            m_ProjectTime = fs::last_write_time(file);
            Project       = Kans::Player::Require(LoadProjectFile(file), file);
            m_Saved = Settings = ExportSettings::Load(file.parent_path(), Project);
            Folder             = (file.parent_path().parent_path() / fs::u8path(Project.Name + " Game")).u8string();
            Player             = ExportService::PlayerProgram();
            RefreshKey();
            CheckTools();
        }
        catch (const std::exception& error)
        {
            m_LoadError = error.what();
        }
    }

    void ExportGamePanel::RefreshProject()
    {
        if (!m_LoadError.empty() || Busy())
            return;
        try
        {
            auto stamp = fs::last_write_time(File);
            if (stamp != m_ProjectTime)
            {
                Project       = Kans::Player::Require(LoadProjectFile(File), File);
                m_ProjectTime = stamp;
            }
        }
        catch (const std::exception& error)
        {
            m_LoadError = error.what();
        }
    }

    void ExportGamePanel::CheckTools()
    {
        Tools.clear();
        try
        {
            auto scripts = File.parent_path() / "Scripts/GameScripts.csproj";
            if (fs::exists(scripts))
            {
                if (Settings.Scripts == ScriptBackend::NativeAot)
                    Tools = NativeScriptIssue(File.parent_path());
                else if (ScriptBuild::Arguments(scripts, ScriptBuild::Config::Release).empty())
                    Tools = EngineInstallation().Source ? "Install the .NET 10 SDK" :
                                                          "Restore the bundled .NET SDK in the engine's dotnet folder.";
            }
        }
        catch (const std::exception& error)
        {
            Tools = error.what();
        }
    }

    void ExportGamePanel::CheckFolder()
    {
        m_CheckedFolder = Folder;
        try
        {
            ExportDestination::ValidateFolder(File, fs::u8path(Folder), Player);
            m_FolderError.clear();
        }
        catch (const std::exception& error)
        {
            m_FolderError = error.what();
        }
    }

    void ExportGamePanel::CheckFiles(bool force)
    {
        const auto            root  = File.parent_path();
        auto                  scene = Settings.StartupScene.empty() ? Project.StartupScene : Settings.StartupScene;
        std::vector<fs::path> files {File,
                                     root / scene,
                                     root / Settings.Icon,
                                     root / Settings.Splash.Picture,
                                     Player,
                                     root / fs::u8path(Folder),
                                     root / "Scripts/GameScripts.csproj"};
        for (auto& watch : m_Watches)
            if (WaitForSingleObject(watch.get(), 0) != WAIT_TIMEOUT)
                force = true;
        const bool importing = m_Service && m_Service->CheckIdle().has_value();
        force |= m_CheckPending && !importing;
        if (!force && files == m_Watched && Folder == m_CheckedFolder)
            return;
        if (force && !m_Watched.empty())
            CheckTools();
        RefreshProject();
        scene     = Settings.StartupScene.empty() ? Project.StartupScene : Settings.StartupScene;
        files[1]  = root / scene;
        m_Watched = files;
        m_Watches.clear();
        auto settings = Project;
        settings.StartupScene = scene;
        try
        {
            m_CheckPending = importing;
            if (!importing)
                m_Plugins = m_Service ? m_Service->CheckPlugins(settings) : CheckExportPlugins(root, settings);
        }
        catch (const std::exception& error)
        {
            m_Plugins = {};
            m_Plugins.Errors.push_back(error.what());
        }
        files.insert(files.end(), m_Plugins.Scenes.begin(), m_Plugins.Scenes.end());
        for (const auto& directory : {root / "Plugins", EnginePluginDirectory()})
        {
            auto handle = FindFirstChangeNotificationW(directory.c_str(), TRUE,
                FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE);
            if (handle != INVALID_HANDLE_VALUE)
                m_Watches.emplace_back(handle, FindCloseChangeNotification);
        }
        std::set<fs::path> dirs;
        for (auto& file : files)
        {
            auto dir = file.parent_path();
            while (!dir.empty() && dirs.insert(dir).second)
            {
                auto handle = FindFirstChangeNotificationW(dir.c_str(),
                                                           FALSE,
                                                           FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                                               FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);
                if (handle != INVALID_HANDLE_VALUE)
                {
                    m_Watches.emplace_back(handle, FindCloseChangeNotification);
                    break;
                }
                if (dir.parent_path() == dir)
                    break;
                dir = dir.parent_path();
            }
        }
        if (!Folder.empty())
            CheckFolder();
        else
        {
            m_CheckedFolder.clear();
            m_FolderError.clear();
        }
        std::error_code ec;
        m_SceneReady  = !scene.empty() && fs::is_regular_file(files[1], ec);
        m_PlayerReady = fs::is_regular_file(Player, ec);
        m_Preview.clear();
        m_IconError.clear();
        m_PreviewResolution = {};
        if (!Settings.Icon.empty())
        {
            try
            {
                ValidatePlayerIcon(files[2]);
            }
            catch (const std::exception& error)
            {
                m_IconError = "Cannot use this icon. " + std::string(error.what());
            }
        }
    }
    std::string ExportGamePanel::Problem()
    {
        if (!m_LoadError.empty())
            return m_LoadError;
        try
        {
            CheckFiles(false);
            if (!Block.empty())
                return Block;
            if (Folder.empty())
                return "Choose a game folder";
            Settings.Validate();
            if (Folder == m_CheckedFolder && !m_FolderError.empty())
                return m_FolderError;

            if (!m_SceneReady)
                return "Choose a start scene";
            if (!m_Plugins.Errors.empty())
                return m_Plugins.Errors.front();
            if (!m_IconError.empty())
                return m_IconError;
            if (!m_PlayerReady)
                return "Cannot find KansPlayer.exe";
            if (Settings.Encrypt && !m_KeyError.empty())
                return m_KeyError;
            if (Settings.Encrypt && !Key.ID.empty() && !Key.Ready)
                return "Import the missing key or replace it";
            return Tools;
        }
        catch (const std::exception& error)
        {
            return error.what();
        }
    }

    std::string ExportGamePanel::Feedback(const std::string& problem) const
    {
        if (!m_SaveError.empty())
            return problem.empty() ? m_SaveError : m_SaveError + "\n" + problem;
        return problem.empty() ? Status : problem;
    }

    bool ExportGamePanel::Save()
    {
        try
        {
            const auto values = [](const ExportSettings& value) {
                return std::tie(value.Name,
                                value.Version,
                                value.Icon,
                                value.StartupScene,
                                value.Scripts,
                                value.Development,
                                value.Encrypt,
                                value.RunInBackground,
                                value.Splash);
            };
            const auto current = ExportSettings::Load(File.parent_path(), Project);
            if (values(current) != values(m_Saved))
                throw std::runtime_error("Export.yaml changed. Reload before saving.");
            if (values(Settings) != values(m_Saved))
            {
                Settings.Save(File.parent_path());
                m_Saved = Settings;
            }
            m_SaveError.clear();
            Status = "Settings saved";
            return true;
        }
        catch (const std::exception& error)
        {
            Status = m_SaveError = error.what();
            return false;
        }
    }

    void ExportGamePanel::Start(EditorAssetImportService&          service,
                                EditorProgress&                    list,
                                std::function<ExportEditorState()> state)
    {
        if (Task)
        {
            Status = "An export is already running";
            return;
        }
        try
        {
            RefreshKey();
            CheckFiles(true);
            Status = Problem();
            if (!Status.empty() || !Save())
                return;
            ExportRequest request {File,
                                   fs::u8path(Folder),
                                   Player,
                                   KansFileSystem::GetResoucesFolder(),
                                   KansFileSystem::GetFontsFolder()};
            request.EditorState = std::move(state);
            Begin(std::move(request), service, list);
        }
        catch (const std::exception& error)
        {
            Status = error.what();
        }
    }

    void ExportGamePanel::Begin(ExportRequest                   request,
                                EditorAssetImportService&       service,
                                EditorProgress&                 list,
                                std::shared_ptr<nlohmann::json> client)
    {
        Progress = {"Check", request.Output.u8string()};
        Task     = ExportService::Start(std::move(request), service);
        m_Client = client;
        m_Agent  = bool(client);
        Status.clear();
        Result.reset();
        m_Cancelling = false;
        m_Start      = EditorProgress::Clock::now();
        m_ID         = list.Begin(EditorProgressCategory::Export, "Export Game", [this] { Cancel(); });
    }
    void ExportGamePanel::Cancel()
    {
        if (!Waiting.empty())
        {
            Waiting.clear();
            Status = "Export cancelled";
        }
        if (Task && !m_Cancelling)
        {
            m_Cancelling = true;
            Task->Service.Cancel();
        }
    }

    void ExportGamePanel::Poll(EditorProgress& list, const fs::path& project)
    {
        if (!Task)
            return;
        if (project != File || (m_Agent && m_Client.expired()))
            Cancel();
        {
            std::lock_guard lock(Task->Mutex);
            if (!Task->Progress.Phase.empty())
                Progress = Task->Progress;
        }
        list.Update(m_ID,
                    (m_Cancelling ? "Cancelling " : "") + Progress.Phase + "  " + Progress.Name,
                    Progress.Number,
                    Progress.Total);
        if (!Task->Finished)
            return;
        if (auto client = m_Client.lock())
            (*client)["reply"] = ExportService::Reply(Task->Result);
        m_Client.reset();
        Result = std::move(Task->Result);
        Task.reset();
        RefreshKey();
        Status.clear();
        list.Finish(m_ID,
                    Result->Cancelled     ? EditorProgressState::Cancelled :
                    Result->Error.empty() ? EditorProgressState::Succeeded :
                                            EditorProgressState::Failed,
                    Result->Error);
    }

    ExportGamePanel::Action ExportGamePanel::DrawResult()
    {
        auto       action  = Action::None;
        auto&      report  = Result->Summary;
        const bool success = !Result->Cancelled && Result->Error.empty();
        if (ImGui::BeginChild("##Report", {0, -ImGui::GetFrameHeightWithSpacing()}))
        {
            if (Grid::BeginGroup("Result"))
            {
                Grid::Text("Status", Result->Cancelled ? "Cancelled" : success ? "Game exported" : "Export failed");
                if (report.is_object())
                {
                    Grid::Text("Folder", report.value("output", Folder));
                    if (success)
                    {
                        auto folder = fs::u8path(report.at("output").get<std::string>());
                        if (Grid::Row("Game"))
                        {
                            if (ImGui::Button("Open Folder"))
                                Status = EditorProcess::OpenInFileManager(folder).value_or("");
                            ImGui::SameLine();
                            if (ImGui::Button("Run"))
                            {
                                const auto exe =
                                    folder / fs::u8path(report.at("settings").at("name").get<std::string>() + ".exe");
                                try
                                {
                                    ExportService::RunGame(exe);
                                    Status.clear();
                                }
                                catch (const std::exception& error)
                                {
                                    Status = error.what();
                                }
                            }
                        }
                        Grid::Text("Package", SizeText(report.value("packageBytes", uint64_t {})));
                        Grid::Text("Installed", SizeText(report.value("installedBytes", uint64_t {})));
                        Grid::Text("Shaders", std::to_string(report.value("shaders", uint64_t {})));
                        Grid::Text("Pipelines", std::to_string(report.value("pipelines", uint64_t {})));
                    }
                    char elapsed[64];
                    std::snprintf(elapsed, sizeof(elapsed), "%.1f s", report.value("milliseconds", 0.0) / 1000);
                    Grid::Text("Elapsed", elapsed);
                }
                if (!Status.empty())
                    Message("Message", Status);
                auto issue = [&](const std::string& message) {
                    if (!Grid::Row("Error"))
                        return;
                    ImGui::AlignTextToFramePadding();
                    ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().Danger);
                    ImGui::TextWrapped("%s", message.c_str());
                    ImGui::PopStyleColor();
                    if (ImGui::IsItemHovered())
                    {
                        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                        ImGui::SetTooltip("Show the object or asset");
                        if (ImGui::IsItemClicked())
                        {
                            Issue  = message;
                            action = Action::Locate;
                        }
                    }
                };
                if (report.contains("errors") && !report.at("errors").empty())
                    for (const auto& error : report.at("errors"))
                        issue(error.get<std::string>());
                else if (!Result->Error.empty() && !Result->Cancelled)
                    issue(Result->Error);
                for (const auto& warning : Result->Warnings)
                    Message("Warning", warning, true);
                Grid::EndGroup();
            }
            if (report.contains("largest") && Grid::BeginGroup("Largest files"))
            {
                for (const auto& row : report.at("largest"))
                    Grid::Text(SizeText(row.at("bytes").get<uint64_t>()).c_str(), row.at("name").get<std::string>());
                Grid::EndGroup();
            }
        }
        ImGui::EndChild();
        if (ImGui::Button("Settings"))
        {
            Result.reset();
            Status.clear();
        }
        ImGui::SameLine();
        return ImGui::Button("Close") ? Action::Close : action;
    }

    void ExportGamePanel::DrawIconPreview()
    {
        if (m_Preview != Settings.Icon)
        {
            m_Preview       = Settings.Icon;
            m_HasIcon       = false;
            const auto file = File.parent_path() / m_Preview;
            auto icon = static_cast<HICON>(LoadImageW(nullptr, file.c_str(), IMAGE_ICON, 32, 32, LR_LOADFROMFILE));
            if (icon)
            {
                auto       dc = CreateCompatibleDC(nullptr);
                BITMAPINFO info {};
                info.bmiHeader = {sizeof(BITMAPINFOHEADER), 32, -32, 1, 32, BI_RGB};
                void* pixels   = nullptr;
                auto  bitmap   = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
                if (dc && bitmap)
                {
                    auto previous = SelectObject(dc, bitmap);
                    PatBlt(dc, 0, 0, 32, 32, BLACKNESS);
                    m_HasIcon = DrawIconEx(dc, 0, 0, icon, 32, 32, 0, nullptr, DI_NORMAL);
                    GdiFlush();
                    std::memcpy(m_Pixels.data(), pixels, sizeof(m_Pixels));
                    SelectObject(dc, previous);
                }
                if (bitmap)
                    DeleteObject(bitmap);
                if (dc)
                    DeleteDC(dc);
                DestroyIcon(icon);
            }
        }
        if (!m_HasIcon)
        {
            Message("Preview", "Cannot read this icon");
            return;
        }
        if (Grid::Row("Preview"))
        {
            const auto  start = ImGui::GetCursorScreenPos();
            const float unit  = EditorTheme::Px(32) / 32;
            auto        draw  = ImGui::GetWindowDrawList();
            for (int y = 0; y < 32; ++y)
                for (int x = 0; x < 32; ++x)
                {
                    const auto rgb = m_Pixels[y * 32 + x];
                    draw->AddRectFilled({start.x + x * unit, start.y + y * unit},
                                        {start.x + (x + 1) * unit, start.y + (y + 1) * unit},
                                        IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 255));
                }
            ImGui::Dummy({32 * unit, 32 * unit});
        }
    }

    void ExportGamePanel::RefreshKey()
    {
        try
        {
            Key = ExportProtection::Access(File);
            m_KeyError.clear();
        }
        catch (const std::exception& error)
        {
            m_KeyError = error.what();
        }
    }

    void ExportGamePanel::AskKey(ExportProtection::Action action)
    {
        if (Task)
            return;
        m_KeyAction = action;
        m_Backup.clear();
        m_Answer.clear();
        m_OpenQuestion = true;
    }

    void ExportGamePanel::DrawKeyPrompt()
    {
        using Operation = ExportProtection::Action;
        if (m_KeyAction == Operation::Inspect)
            return;
        const bool  replace = m_KeyAction == Operation::Replace;
        const bool  backup  = m_KeyAction == Operation::Backup;
        const char* title   = replace ? "Replace key?" : backup ? "Back Up Key" : "Import Key";
        if (m_OpenQuestion || !ImGui::IsPopupOpen(title))
        {
            ImGui::OpenPopup(title);
            m_OpenQuestion = false;
        }
        const auto* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, {0.5f, 0.5f});
        ImGui::SetNextWindowSize({(std::min)(EditorTheme::Px(440), viewport->WorkSize.x - EditorTheme::Px(20)), 0});
        if (!ImGui::BeginPopupModal(
                title, nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize))
            return;
        if (replace)
            ImGui::TextWrapped(
                "New exports will use a new key. Games already exported keep working. Existing keys stay "
                "on this computer.");
        else
        {
            ImGui::TextWrapped(
                backup ? "Save a password-protected copy. Keep the password with your backup records." :
                         "Use the key from this backup for future exports. Games already exported keep working.");
            ImGui::TextUnformatted("Backup file");
            ImGui::SetNextItemWidth(-1);
            ImGui::InputText("##backup", &m_Backup);
            if (ImGui::Button("Browse"))
                m_Picker.Start(File.parent_path().parent_path(),
                               backup ? "Backup folder" : "Choose backup",
                               backup ? "" : ".kkey",
                               m_KeyError,
                               [this, backup](const fs::path& path) {
                                   m_Backup = (backup ? path / fs::u8path(Project.Name + ".kkey") : path).u8string();
                               });
            ImGui::TextUnformatted("Password");
            ImGui::SetNextItemWidth(-1);
            ImGui::InputText("##password", &m_Password, ImGuiInputTextFlags_Password);
        }
        if (!m_Answer.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().Danger);
            ImGui::TextWrapped("%s", m_Answer.c_str());
            ImGui::PopStyleColor();
        }
        bool close = false;
        if (ImGui::Button(replace ? "Replace" : backup ? "Back Up" : "Import"))
        {
            try
            {
                if (!replace && !fs::u8path(m_Backup).is_absolute())
                    throw std::runtime_error("Choose a backup file with a full path");
                Key    = ExportProtection::Access(File, m_KeyAction, fs::u8path(m_Backup), m_Password, true);
                Status = backup ? "Key backed up" : replace ? "Key replaced" : "Key imported";
                m_KeyError.clear();
                close = true;
            }
            catch (const std::exception& error)
            {
                m_Answer = error.what();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || close || ImGui::IsKeyPressed(ImGuiKey_Escape))
        {
            SecureZeroMemory(m_Password.data(), m_Password.size());
            m_Password.clear();
            m_KeyAction = Operation::Inspect;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    void ExportGamePanel::ReleasePreview()
    {
        if (m_Splash.Image)
        {
            m_Splash            = {};
            m_PreviewResolution = {};
            m_PictureError.clear();
        }
    }

    void ExportGamePanel::DrawSplash()
    {
        if (!Grid::BeginGroup("Splash screen"))
            return;
        auto&      splash = Settings.Splash;
        auto&      path   = splash.Picture;
        const auto root   = File.parent_path();
        ImGui::PushID("Splash");
        Grid::Checkbox("Engine logo", splash.EngineLogo);
        const bool selected = !path.empty();
        if (Grid::Row("Picture", "Choose a texture in this project", selected))
        {
            Field(selected ? path.generic_u8string() : "None",
                  "Browse",
                  selected ? ImGui::GetFrameHeight() + EditorTheme::Px(4) : 0);
            if (ImGui::Button("Browse"))
                m_Picker.Start(
                    root / Project.AssetDirectory,
                    "Splash picture",
                    ".png;*.jpg;*.jpeg;*.bmp;*.tga;*.psd;*.hdr;*.dds;*.ktex",
                    m_RefusedPicture,
                    [this, root](const fs::path& file) {
                        const auto relative = file.lexically_relative(root);
                        if (relative.empty() || *relative.begin() == "..")
                            m_RefusedPicture = "Choose a picture inside the project";
                        else
                            Settings.Splash.Picture = relative;
                    },
                    m_ChoosePicture);
            if (Grid::RowReset(selected))
            {
                path.clear();
                m_RefusedPicture.clear();
            }
        }
        if (!m_RefusedPicture.empty())
            Message("Picture issue", m_RefusedPicture);
        Grid::Color3("Background", splash.Background);
        int fit = int(splash.Fit);
        if (Grid::Combo("Fit", SplashFitNames, 3, fit))
            splash.Fit = SplashFit(fit);
        if (Grid::Float("Minimum time", splash.MinimumTime, .05f, 0, 0, "%.2f s"))
            splash.MinimumTime = std::fmax(0.f, splash.MinimumTime);
        if (Grid::Row("Preview") && Project.GameResolution.x && Project.GameResolution.y)
        {
            auto        resolution = glm::vec2(Project.GameResolution);
            const float width      = std::fmax(1.f, std::fmin(EditorTheme::Px(272), ImGui::GetContentRegionAvail().x));
            float       scale      = std::fmin(width / resolution.x, EditorTheme::Px(153) / resolution.y);
            auto        size       = glm::max(glm::ivec2(1), glm::ivec2(glm::round(resolution * scale)));
            auto        icon       = Settings.Icon.empty() ? fs::path {} : root / Settings.Icon;
            if (m_PreviewResolution != Project.GameResolution || m_Splash.Size != size ||
                m_Splash.Settings.EngineLogo != splash.EngineLogo || m_Splash.Settings.Picture != path ||
                m_Splash.Settings.Background != splash.Background || m_Splash.Settings.Fit != splash.Fit ||
                m_Splash.Icon != icon || m_Splash.Name != Settings.Name)
            {
                m_PreviewResolution = Project.GameResolution;
                m_Splash.Settings   = splash;
                m_Splash.Name       = Settings.Name;
                m_Splash.Icon       = icon;
                m_PictureError.clear();
                try
                {
                    if (!path.empty())
                        m_Splash.Picture = PrepareSplashPicture(root, splash);
                }
                catch (const std::exception& error)
                {
                    m_PictureError = error.what();
                }
                try
                {
                    m_Splash.Render(size, scale, scale);
                }
                catch (const std::exception& error)
                {
                    m_PictureError = error.what();
                    m_Splash.Pixels.clear();
                }
                m_Splash.Picture = {};
            }
            auto pos = ImGui::GetCursorScreenPos();
            if (!m_Splash.Pixels.empty())
                m_Splash.Draw({pos.x, pos.y}, 1.f, true);
            ImGui::Dummy({float(size.x), float(size.y)});
        }
        if (!m_PictureError.empty())
            Message("Picture issue", m_PictureError, true);
        ImGui::PopID();
        Grid::EndGroup();
    }

    ExportGamePanel::Action ExportGamePanel::Draw()
    {
        m_Picker.Poll();
        Action     action = Action::None;
        const auto root   = File.parent_path();
        if (!m_LoadError.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().Danger);
            ImGui::TextWrapped("%s", m_LoadError.c_str());
            ImGui::PopStyleColor();
            if (ImGui::Button("Reload"))
                Bind(fs::path(File));
            return Action::None;
        }
        if (!Waiting.empty())
        {
            ImGui::TextWrapped("Waiting for saved assets to finish importing before export.");
            if (ImGui::Button("Cancel"))
                Cancel();
            return Action::None;
        }
        if (Task)
        {
            if (Grid::BeginGroup("Progress"))
            {
                Grid::Text("Phase", Progress.Phase);
                auto count = std::to_string(Progress.Number);
                if (Progress.Total)
                    count += " / " + std::to_string(Progress.Total);
                Grid::Text("Items", count);
                Grid::Text("Current", Progress.Name);
                const auto seconds =
                    std::chrono::duration_cast<std::chrono::seconds>(EditorProgress::Clock::now() - m_Start).count();
                Grid::Text("Elapsed", std::to_string(seconds) + " s");
                if (Grid::Row("Progress"))
                    ImGui::ProgressBar(Progress.Total ? float(Progress.Number) / Progress.Total :
                                                        -float(ImGui::GetTime()),
                                       {-1, 0},
                                       "");
                Grid::EndGroup();
            }
            ImGui::TextWrapped("An export is running. Play and Export are unavailable.");
            ImGui::BeginDisabled(m_Cancelling);
            if (ImGui::Button(m_Cancelling ? "Cancelling..." : "Cancel"))
                Cancel();
            ImGui::EndDisabled();
            ImGui::SameLine();
            return ImGui::Button("Close") ? Action::Close : Action::None;
        }
        if (Result)
            return DrawResult();
        if (ImGui::IsWindowAppearing())
        {
            RefreshKey();
            CheckFiles(true);
        }
        const auto  problem   = Problem();
        auto        message   = Feedback(problem);
        const float available = ImGui::GetContentRegionAvail().x;
        const float gap       = ImGui::GetStyle().ItemSpacing.x;
        int         lines     = 1;
        float       used      = 0;
        auto        next      = [&](const char* name) {
            float width = ButtonWidth(name);
            bool  same  = used > 0 && used + gap + width <= available;
            if (used > 0 && !same)
                ++lines;
            used = same ? used + gap + width : width;
            return same;
        };
        next("Save Settings");
        bool        exportLine = next("Export"), reloadLine = next("Reload"), closeLine = next("Close");
        const float footer =
            lines * ImGui::GetFrameHeightWithSpacing() +
            (message.empty() ?
                 0 :
                 ImGui::CalcTextSize(message.c_str(), nullptr, false, ImGui::GetContentRegionAvail().x).y +
                     ImGui::GetStyle().ItemSpacing.y);
        if (available < EditorTheme::Px(340))
            ImGui::SetNextWindowContentSize({EditorTheme::Px(455), 0});
        if (ImGui::BeginChild("##ExportRows", {0, -footer}, 0, ImGuiWindowFlags_HorizontalScrollbar))
        {
            if (Grid::BeginGroup("Destination"))
            {
                Grid::Text("Platform", "Windows x64");
                if (Grid::Row("Folder"))
                {
                    ImGui::SetNextItemWidth(
                        std::fmax(1.f, ImGui::GetContentRegionAvail().x - ButtonWidth("Browse") - gap));
                    ImGui::InputText("##folder", &Folder);
                    ImGui::SameLine();
                    if (ImGui::Button("Browse"))
                    {
                        m_Picker.Start(root.parent_path(), "Game folder", "", Status, [this](const fs::path& folder) {
                            Folder = folder.u8string();
                        });
                    }
                }
                if (!m_FolderError.empty())
                    Message("Folder issue", m_FolderError);
                Grid::Text(
                    "Executable",
                    (root / fs::u8path(Folder) / fs::u8path(Settings.Name + ".exe")).lexically_normal().u8string());
                Grid::EndGroup();
            }
            if ((!m_Plugins.Errors.empty() || !m_Plugins.Warnings.empty()) && Grid::BeginGroup("Plugins"))
            {
                for (const auto& error : m_Plugins.Errors)
                    Message("Check", error);
                for (const auto& warning : m_Plugins.Warnings)
                    Message("Warning", warning, true);
                Grid::EndGroup();
            }
            if (Grid::BeginGroup("Game"))
            {
                Grid::InputText("Name", Settings.Name);
                Grid::InputText("Version", Settings.Version);
                try
                {
                    Settings.Validate();
                }
                catch (const std::exception& error)
                {
                    Message("Check", error.what());
                }
                auto choose = [&](bool icon) {
                    auto& path    = icon ? Settings.Icon : Settings.StartupScene;
                    auto  display = std::string(!path.empty()                ? path.generic_u8string() :
                                               icon                         ? "Default" :
                                               Project.StartupScene.empty() ? "None" :
                                                                              Project.StartupScene.generic_u8string());
                    ImGui::PushID(icon);
                    if (Grid::Row(icon ? "Icon" : "Start scene"))
                    {
                        Field(display, "Browse");
                        if (ImGui::Button("Browse"))
                        {
                            m_Picker.Start(icon ? root : root / Project.AssetDirectory,
                                           icon ? "Game icon" : "Start scene",
                                           icon ? ".ico" : ".kans",
                                           Status,
                                           [this, icon, root](const fs::path& chosen) {
                                               if (icon)
                                               {
                                                   m_Preview.clear();
                                                   m_RefusedIcon.clear();
                                                   m_Watched.clear();
                                               }
                                               auto relative = chosen.lexically_relative(root);
                                               if (relative.empty() || *relative.begin() == "..")
                                                   (icon ? m_RefusedIcon : Status) = "Choose a file inside the project";
                                               else
                                                   (icon ? Settings.Icon : Settings.StartupScene) = relative;
                                           });
                        }
                        if (!path.empty())
                        {
                            if (ImGui::Button(icon ? "Reset" : "Use default"))
                            {
                                path.clear();
                                if (icon)
                                {
                                    m_Preview.clear();
                                    m_RefusedIcon.clear();
                                }
                            }
                        }
                    }
                    ImGui::PopID();
                };
                choose(true);
                if (!m_RefusedIcon.empty())
                    Message("Icon issue", m_RefusedIcon);
                if (!m_IconError.empty())
                    Message("Icon issue", m_IconError);
                else if (!Settings.Icon.empty())
                    DrawIconPreview();
                choose(false);
                const char* modes[] = {"Windowed", "Fullscreen", "Windowed fullscreen"};
                if (Grid::Row("Resolution"))
                {
                    Field(std::to_string(Project.GameResolution.x) + " x " + std::to_string(Project.GameResolution.y),
                          "Project Settings");
                    if (ImGui::Button("Project Settings"))
                        action = Action::Settings;
                }
                Grid::Text("Window mode", modes[int(Project.WindowMode)]);

                if (Grid::Row("Background", "Keep running when the game window loses focus"))
                    ImGui::Checkbox("Run in background", &Settings.RunInBackground);
                if (Grid::Row("Always include") && ImGui::Button("Edit list"))
                    action = Action::Include;
                Grid::EndGroup();
            }
            DrawSplash();
            if (Grid::BeginGroup("Build"))
            {
                const char* configurations[] = {"Release", "Development"};
                int         config           = Settings.Development;
                if (Grid::Combo("Configuration", configurations, 2, config))
                {
                    Settings.Development = config != 0;
                    if (!Settings.Development)
                        Settings.Encrypt = true;
                }
                int         backend   = Settings.Scripts == ScriptBackend::NativeAot;
                const char* scripts[] = {"Bundled .NET", "NativeAOT"};
                if (Grid::Combo("Scripts", scripts, 2, backend))
                {
                    Settings.Scripts = backend ? ScriptBackend::NativeAot : ScriptBackend::CoreCLR;
                    Status.clear();
                    CheckTools();
                }
                if (Tools.empty())
                    Grid::Text("Tools", "Ready");
                else
                    Message("Tools", Tools);
                Grid::EndGroup();
            }
            if (Grid::BeginGroup("Protection"))
            {
                ImGui::BeginDisabled(!Settings.Development);
                if (Grid::Row("Encryption"))
                    ImGui::Checkbox("Encrypt package", &Settings.Encrypt);
                ImGui::EndDisabled();
                if (!m_KeyError.empty())
                    Message("Active key", m_KeyError);
                else
                    Grid::Text("Active key", Key.ID.empty() ? "Created on first encrypted export" : Key.ID);
                if (Grid::Row("Key"))
                {
                    ImGui::BeginGroup();
                    ImGui::BeginDisabled(!Key.Ready);
                    if (ImGui::Button("Back Up"))
                        AskKey(ExportProtection::Action::Backup);
                    ImGui::EndDisabled();
                    if (ImGui::GetContentRegionAvail().x >= ImGui::CalcTextSize("Back UpImportReplace").x +
                                                                6 * ImGui::GetStyle().FramePadding.x +
                                                                2 * ImGui::GetStyle().ItemSpacing.x)
                        ImGui::SameLine();
                    if (ImGui::Button("Import"))
                        AskKey(ExportProtection::Action::Import);
                    ImGui::SameLine();
                    if (ImGui::Button("Replace"))
                        AskKey(ExportProtection::Action::Replace);
                    ImGui::EndGroup();
                }
                Grid::EndGroup();
                ImGui::TextWrapped("Encryption stops ordinary unpacking. The game contains the key, so a determined "
                                   "person can still read the content.");
            }
        }
        ImGui::EndChild();
        DrawKeyPrompt();
        if (!message.empty())
        {
            const bool info = message == "Settings saved" || message == "Key backed up" || message == "Key replaced" ||
                              message == "Key imported" || message == "Export cancelled";
            ImGui::PushStyleColor(ImGuiCol_Text, info ? EditorTheme::Colors().Text : EditorTheme::Colors().Danger);
            ImGui::TextWrapped("%s", message.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::BeginDisabled(m_KeyAction != ExportProtection::Action::Inspect);
        if (ImGui::Button("Save Settings"))
            Save();
        if (exportLine)
            ImGui::SameLine();
        auto reason = Problem();
        ImGui::BeginDisabled(!reason.empty());
        if (ImGui::Button("Export"))
            action = Action::Export;
        ImGui::EndDisabled();
        if (!reason.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", reason.c_str());
        if (reloadLine)
            ImGui::SameLine();
        if (ImGui::Button("Reload"))
            Bind(fs::path(File));
        if (closeLine)
            ImGui::SameLine();
        if (ImGui::Button("Close"))
            action = Action::Close;
        ImGui::EndDisabled();
        return action;
    }
} // namespace Kans
#endif
