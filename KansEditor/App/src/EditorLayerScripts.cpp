#include <fstream>
#include "EditorLayer.h"
#include "KansEditorCore/Scene/SceneOperations.h"
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif
#include <imgui.h>
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/ImGui/OffscreenSession.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Widgets/Widgets.h"

namespace Kans
{
    namespace
    {
        constexpr const char* ScriptAssemblyName = "GameScripts";

        void ConfigureDebugger(const std::filesystem::path& root)
        {
            for (const auto& error : ScriptTools::ConfigureCode(root))
                CORE_WARN("{}", error);
        }

        constexpr const char* ExampleScript = R"(using Kans;

namespace Game
{
    // Attach with a Script component whose class is "Game.Rotator".
    public class Rotator : Script
    {
        public float Speed = 1.0f;

        protected override void Start() { }

        protected override void Update()
        {
            Transform.Rotate(new Vector3(0, Speed * Time.DeltaTime, 0));
        }
    }
}
)";
    } // namespace

    std::filesystem::path EditorLayer::ScriptProjectPath() const
    {
        std::error_code ec;
        const auto      root =
            m_AssetImports ? m_AssetImports->GetConfig().RootDirectory : std::filesystem::current_path(ec);
        return root / "Scripts" / (std::string(ScriptAssemblyName) + ".csproj");
    }

    std::filesystem::path EditorLayer::ScriptAssemblyPath() const
    {
        // SDK default output for a project without a runtime identifier.
        return ScriptProjectPath().parent_path() / "bin" / "Debug" / "net10.0" /
               (std::string(ScriptAssemblyName) + ".dll");
    }

    void EditorLayer::CreateScriptProject()
    {
        if (OffscreenSession::Current)
            return;
        const auto      project = ScriptProjectPath();
        std::error_code ec;
        if (std::filesystem::exists(project, ec))
            return;
        if (const auto error = ScriptTools::CreateProject(project,
                                                          KansFileSystem::GetScriptAssemblyPath().parent_path(),
                                                          KansFileSystem::GetAssetFolder(),
                                                          "Rotator.cs",
                                                          ExampleScript);
            !error.empty())
        {
            Record(AssetError {AssetErrorCode::IoError, error});
            return;
        }
        if (m_Preferences.Get().ScriptEditor == "VS Code")
            ConfigureDebugger(m_ProjectConfig.RootDirectory);
        CORE_INFO("Created script project {}", project.u8string());
        LoadProjectScripts();
        BuildScripts();
    }

    void EditorLayer::OpenProjectScripts()
    {
        const auto      project = ScriptProjectPath();
        std::error_code ec;
        const bool      sources = ScriptTools::HasSourceFiles(project, KansFileSystem::GetAssetFolder());
        if (sources && !ScriptEngine::IsInitialized())
        {
            const auto error = "C# scripting is unavailable. " + ScriptEngine::GetLastError();
            CORE_ERROR("{}", error);
            if (m_Startup.Running())
            {
                if (!m_StartupDiagnostic.empty())
                    m_StartupDiagnostic += "\n";
                m_StartupDiagnostic += error;
            }
        }
        else if (sources && !std::filesystem::exists(project, ec))
        {
            CORE_INFO("This project has C# files but no script project. Creating it and compiling the scripts.");
            CreateScriptProject();
            return;
        }
        LoadProjectScripts();
    }

    void EditorLayer::ScriptCreated()
    {
#ifdef _WIN32
        if (m_Export.Busy())
        {
            m_DeferredScriptProject = m_ProjectFile;
            return;
        }
#endif
        // An automatic build needs the scan that observes the new file as its baseline.
        if (!m_Scripts.Enabled())
            LoadProjectScripts();
        if (!m_Preferences.Get().AutoBuildScripts)
            m_Scripts.Rebuild();
    }
    void EditorLayer::BindScriptActions()
    {
        m_ScriptSources.clear();
        auto selected = [this] {
            std::vector<UUID> ids;
            for (auto entity : m_HierarchyPanel.GetSelection())
                ids.push_back(entity.GetUUID());
            return ids;
        };
        auto create = [this](const auto& folder, const std::string& name, std::string& qualified) -> std::string {
            if (OffscreenSession::Current || !ScriptEngine::IsInitialized())
                return "Scripting unavailable";
            auto names = ScriptEngine::GetEntityClasses(true);
            for (auto& source : m_ScriptSources)
                names.push_back(source.Name);
            auto error = ScriptTools::Create(ScriptProjectPath(),
                                             KansFileSystem::GetScriptAssemblyPath().parent_path(),
                                             KansFileSystem::GetAssetFolder(),
                                             folder,
                                             name,
                                             names,
                                             qualified);
            if (error.empty())
            {
                if (m_Preferences.Get().ScriptEditor == "VS Code")
                    ConfigureDebugger(m_ProjectConfig.RootDirectory);
                m_ContentBrowserPanel.Refresh();
                ScriptCreated();
            }
            return error;
        };
        m_CreateScriptFile = [create](const auto& folder, const auto& name) {
            std::string qualified;
            return create(folder, name, qualified);
        };
        m_PropertiesPanel.ScriptClasses = [] { return ScriptEngine::GetEntityClasses(true); };
        m_PropertiesPanel.AddScript     = [this, selected](const auto& name) {
            ScriptTools::Attach(*m_ActiveScene, m_History, selected(), name, PlayingHere());
        };
        m_PropertiesPanel.NewScript = [this, selected, create](const auto& name, uint64_t slot) {
            std::string qualified;
            auto        error = create(KansFileSystem::GetAssetFolder(), name, qualified);
            if (error.empty())
            {
                std::weak_ptr<Scene> owner = m_ActiveScene;
                m_Scripts.AfterLoad([this, owner, ids = selected(), qualified, slot] {
                    if (!m_ActiveScene || owner.lock() != m_ActiveScene)
                    {
                        CORE_WARN("Dropped pending {} attachment after scene change", qualified);
                        return true;
                    }
                    auto classes = ScriptEngine::GetEntityClasses(true);
                    if (std::find(classes.begin(), classes.end(), qualified) == classes.end())
                        return false;
                    if (slot && !ids.empty())
                    {
                        auto entity = m_ActiveScene->GetEntityByUUID(ids.back());
                        if (entity && entity.HasComponent<ScriptComponent>())
                        {
                            entity.PatchComponent<ScriptComponent>([&](auto& scripts) {
                                for (auto& entry : scripts.Entries)
                                    if (entry.InstanceID == slot)
                                        ScriptTools::ChangeClass(entry, qualified);
                            });
                            if (!PlayingHere())
                                m_History.Record(*m_ActiveScene);
                        }
                    }
                    else
                        ScriptTools::Attach(*m_ActiveScene, m_History, ids, qualified, PlayingHere());
                    return true;
                });
            }
            return error;
        };
        m_PropertiesPanel.EditScript = [this](const auto& name) {
            if (const auto* source = ScriptTools::FindSource(m_ScriptSources, name))
                return OpenScript(source->File, source->Line);
            CORE_WARN("No source for {}. Rebuild scripts to update the source index.", name);
        };
        m_PropertiesPanel.DropScript = [this](const auto& path) { DropScript(path, {}, true); };
    }

    void EditorLayer::DropScript(const std::filesystem::path& path, Entity target, bool inspector)
    {
        std::vector<UUID> selection;
        if (inspector)
            for (auto entity : m_HierarchyPanel.GetSelection())
                selection.push_back(entity.GetUUID());
        auto ids = ScriptTools::DropTargets(target, selection, inspector);
        if (ids.empty())
            return;
        auto classes = ScriptEngine::GetEntityClasses(true);
        for (auto& source : m_ScriptSources)
        {
            std::error_code ec;
            if (!std::filesystem::equivalent(path, source.File, ec) ||
                std::find(classes.begin(), classes.end(), source.Name) == classes.end())
                continue;
            ScriptTools::Attach(*m_ActiveScene, m_History, ids, source.Name, PlayingHere());
            return;
        }
        CORE_WARN("No compiled script in {}", path.u8string());
    }

    void EditorLayer::BuildScripts()
    {
#ifdef _WIN32
        if (m_Export.Busy())
        {
            m_SceneFileError = "Finish or cancel the game export first";
            return;
        }
#endif
        if (m_TestStep)
        {
            m_SceneFileError = "Finish or cancel tests before building";
            return;
        }
        if (!OffscreenSession::Current && !m_Scripts.Enabled())
            LoadProjectScripts();
        m_Scripts.Rebuild();
    }

    void EditorLayer::OpenScript(const std::filesystem::path& file, int line, int column)
    {
        const auto& p = m_Preferences.Get();
        if (OffscreenSession::Current)
            return;
        if (p.ScriptEditor == "VS Code")
            ConfigureDebugger(m_ProjectConfig.RootDirectory);
        else if (!m_AttachHint && (p.ScriptEditor == "Visual Studio" || p.ScriptEditor == "Rider"))
        {
            CORE_INFO(
                "In {}, choose Attach to Process and select KansEditor. Copy the process ID from the Script menu.",
                p.ScriptEditor);
            m_AttachHint = true;
        }
        if (!ScriptSession::Launch(p.ScriptEditor,
                                   p.ScriptCommand,
                                   file,
                                   line,
                                   column,
                                   m_ProjectConfig.RootDirectory,
                                   ScriptBuild::LaunchEditor))
        {
            auto command = ScriptSession::Command(
                p.ScriptEditor, p.ScriptCommand, file, line, column, m_ProjectConfig.RootDirectory);
            CORE_ERROR("Cannot start {} ({}). Check installation and Editor Preferences > General > Script editor.",
                       p.ScriptEditor,
                       command.empty() ? "missing command" : command.front());
            m_Panels.ShowDrawer(PanelID::Console);
            OpenEditorPreferences(EditorPreferencesPanel::Page::General);
        }
    }

    void EditorLayer::FinishTests(std::string error)
    {
        m_TestStep = {};
        m_TestError = std::move(error);
        if (m_TestError.empty() && !m_TestReport.empty())
        {
            auto report = EditorLink::Json::parse(m_TestReport);
            for (auto& updated : m_TestProgress.at("tests"))
                for (auto& row : report.at("tests"))
                    if (updated.at("name") == row.at("name"))
                        row = updated;
            m_TestReport = report.dump();
        }
        if (auto pending = m_TestClient.lock())
        {
            if (m_TestError.empty())
                (*pending)["report"] = m_TestProgress;
            else
                (*pending)["failure"] = m_TestError;
        }
        m_TestClient.reset();
        m_RemoteTest = false;
        m_TestProgress = nullptr;
    }

    void EditorLayer::TickTests()
    {
        if (!m_TestStep)
            return;
        if (m_RemoteTest && m_TestClient.expired())
            return FinishTests("Client disconnected");
        auto deadline = EditorLink::Clock::now() + std::chrono::milliseconds(4);
        try
        {
            do
            {
                if (m_TestStep(m_TestProgress))
                    return FinishTests({});
            } while (EditorLink::Clock::now() < deadline);
        }
        catch (const std::exception& error)
        {
            FinishTests(error.what());
        }
    }

    void EditorLayer::PollScriptBuild()
    {
        if (m_TestStep) return;
        m_Progress.Prune();
        m_ScriptBuildProgress.Poll(m_Progress);
#ifdef _WIN32
        if (m_Export.Busy())
            return;
        if (!m_DeferredScriptProject.empty())
        {
            bool same = m_DeferredScriptProject == m_ProjectFile;
            m_DeferredScriptProject.clear();
            if (same)
                ScriptCreated();
        }
#endif
        if (m_Scripts.Tick(m_Play.IsActive(), m_Preferences.Get().AutoBuildScripts))
            StartPlay();
        m_Panels.ScriptStatus = m_ScriptStatus = m_Scripts.Status();
    }

    void EditorLayer::LoadProjectScripts(bool explicitBuild)
    {
        if (!ScriptEngine::IsInitialized())
            return;
        m_ToolReloaded = false;
        m_TestReport.clear();
        m_TestError.clear();
        ScriptBuild::Result clear;
        clear.Success = true;
        m_Console.ReplaceDiagnostics(clear);
        const auto project     = ScriptProjectPath();
        const auto core        = KansFileSystem::GetScriptAssemblyPath().parent_path();
        std::error_code missing;
        if (!OffscreenSession::Current && std::filesystem::exists(project, missing) &&
            !(m_AssetImports && m_AssetImports->IsReadOnly(project)))
        {
            std::vector<std::string> changed;
            const auto               reason = ScriptTools::PointToEngine(project, core, &changed);
            std::string              files;
            for (const auto& file : changed)
                files += (files.empty() ? "" : ", ") + file;
            if (!files.empty())
                CORE_INFO("Script project: wrote {}. The folder of this editor is in Directory.Build.props, which is not "
                          "for version control; the project file is the same on every computer.",
                          files);
            if (!reason.empty())
                CORE_WARN("{}", reason);
        }
        m_Panels.ScriptConsole = PanelID::Console;
        m_Console.OpenSource   = [this](const auto& d) { OpenScript(d.File, d.Line, d.Column); };
        ScriptSession::Hooks hooks;
        hooks.Build = [this, project, core](auto& cancel) {
            m_ScriptBuildProgress.Begin(m_Progress);
            return std::async(std::launch::async, [this, project, core, &cancel] {
                return ScriptBuild::Build(
                    project,
                    ScriptBuild::Config::Debug,
                    core,
                    [this](std::string_view line) { m_ScriptBuildProgress.OutputLine(line); },
                    &cancel);
            });
        };
        hooks.Load = [this]() -> std::string {
            auto reason = ScriptTools::LoadProject(ScriptProjectPath(), ScriptAssemblyPath(), m_Play.IsActive(), m_ScriptSources);
            m_TestReport.clear();
            m_TestError.clear();
            m_ToolReloaded = reason.empty();
            return reason;
        };
        hooks.Report = [this](const auto& result) {
            if (!result.Success)
                m_ToolReloaded = false;
            m_ToolBuild = result;
            m_ScriptBuildProgress.Finish(m_Progress, result);
            m_Console.ReplaceDiagnostics(result);
            if (!result.Success && m_Scripts.WaitingForPlay())
                m_Panels.ShowDrawer(PanelID::Console);
        };
        hooks.AssetGeneration = [this] { return m_ContentBrowserPanel.GetAssetListingGeneration(); };
        hooks.Dropped         = [](size_t count) {
            CORE_WARN("Project closed. Dropped {} pending script attachments.", count);
        };
        hooks.Paused = [] {
            // Crossing into CoreCLR waits at the runtime suspension barrier during a managed break.
            const auto before = std::chrono::steady_clock::now();
            (void)ScriptEngine::GetEntityClasses();
            return std::chrono::steady_clock::now() - before > std::chrono::milliseconds(250);
        };
        m_Scripts.Open({project,
                        ScriptAssemblyPath(),
                        core,
                        m_ProjectConfig.RootDirectory / m_ProjectConfig.CacheDirectory / "Editor/ScriptInputs",
                        KansFileSystem::GetAssetFolder()},
                       std::move(hooks),
                       m_Preferences.Get().AutoBuildScripts,
                       !explicitBuild && OffscreenSession::Current != nullptr);
    }

    void EditorLayer::DrawProjectTests()
    {
        using Json = SceneOperations::Json;
        if (m_TestStep)
        {
            if (m_TestProgress.is_object())
                ImGui::Text("%s   Frame %d   Completed %d", m_TestProgress.value("name", "").c_str(),
                            m_TestProgress.value("frame", 0), m_TestProgress.value("completed", 0));
            if (ImGui::Button("Cancel"))
                FinishTests("Tests cancelled");
            return;
        }
        if (!m_Scripts.Enabled())
        {
            ImGui::TextDisabled("No script project");
            return;
        }
        if (!m_ToolReloaded)
        {
            ImGui::TextDisabled("Build scripts to list tests");
            return;
        }
#ifdef _WIN32
        if (m_Export.Busy())
        {
            ImGui::TextDisabled("Finish or cancel the game export first");
            return;
        }
#endif
        if (!m_ActiveScene || m_Play.IsActive() || m_Scripts.Building())
        {
            ImGui::TextDisabled("Stop Play and finish building to run tests");
            return;
        }

        try
        {
            if (m_TestReport.empty() && m_TestError.empty())
                m_TestReport = SceneOperations::RunTests(*LevelScene(), m_ProjectConfig.RootDirectory,
                                                         m_ScenePath, {{"list", true}}).dump();
            if (ImGui::Button("Run all"))
            {
                m_TestStep = SceneOperations::BeginTests(*LevelScene(), m_ProjectConfig.RootDirectory, m_ScenePath, Json::object());
                m_TestError.clear();
            }

            if (!m_TestReport.empty())
            {
                auto report = Json::parse(m_TestReport);
                std::string selected;
                if (report["tests"].empty())
                    ImGui::TextDisabled("No tests");
                if (ImGui::BeginTable("Tests", 2, ImGuiTableFlags_Resizable))
                {
                    for (auto& row : report["tests"])
                    {
                        auto label = row.value("name", "");
                        ImGui::PushID(label.c_str());
                        ImGui::TableNextColumn();
                        if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick) &&
                            ImGui::IsMouseDoubleClicked(0) && !row.value("file", "").empty())
                            OpenScript(std::filesystem::u8path(row.value("file", "")), row.value("line", 1));
                        ImGui::TableNextColumn();
                        if (ImGui::SmallButton("Run"))
                            selected = label;
                        ImGui::SameLine();
                        ImGui::TextUnformatted(row.value("result", "").c_str());
                        if (row.contains("message"))
                            ImGui::TextWrapped("%s", row.value("message", "").c_str());
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
                if (!selected.empty())
                {
                    m_TestStep = SceneOperations::BeginTests(*LevelScene(), m_ProjectConfig.RootDirectory,
                                                             m_ScenePath, {{"filter", selected}, {"exact", true}});
                    m_TestError.clear();
                }
                if (report.value("truncated", false))
                    ImGui::TextDisabled("Results limited");
            }
        }
        catch (const std::exception& error)
        {
            m_TestError = error.what();
        }
        if (!m_TestError.empty())
            ImGui::TextWrapped("%s", m_TestError.c_str());
    }

    void EditorLayer::DrawScriptsMenuItem(const EditorMenus::Entry& entry)
    {
        std::error_code ec;
        const bool      available = ScriptEngine::IsInitialized();
        const bool      exists    = std::filesystem::exists(ScriptProjectPath(), ec);
        const bool      building  = m_Scripts.Building();
        switch (entry.Id)
        {
            case EditorMenus::Item::CreateScriptProject:
                if (EditorMenus::DrawItem(entry, false, available && !exists))
                    CreateScriptProject();
                break;
            case EditorMenus::Item::OpenScriptProject:
                if (EditorMenus::DrawItem(entry, false, exists))
                    OpenScript(ScriptProjectPath(), 0, 0);
                break;
            case EditorMenus::Item::CopyEditorPID:
                if (EditorMenus::DrawItem(entry))
                {
#ifdef _WIN32
                    auto pid = _getpid();
#else
                    auto pid = getpid();
#endif
                    ImGui::SetClipboardText(std::to_string(pid).c_str());
                }
                break;
            case EditorMenus::Item::BuildScripts:
                if (EditorMenus::DrawItem(entry, false, available && exists && !building))
                    BuildScripts();
                break;
            case EditorMenus::Item::ScriptStatus:
                ImGui::Separator();
                if (!available)
                    ImGui::TextDisabled("C# scripting unavailable: %s", ScriptEngine::GetLastError().c_str());
                else if (!m_ScriptStatus.empty())
                    ImGui::TextDisabled("%s", m_ScriptStatus.c_str());
                else
                    ImGui::TextDisabled("%s", ScriptProjectPath().u8string().c_str());
                break;
            default:
                break;
        }
    }
} // namespace Kans
