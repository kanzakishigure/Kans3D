#include "PluginsPanel.h"
#include <imgui.h>
#include "Kans3D/ImGui/EditorTheme.h"
#include "KansEditorCore/Launcher/EditorProcess.h"
#include "UI/Fields/PropertyGrid.h"
#include "UI/Widgets/EditorIcons.h"
namespace Kans
{
    PluginsPanel::~PluginsPanel() { Stop(); }

    void PluginsPanel::Stop()
    {
        if (m_Work.valid())
        {
            m_Cancel->Cancel();
            m_Work.wait();
            m_Work = {};
        }
    }

    void PluginsPanel::Start(std::vector<DiscoveredPlugin> plugins, bool generate)
    {
        if (m_Work.valid() || plugins.empty())
            return;
        m_Status.clear();
        m_Pending.clear();
        m_Output.clear();
        m_Cancelled = false;
        m_DebugReady = false;
        m_Cancel    = std::make_shared<ScriptBuild::Cancellation>();
        m_Solution  = generate ? plugins.front().Directory : std::filesystem::path {};
        m_Work =
            std::async(std::launch::async,
                       [this, tools = m_Info.Tools, project = m_Settings.File(), plugins = std::move(plugins), generate] {
                           return PluginBuild::Run(
                               tools,
                               project,
                               plugins,
                               generate,
                               [this](std::string_view line) {
                                   std::lock_guard<std::mutex> guard(m_Lock);
                                   m_Pending.append(line).push_back('\n');
                               },
                               *m_Cancel);
                       });
    }

    void PluginsPanel::Poll()
    {
        if (!m_Work.valid())
            return;
        const bool done = m_Work.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        {
            std::lock_guard<std::mutex> guard(m_Lock);
            m_Output += m_Pending;
            m_Pending.clear();
        }
        if (!done)
            return;
        auto result = m_Work.get();
        m_Refresh   = 0;
        if (m_Cancelled)
            m_Status = "Cancelled.";
        else
        {
            if (Report)
                Report(result);
            if (!result.Success)
            {
                const auto summary = result.Output.rfind("Failed plugins: ");
                m_Status = summary == result.Output.npos ? "Build failed. See the Console for details." :
                                                          result.Output.substr(summary);
            }
            else if (!m_Solution.empty())
            {
                DiscoveredPlugin plugin;
                plugin.Directory    = m_Solution;
                const auto solution = PluginBuild::Solution(plugin);
                m_Status            = "Solution generated in " + solution.u8string();
                if (!m_Info.IDE.empty() &&
                    !ScriptBuild::LaunchEditor({m_Info.IDE.u8string(), solution.u8string()}))
                    m_Status = "Could not start Visual Studio.";
                else
                    m_DebugReady = true;
            }
            else
                m_Status = "Build succeeded.";
        }
    }

    void PluginsPanel::OpenSource(const ScriptBuild::Diagnostic& diagnostic)
    {
        const auto ide = m_Info.IDE;
        if (!ide.empty() && ScriptBuild::LaunchEditor({ide.u8string(),
                                                       "/Edit",
                                                       diagnostic.File.u8string(),
                                                       "/Command",
                                                       "Edit.Goto " + std::to_string(diagnostic.Line)}))
            return;
        if (!ScriptBuild::LaunchEditor({"code",
                                        "--goto",
                                        diagnostic.File.u8string() + ":" + std::to_string(diagnostic.Line) + ":" +
                                            std::to_string(diagnostic.Column)}))
            m_Status = "Install Visual Studio 2026 or VS Code to open this file.";
    }

    void PluginsPanel::DrawOutput()
    {
        if (m_Work.valid() && ImGui::Button("Cancel build"))
        {
            m_Cancelled = true;
            m_Cancel->Cancel();
        }
        if (!m_Output.empty() && ImGui::CollapsingHeader("Build output", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::BeginChild(
                "Output", {0, EditorTheme::Px(145)}, ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
            const bool follow = ImGui::GetScrollY() >= ImGui::GetScrollMaxY();
            ImGui::TextUnformatted(m_Output.c_str());
            if (follow)
                ImGui::SetScrollHereY(1);
            ImGui::EndChild();
        }
    }

    void PluginsPanel::Bind(const std::filesystem::path& file, const PluginHost* host)
    {
        Stop();
        m_DebugReady = false;
        m_Status.clear();
        m_Output.clear();
        if (auto error = m_Settings.Load(file))
            m_Status = error->Message;
        m_Scan = {};
        m_Current = {};
        m_Session.Capture(m_Settings.Get(), host);
        m_Refresh = 0;
    }
    void PluginsPanel::DrawTools()
    {
        if (!m_Checked && !m_Detect.valid())
            m_Detect = std::async(std::launch::async, [] {
                ToolInfo info;
                info.Tools = PluginBuild::Detect(EngineInstallation());
                info.Missing = info.Tools.Check();
                info.Problem = info.Tools.Problem();
                info.IDE = info.Tools.IDE();
                if (info.Missing == PluginBuild::Missing::SDK && !info.Tools.Source)
                    info.Hub = info.Tools.HubCommand();
                else if (info.Missing != PluginBuild::Missing::None)
                    info.Installer = info.Tools.Installer();
                return info;
            });
        if (m_Detect.valid())
        {
            if (m_Detect.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            {
                ImGui::TextDisabled("Checking C++ tools...");
                return;
            }
            m_Info    = m_Detect.get();
            m_Checked = true;
        }
        if (m_Info.Problem.empty())
            return;
        const auto missing = m_Info.Missing;
        ImGui::TextWrapped("%s", m_Info.Problem.c_str());
        if (missing == PluginBuild::Missing::SDK && !m_Info.Tools.Source)
        {
            const auto& hub = m_Info.Hub;
            if (!hub.empty() && ImGui::Button("Manage components in Kans Hub") &&
                !ScriptBuild::LaunchEditor(hub))
                m_Status = "Cannot open Kans Hub.";
        }
        else if (missing == PluginBuild::Missing::Compiler || missing == PluginBuild::Missing::WindowsSDK ||
                 missing == PluginBuild::Missing::CMake)
        {
            const auto& installer = m_Info.Installer;
            if (installer.empty())
            {
                if (missing == PluginBuild::Missing::CMake)
                    ImGui::TextLinkOpenURL("Download CMake", "https://cmake.org/download/");
                else
                    ImGui::TextLinkOpenURL("Get Visual Studio or Build Tools",
                                           "https://visualstudio.microsoft.com/downloads/");
            }
            else if (ImGui::Button("Visual Studio Installer") && !ScriptBuild::LaunchEditor({installer.u8string()}))
                m_Status = "Cannot open Visual Studio Installer.";
        }
    }

    void PluginsPanel::DrawNewPlugin()
    {
        if (ImGui::Button("New Plugin..."))
        {
            m_New = {};
            ImGui::OpenPopup("New C++ Plugin");
        }
        ImGui::SetNextWindowSize({EditorTheme::Px(470), 0}, ImGuiCond_Appearing);
        if (!ImGui::BeginPopupModal("New C++ Plugin", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            return;
        static const char* templates[] = {"Empty module", "Component", "Render feature", "Editor panel"};
        if (PropertyGrid::Begin("NewPlugin"))
        {
            PropertyGrid::InputText("Name", m_New.Name);
            PropertyGrid::InputText("Description", m_New.Description);
            PropertyGrid::InputText("Author", m_New.Author);
            int index = static_cast<int>(m_New.Template);
            if (PropertyGrid::Combo("Start from", templates, 4, index))
                m_New.Template = static_cast<PluginTemplate>(index);
            PropertyGrid::End();
        }
        const auto problem = m_Settings.ValidateName(m_New.Name);
        if (problem.empty())
            ImGui::TextDisabled("Plugins/%s", m_New.Name.c_str());
        else
            ImGui::TextWrapped("%s", problem.c_str());
        ImGui::BeginDisabled(!problem.empty());
        if (ImGui::Button("Create Plugin"))
        {
            m_Status  = m_Settings.Create(m_New);
            m_Refresh = 0;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel"))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    namespace
    {
        void NextButton(const char* label)
        {
            const auto& style = ImGui::GetStyle();
            if (ImGui::GetItemRectMax().x + style.ItemSpacing.x + ImGui::CalcTextSize(label).x +
                    style.FramePadding.x * 2 <=
                ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x)
                ImGui::SameLine();
        }

        void Names(const char* label, const std::vector<std::string>& names)
        {
            std::string list;
            for (const auto& name : names)
                list += (list.empty() ? "" : ", ") + name;
            if (!list.empty())
                PropertyGrid::Text(label, list);
        }
    } // namespace

    void PluginsPanel::DrawCard(const DiscoveredPlugin& plugin, const PluginStatus& status, bool available)
    {
        const auto&               manifest = plugin.Manifest;
        const auto&               name     = manifest.Name;
        const auto&               title    = manifest.FriendlyName.empty() ? name : manifest.FriendlyName;
        const auto                found    = m_Session.Reports.find(name);
        const auto*               report   = found == m_Session.Reports.end() ? nullptr : &found->second;
        PropertyGrid::CardOptions options;
        options.Note = manifest.Version.c_str();
        if (PropertyGrid::BeginCard(name.c_str(), ICON_FA_CUBES, title.c_str(), options))
        {
            if (PropertyGrid::BeginGroup("Details"))
            {
                bool enabled = m_Settings.Requested(name);
                if (PropertyGrid::Checkbox("Enabled", enabled))
                    m_Toggle = {{name, enabled}};
                const auto& palette = EditorTheme::Colors();
                if (PropertyGrid::Row("Status"))
                {
                    const auto color = status.State == "Loaded"   ? palette.Success :
                                       status.State == "Disabled" ? palette.TextDim :
                                       status.State == "Refused"  ? palette.Danger :
                                                                    palette.Warning;
                    ImGui::PushStyleColor(ImGuiCol_Text, color);
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextWrapped("%s", status.State.c_str());
                    ImGui::PopStyleColor();
                }
                if (!status.Reason.empty())
                    PropertyGrid::Text("Reason", status.Reason);
                if (title != name)
                    PropertyGrid::Text("Name", name);
                if (!manifest.Description.empty())
                    PropertyGrid::Text("Description", manifest.Description);
                if (!manifest.Author.empty())
                    PropertyGrid::Text("Author", manifest.Author);
                PropertyGrid::Text("Type", manifest.Type == PluginType::Editor ? "Editor" : "Runtime");
                Names("Modules", manifest.Modules);
                if (report)
                {
                    Names("Compiled in", report->Compiled);
                    Names("Components", report->Components);
                    Names("Render features", report->Features);
                    Names("Importers", report->Importers);
                    Names("Panels", report->Panels);
                }
                for (const auto& [dependency, range] : manifest.Dependencies)
                    PropertyGrid::Text(dependency.c_str(), range);
                PropertyGrid::EndGroup();
            }
            if (auto source = m_Current.Sources.find(name); source != m_Current.Sources.end())
            {
                ImGui::BeginDisabled(!available);
                if (ImGui::Button("Build"))
                    Start({source->second}, false);
                const auto* open = m_Info.IDE.empty() ? "Generate solution" : "Open in Visual Studio";
                NextButton(open);
                if (ImGui::Button(open))
                    Start({source->second}, true);
                ImGui::EndDisabled();
                NextButton("Show folder");
            }
            if (ImGui::Button("Show folder"))
                m_Status = EditorProcess::OpenInFileManager(plugin.Directory).value_or("");
        }
        PropertyGrid::EndCard();
    }

    void PluginsPanel::Draw()
    {
        DrawNewPlugin();
        NextButton("Refresh");
        if (ImGui::Button("Refresh"))
        {
            if (auto error = m_Settings.Load(m_Settings.File()))
                m_Status = error->Message;
            m_Checked = false;
            m_Refresh = 0;
        }
        const auto& plugins = m_Settings.Get().Plugins;
        if (m_Scan.valid() && m_Scan.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            auto scan = m_Scan.get();
            if (m_Refresh != 0)
                m_Current = std::move(scan);
        }
        if (!m_Scan.valid() && ImGui::GetTime() >= m_Refresh)
        {
            m_Scan = std::async(std::launch::async, [plugins, session = m_Session] {
                Scan scan;
                for (const auto& [name, plugin] : plugins)
                {
                    scan.States[name] = session.Inspect(plugin);
                    auto source = session.Buildable(plugin);
                    if (PluginBuild::HasSource(source))
                        scan.Sources.emplace(name, std::move(source));
                }
                return scan;
            });
            m_Refresh = ImGui::GetTime() + 1;
        }
        bool                          restart = false;
        std::vector<DiscoveredPlugin> sources;
        for (const auto& [name, plugin] : plugins)
        {
            restart |= m_Current.States.try_emplace(name, PluginStatus {"Checking..."}).first->second.Restart;
            if (auto it = m_Current.Sources.find(name); it != m_Current.Sources.end())
                sources.push_back(it->second);
        }
        const bool available = !m_Work.valid() && m_Checked && m_Info.Problem.empty();
        if (!sources.empty())
        {
            NextButton("Build All");
            ImGui::BeginDisabled(!available);
            if (ImGui::Button("Build All"))
                Start(std::move(sources), false);
            ImGui::EndDisabled();
        }
        if (restart && Restart)
        {
            NextButton("Restart to load");
            ImGui::BeginDisabled(m_Work.valid());
            if (ImGui::Button("Restart to load"))
                Restart();
            ImGui::EndDisabled();
        }
        DrawTools();
        if (m_DebugReady && CloseForDebug)
        {
            ImGui::TextWrapped("Close this editor before pressing F5 in Visual Studio so the debugger can open the project.");
            if (ImGui::Button("Close editor for debugging"))
                CloseForDebug();
        }
        DrawOutput();
        if (!m_Status.empty())
            ImGui::TextWrapped("%s", m_Status.c_str());
        for (const auto& diagnostic : m_Settings.Get().Diagnostics)
            if (diagnostic.rfind("Unknown plugin override ", 0) != 0)
                ImGui::TextWrapped("%s", diagnostic.c_str());
        for (bool project : {true, false})
        {
            ImGui::Spacing();
            if (!PropertyGrid::GroupHeading(project ? "Project plugins" : "Engine plugins", false))
                continue;
            bool any = false;
            if (project)
                for (const auto& [name, enabled] : m_Settings.Overrides())
                    if (!plugins.count(name))
                    {
                        ImGui::TextWrapped("%s   Missing", name.c_str());
                        any = true;
                    }
            for (const auto& [name, plugin] : plugins)
                if (plugin.ProjectOwned == project)
                {
                    DrawCard(plugin, m_Current.States[name], available);
                    any = true;
                }
            if (!any)
                ImGui::TextDisabled(project ? "No project plugins yet." : "No engine plugins found.");
        }
        if (m_Toggle)
        {
            if (auto error = m_Settings.SetEnabled(m_Toggle->first, m_Toggle->second))
                m_Status = error->Message;
            else
                m_Status.clear();
            m_Toggle.reset();
            m_Refresh = 0;
        }
    }
} // namespace Kans
