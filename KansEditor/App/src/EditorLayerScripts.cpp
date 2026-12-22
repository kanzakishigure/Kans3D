#include "EditorLayer.h"
#include <fstream>
#include "Kans3D/ImGui/OffscreenSession.h"
#include <imgui.h>
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "UI/EditorIcons.h"
#include "UI/Widgets.h"

namespace Kans
{
    namespace
    {
        constexpr const char* ScriptAssemblyName = "GameScripts";

        // References the engine API and its class-registry generator next to this editor build.
        // KansScriptCoreDir can be overridden on the command line (dotnet build -p:KansScriptCoreDir=...).
        std::string ProjectFile(const std::filesystem::path& engineScripts)
        {
            const auto dir = engineScripts.generic_u8string();
            return "<Project Sdk=\"Microsoft.NET.Sdk\">\n"
                   "  <PropertyGroup>\n"
                   "    <TargetFramework>net10.0</TargetFramework>\n"
                   "    <Nullable>enable</Nullable>\n"
                   "    <IsAotCompatible>true</IsAotCompatible>\n"
                   "    <AssemblyName>" +
                   std::string(ScriptAssemblyName) +
                   "</AssemblyName>\n"
                   "    <KansScriptCoreDir Condition=\"'$(KansScriptCoreDir)' == ''\">" +
                   dir +
                   "</KansScriptCoreDir>\n"
                   "  </PropertyGroup>\n"
                   "  <ItemGroup>\n"
                   "    <Reference Include=\"ScriptCore\">\n"
                   "      <HintPath>$(KansScriptCoreDir)/ScriptCore.dll</HintPath>\n"
                   "      <Private>false</Private>\n"
                   "    </Reference>\n"
                   "    <Analyzer Include=\"$(KansScriptCoreDir)/KansScriptCore.Generators.dll\" />\n"
                   "  </ItemGroup>\n"
                   "</Project>\n";
        }

        constexpr const char* ExampleScript = R"(using Kans;

namespace Game
{
    // Attach with a Script component whose class is "Game.Rotator".
    public class Rotator : Script
    {
        public float Speed = 1.0f;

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
        const auto      root = m_AssetImports ? m_AssetImports->GetConfig().RootDirectory : std::filesystem::current_path(ec);
        return root / "Scripts" / (std::string(ScriptAssemblyName) + ".csproj");
    }

    std::filesystem::path EditorLayer::ScriptAssemblyPath() const
    {
        // SDK default output for a project without a runtime identifier.
        return ScriptProjectPath().parent_path() / "bin" / "Debug" / "net10.0" / (std::string(ScriptAssemblyName) + ".dll");
    }

    void EditorLayer::CreateScriptProject()
    {
        if (OffscreenSession::Current)
            return;
        const auto      project = ScriptProjectPath();
        std::error_code ec;
        if (std::filesystem::exists(project, ec))
            return;
        std::filesystem::create_directories(project.parent_path(), ec);
        std::ofstream file(project, std::ios::binary);
        file << ProjectFile(KansFileSystem::GetScriptAssemblyPath().parent_path());
        file.close();
        const auto example = project.parent_path() / "Rotator.cs";
        if (!std::filesystem::exists(example, ec))
            std::ofstream(example, std::ios::binary) << ExampleScript;
        if (!file)
        {
            Record(AssetError {AssetErrorCode::IoError, "Cannot write " + project.u8string()});
            return;
        }
        CORE_INFO("Created script project {}", project.u8string());
        LoadProjectScripts();
        BuildScripts();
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
        if (!ScriptBuild::LaunchEditor(ScriptSession::Command(
                p.ScriptEditor, p.ScriptCommand, file, line, column, m_ProjectConfig.RootDirectory)))
        {
            CORE_ERROR("Cannot start {}. Check Editor Preferences > General > Script editor.", p.ScriptEditor);
            m_Panels.ShowDrawer(PanelID::Console);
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
            if (ScriptEngine::LoadAppAssembly(ScriptAssemblyPath()))
                return {};
            return "Script load failed: " + ScriptEngine::GetLastError();
        };
        hooks.Report = [this](const auto& result) {
            m_ScriptBuildProgress.Finish(m_Progress, result);
            m_Console.ReplaceDiagnostics(result);
            if (!result.Success && m_Scripts.WaitingForPlay())
                m_Panels.ShowDrawer(PanelID::Console);
        };
        m_Scripts.Open({project,
                        ScriptAssemblyPath(),
                        core,
                        m_ProjectConfig.RootDirectory / m_ProjectConfig.CacheDirectory / "Editor/ScriptInputs"},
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
