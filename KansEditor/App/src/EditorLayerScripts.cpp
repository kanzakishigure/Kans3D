#include <fstream>
#include "EditorLayer.h"
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif
#include <imgui.h>
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/ImGui/OffscreenSession.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "UI/EditorIcons.h"
#include "UI/Widgets.h"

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
        auto       file    = ScriptTools::EnsureProject(project, KansFileSystem::GetScriptAssemblyPath().parent_path());
        const auto example = project.parent_path() / "Rotator.cs";
        if (!std::filesystem::exists(example, ec))
            std::ofstream(example, std::ios::binary) << ExampleScript;
        if (!file)
        {
            Record(AssetError {AssetErrorCode::IoError, "Cannot write " + project.u8string()});
            return;
        }
        if (m_Preferences.Get().ScriptEditor == "VS Code")
            ConfigureDebugger(m_ProjectConfig.RootDirectory);
        CORE_INFO("Created script project {}", project.u8string());
        LoadProjectScripts();
        BuildScripts();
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
                // An automatic build needs the scan that observes the new file as its baseline.
                if (!m_Scripts.Enabled())
                    LoadProjectScripts();
                if (!m_Preferences.Get().AutoBuildScripts)
                    m_Scripts.Rebuild();
            }
            return error;
        };
        m_ContentBrowserPanel.CreateScript = [create](const auto& folder, const auto& name) {
            std::string qualified;
            return create(folder, name, qualified);
        };
        m_PropertiesPanel.ScriptClasses = [] { return ScriptEngine::GetEntityClasses(true); };
        m_PropertiesPanel.AddScript     = [this, selected](const auto& name) {
            ScriptTools::Attach(*m_ActiveScene, m_History, selected(), name, m_Play.IsActive());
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
                            if (!m_Play.IsActive())
                                m_History.Record(*m_ActiveScene);
                        }
                    }
                    else
                        ScriptTools::Attach(*m_ActiveScene, m_History, ids, qualified, m_Play.IsActive());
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
            ScriptTools::Attach(*m_ActiveScene, m_History, ids, source.Name, m_Play.IsActive());
            return;
        }
        CORE_WARN("No compiled script in {}", path.u8string());
    }

    void EditorLayer::BuildScripts()
    {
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

    void EditorLayer::PollScriptBuild()
    {
        m_Progress.Prune();
        m_ScriptBuildProgress.Poll(m_Progress);
        if (m_Scripts.Tick(m_Play.IsActive(), m_Preferences.Get().AutoBuildScripts))
            StartPlay();
        m_Panels.ScriptStatus = m_ScriptStatus = m_Scripts.Status();
    }

    void EditorLayer::LoadProjectScripts()
    {
        if (!ScriptEngine::IsInitialized())
            return;
        ScriptBuild::Result clear;
        clear.Success = true;
        m_Console.ReplaceDiagnostics(clear);
        const auto project     = ScriptProjectPath();
        const auto core        = KansFileSystem::GetScriptAssemblyPath().parent_path();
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
            return ScriptTools::LoadProject(ScriptProjectPath(), ScriptAssemblyPath(), m_Play.IsActive(), m_ScriptSources);
        };
        hooks.Report = [this](const auto& result) {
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
                       OffscreenSession::Current != nullptr);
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
