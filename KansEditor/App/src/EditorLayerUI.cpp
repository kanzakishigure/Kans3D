#include <imgui.h>
#include <imgui_internal.h>
#include <charconv>
#include <cstring>
#include <GLFW/glfw3.h>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/type_ptr.hpp>
#include "Kans3D/Audio/AudioSystem.h"
#include "Kans3D/Core/Engine.h"
#include "UI/Windows/EditorTitle.h"
#include "Kans3D/Core/Input/Input.h"
#include "Kans3D/Core/WorkCancellation.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/ImGui/OffscreenSession.h"
#include "Kans3D/Project/ProjectSelection.h"
#include "Kans3D/Project/RecentProjects.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"
#include "Kans3D/Script/Bindings/ScriptInput.h"
#include "Components/ComponentEditors.h"
#include "Debug/CaptureControls.h"
#include "EditorLayer.h"
#include "KansEditorCore/Launcher/EditorProcess.h"
#include "KansEditorCore/Launcher/LauncherModel.h"
#include "KansEditorCore/Launcher/ProjectGrid.h"
#include "KansEditorCore/Plugin/PluginPermission.h"
#include "Panels/ContentBrowser/FileDropTargets.h"
#include "Panels/Scene/PlaneLightShape.h"
#include "UI/Docking/PanelFocus.h"
#include "UI/Fields/PropertyGrid.h"
#include "UI/Widgets/BloomSettingsWidget.h"
#include "UI/Widgets/ClusterStatistics.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Widgets/Widgets.h"
#include "UI/Windows/MainWindowCommands.h"

// Editor window layout: menu bar, main toolbar, dock space with the panels, and
// the viewport with its overlay toolbar.

namespace Kans
{
    using Widgets::ToolButton;

    namespace
    {
        const ImVec4 AccentColor = EditorTheme::Colors().Accent;

        // Frame padding that makes the menu bar a 36 px band (at scale 1) with centred labels.
        ImVec2 BandPadding() { return {EditorTheme::Px(10.0f), (Titlebar::BandHeight() - ImGui::GetFontSize()) * 0.5f}; }
    } // namespace

    // ------------------------------------------------------------------ panels

    void EditorLayer::RegisterPanels()
    {
        m_Panels.SetCloseHandler([this](const std::string& id, std::function<void()> close) {
            // Discard can close a deleted document while its prompt is still resolving.
            if (id == PanelID::Timeline && !m_TimelinePanel.HasChanges())
                return close();
            ConfirmDocuments("closing this panel", std::move(close), id, true);
        });
        m_AudioMixerPanel.SetConfirmSwitch([this](std::function<void()> open) {
            ConfirmDocuments("opening another layout", std::move(open), PanelID::AudioMixer);
        });
        m_ProductImportPanel.SetConfirmSwitch([this](std::function<void()> open) {
            ConfirmDocuments("changing the import source", std::move(open), PanelID::AssetImporter);
        });
        const auto spec = [](const char* id, const char* title, const char* icon, PanelCategory category,
                             PanelDock dock, bool open) {
            PanelSpec value;
            value.ID          = id;
            value.Title       = title;
            value.Icon        = icon;
            value.Category    = category;
            value.Dock        = dock;
            value.DefaultOpen = open;
            return value;
        };
        auto viewport      = spec(PanelID::Viewport, "Viewport", ICON_FA_VIDEO, PanelCategory::Scene, PanelDock::Center, true);
        viewport.Closable  = false;
        viewport.NoPadding = true;
        viewport.Flags     = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
        m_Panels.Register(viewport, [this] {
            m_ViewportPanel.Draw();
            m_StartupViewportDrawn = true;
            if (m_ActiveScene && !PlayingHere() && !CaptureControls::HideOverlays)
                DrawPlaneShape(m_ViewportPanel, *m_ActiveScene, m_HierarchyPanel.GetSelected());
        });
        m_Panels.Register(spec("Scripts", "Scripts", ICON_FA_GEAR, PanelCategory::Scene, PanelDock::Bottom, false),
                          [this] { DrawProjectTests(); });
        m_Panels.Register(spec(PanelID::Hierarchy, "Hierarchy", ICON_FA_LIST, PanelCategory::Scene, PanelDock::Left, true),
                          [this] { m_HierarchyPanel.Draw(); });
        m_Panels.Register(
            spec(PanelID::Properties, "Properties", ICON_FA_SLIDERS, PanelCategory::Scene, PanelDock::Right, true),
            [this] { m_EditPending |= m_PropertiesPanel.Draw(); });
        auto settings =
            spec(PanelID::SceneSettings, "Scene Settings", ICON_FA_GLOBE, PanelCategory::Scene, PanelDock::Right, true);
        settings.DockBeside = PanelID::Properties;
        settings.Available  = [this] { return !m_EditingPrefab; };
        m_Panels.Register(settings,
                          [this] { m_SceneSettingsPanel.Draw(m_ContentBrowserPanel.GetAssetListingGeneration()); });
        m_PropertiesPanel.OpenSceneSettings =
            m_HierarchyPanel.OpenSceneSettings = [this] { m_Panels.Open(PanelID::SceneSettings); };

        // Content Browser and Console open as drawers from the status bar; the Window menu docks them.
        auto browser     = spec(PanelID::ContentBrowser, "Content Browser", ICON_FA_FOLDER_TREE, PanelCategory::Assets,
                            PanelDock::Bottom, false);
        browser.Flags    = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
        m_Panels.Register(browser, [this] { m_ContentBrowserPanel.onImGuiRender(); });
        m_ContentBrowserPanel.SetProgress(&m_Progress);
        m_ProgressPopup.SetShowConsole([this] { m_Panels.ShowDrawer(PanelID::Console); });
        m_Panels.Register(spec(PanelID::AssetImporter, "Asset Importer", ICON_FA_FILE_IMPORT, PanelCategory::Assets,
                               PanelDock::Right, false),
                          [this] { m_ProductImportPanel.Draw(); });

        m_Panels.Register(spec("AIActivity", "AI Activity", ICON_FA_LIST, PanelCategory::Debug, PanelDock::Left, false),
                          [this] { DrawActivity(); });
        const auto console = spec(PanelID::Console, "Console", ICON_FA_TERMINAL, PanelCategory::Debug, PanelDock::Bottom, false);
        m_Panels.Register(console, [this] { m_Console.Draw(); });
        // The asset editors' status bars have the same drawers. Their documents open in their own windows or as major
        // tabs of the main window (Editor Preferences > General > Asset editor open location).
        m_Prefabs.SetPreferences(&m_Preferences);
        m_Prefabs.SetFindInContentBrowser([this](const auto& file) {
            m_ContentBrowserPanel.Reveal(file);
            m_Panels.ShowDrawer(PanelID::ContentBrowser);
        });
        m_MajorTabs.AddEditor(m_Prefabs);
        m_MajorTabs.UseScenePanels(m_Prefabs);
        BindAssetEditor(m_MaterialEditor.Window(), browser, console);
        BindAssetEditor(m_UIDesigner.Window(), browser, console);
        BindAssetEditor(m_SpriteEditor, browser, console);
        BindAssetEditor(m_UIDesigner.Styles(), browser, console);
        BindAssetEditor(m_UIDesigner.Tables(), browser, console);
        BindAssetEditor(m_VfxModules.Window(), browser, console);
        BindAssetEditor(m_VfxSystems.Window(), browser, console);
        BindAssetEditor(m_Ragdolls.Window(), browser, console);
        BindAssetEditor(m_AudioEvents.Window(), browser, console);
        BindAssetEditor(m_Controllers.Window(), browser, console);
        m_MajorTabs.KeepWithScene(PanelID::Viewport); // The viewport renders in its panel: never behind an asset tab.
        m_Panels.Register(spec(PanelID::Stats, "Stats", ICON_FA_CHART_LINE, PanelCategory::Debug, PanelDock::Left, true),
                          [this] { DrawStats(); });
        m_Panels.Register(spec(PanelID::AudioProfiler,
                               "Audio Profiler",
                               ICON_FA_CHART_LINE,
                               PanelCategory::Debug,
                               PanelDock::Bottom,
                               false),
                          [this] { m_AudioProfilerPanel.Draw(); });
        m_Panels.Register(
            spec(PanelID::Profiler, "Profiler", ICON_FA_ARROW_TREND_UP, PanelCategory::Debug, PanelDock::Bottom, false),
            [this] { m_ProfilerPanel.Draw(); });
        m_AudioProfilerPanel.SetSceneProvider([this] { return m_ActiveScene.get(); });
        m_AudioProfilerPanel.SetSelectEntity([this](Entity entity) { m_HierarchyPanel.SetSelected(entity); });
        auto frameGraph  = spec(PanelID::FrameGraph, "Frame Graph", ICON_FA_DRAW_POLYGON, PanelCategory::Debug,
                               PanelDock::Floating, false);
        frameGraph.Flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
        m_Panels.Register(frameGraph, [this] { m_FrameGraphPanel.Draw(); });
        // Closed by default; opened, it docks in the bottom area under the Viewport, in the Viewport's column.
        auto timeline  = spec(PanelID::Timeline, "Timeline", ICON_FA_FILM, PanelCategory::Scene, PanelDock::Bottom, false);
        timeline.Flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
        m_Panels.Register(timeline, [this] { m_TimelinePanel.Draw(); });
        m_Panels.Register(
            spec(
                PanelID::TakeRecorder, "Take Recorder", ICON_FA_CIRCLE, PanelCategory::Scene, PanelDock::Bottom, false),
            [this] { m_TimelinePanel.DrawTakeRecorder(); });
        m_TimelinePanel.DraggedFiles = [this](const auto& file) { return m_ContentBrowserPanel.Dragged(file); };
        m_TimelinePanel.ShowRecorder = [this] { m_Panels.Open(PanelID::TakeRecorder); };
        m_TimelinePanel.ShowTimeline = [this] { m_Panels.Open(PanelID::Timeline); };
        m_TimelinePanel.ConfirmSwitch = [this](bool all, std::function<void()> next) {
            if (m_Unsaved.Asking() || m_Unsaved.WaitingForSaveAs())
                return Record(
                    AssetError {AssetErrorCode::InvalidArgument, "Finish the open dialog before switching timelines."});
            m_PromptDocument = {all ? "the timeline and its open sequences" : "the current sequence",
                                [this, all] {
                                    if (m_TimelinePanel.SaveChanges(all))
                                        return true;
                                    Record(AssetError {AssetErrorCode::IoError, m_TimelinePanel.GetStatus()});
                                    return false;
                                },
                                {}};
            m_Unsaved.Request(true, "switching timelines", std::move(next));
            m_UnsavedPromptRequested = true;
        };
        BindSecondaryMotion();
        BindRagdolls();
        BindVfxSceneHandles();
        BindVfxEditors();
        m_PropertiesPanel.VolumeBake = [this](UUID id,bool start) { return BakeProbes(id,start,true); };
        m_PropertiesPanel.ProbeBake = [this](UUID id,bool start) { return BakeProbes(id,start); };
        m_PropertiesPanel.SetOpenTimeline([this](Entity owner) {
            m_TimelinePanel.Open(owner);
            m_Panels.Open(PanelID::Timeline);
        });
        m_PropertiesPanel.DrawSimulationActions = [this](Entity e) { m_TimelinePanel.DrawSimulationActions(e); };
        m_ProductImportPanel.PickAsset          = [this](const char* label, AssetType type, AssetID& id) {
            return m_PropertiesPanel.AssetPicker(label, type, id);
        };
        m_TimelinePanel.SetProgress(&m_Progress);
        m_TimelinePanel.SetViewThroughCamera([this](bool show) { m_ViewportPanel.SetPreviewSceneCamera(show); });
        m_TimelinePanel.SetPlayModeQuery([this] { return PlayingHere(); }); // Follows the running player.
        m_TimelinePanel.SetTakeTransport([this](bool play) { play ? StartPlay() : StopPlay(); });
        m_AudioEvents.SetPlayModeQuery([this] { return m_Play.IsActive(); }); // No audition in Play.
        m_MusicSetPanel.SetPlayModeQuery([this] { return m_Play.IsActive(); });
        m_Panels.Register(
            spec(PanelID::Plugins, "Plugins", ICON_FA_CUBES, PanelCategory::Assets, PanelDock::Floating, false),
            [this] { m_PluginsPanel.Draw(); });
#ifdef _WIN32
        m_Panels.Register(spec(PanelID::ExportGame, "Export Game", ICON_FA_FILE_EXPORT, PanelCategory::Assets,
                               PanelDock::Floating, false),
                          [this] { DrawExportGame(); });
#endif
        m_Panels.Register(spec(PanelID::ProjectSettings,
                               "Project Settings",
                               ICON_FA_GEAR,
                               PanelCategory::Assets,
                               PanelDock::Floating,
                               false),
                          [this] { m_ProjectSettingsPanel.Draw(); });
        m_Panels.Register(spec(PanelID::EditorPreferences,
                               "Editor Preferences",
                               ICON_FA_SLIDERS,
                               PanelCategory::Assets,
                               PanelDock::Floating,
                               false),
                          [this] { m_PreferencesPanel.Draw(); });
        m_PreferencesPanel.SetStore(&m_Preferences);
        m_ViewportPanel.SetOpenPreferences([this] { OpenEditorPreferences(EditorPreferencesPanel::Page::Viewports); });
        m_Panels.Register(spec(PanelID::MaterialParameterCollections,
                               "Material Parameter Collections",
                               ICON_FA_SLIDERS,
                               PanelCategory::Assets,
                               PanelDock::Right,
                               false),
                          [this] { m_MaterialParameterCollectionPanel.Draw(); });
        m_Panels.Register(spec(PanelID::RenderTexture,
                               "Render Texture",
                               ICON_FA_IMAGE,
                               PanelCategory::Assets,
                               PanelDock::Right,
                               false),
                          [this] {
                              DrawSourceHistory(m_RenderTexturePanel.GetFile());
                              m_RenderTexturePanel.Draw(m_ActiveScene.get());
                          });
        m_Panels.Register(spec(PanelID::PhysicsMaterial,
                               "Physics Material",
                               ICON_FA_ATOM,
                               PanelCategory::Assets,
                               PanelDock::Right,
                               false),
                          [this] {
                              DrawSourceHistory(m_PhysicsMaterialPanel.GetFile());
                              m_PhysicsMaterialPanel.Draw();
                          });
        m_Panels.Register(
            spec(PanelID::AudioMixer, "Audio Mixer", ICON_FA_SLIDERS, PanelCategory::Assets, PanelDock::Bottom, false),
            [this] { m_AudioMixerPanel.Draw(); });
        m_Panels.Register(spec(PanelID::Retarget,
                               "Retarget Profile",
                               ICON_FA_PERSON_RUNNING,
                               PanelCategory::Assets,
                               PanelDock::Right,
                               false),
                          [this] { DrawRetarget(); });
        m_Panels.Register(spec(PanelID::VolumeProfile, "Volume Profile", ICON_FA_CUBE,
                               PanelCategory::Assets, PanelDock::Right, false),
                          [this] { DrawVolumeProfile(); });
        m_Panels.Register(spec(PanelID::AudioAttenuation,
                               "Audio Attenuation",
                               ICON_FA_CHART_LINE,
                               PanelCategory::Assets,
                               PanelDock::Right,
                               false),
                          [this] { m_AudioAttenuationPanel.Draw(); });
        m_Panels.Register(
            spec(PanelID::MusicSet, "Music Set", ICON_FA_MUSIC, PanelCategory::Assets, PanelDock::Bottom, false),
            [this] { m_MusicSetPanel.Draw(); });
        m_Panels.Register(
            spec(
                PanelID::ActionMarkers, "Action Markers", ICON_FA_FLAG, PanelCategory::Assets, PanelDock::Right, false),
            [this] { m_ActionMarkersPanel.Draw(); });
        m_Panels.RegisterDrawer(PanelID::ContentBrowser, ImGuiMod_Ctrl | ImGuiKey_Space);
        m_Panels.RegisterDrawer(PanelID::Console);
        m_Panels.SetPreferences(&m_Preferences);
    }

    void EditorLayer::OpenImporter(const std::filesystem::path& file)
    {
        m_ProductImportPanel.OpenWithFile(file);
        m_Panels.Open(PanelID::AssetImporter);
    }

    void EditorLayer::OpenMaterial(const std::filesystem::path& file)
    {
        // A tab in the Material Editor window or a major tab of the main window (focused when it is open), brought to
        // the front.
        m_MaterialEditor.Open(file);
    }

    bool EditorLayer::OpenUIAsset(const std::filesystem::path& file)
    {
        // A tab even for a file that cannot be read: it shows why where the user opened it (the console has it too).
        UIDesignerPanel* document = m_UIDesigner.Open(file);
        if (document && document->IsLoaded())
        {
            ShowSourceDraft(file);
            return true;
        }
        Record(AssetError {AssetErrorCode::InvalidData, m_UIDesigner.LastError()});
        return false;
    }

    std::vector<AssetEditorWindow*> EditorLayer::AssetEditors()
    {
        return {&m_MaterialEditor.Window(),
                &m_UIDesigner.Window(),
                &m_SpriteEditor,
                &m_UIDesigner.Styles(),
                &m_UIDesigner.Tables(),
                &m_VfxModules.Window(),
                &m_VfxSystems.Window(),
                &m_Ragdolls.Window(),
                &m_AudioEvents.Window(),
                &m_Controllers.Window(),
                &m_Prefabs};
    }

    void EditorLayer::BindAssetEditor(AssetEditorWindow& editor, const PanelSpec& browser, const PanelSpec& console)
    {
        editor.AddDrawer(browser, [this] { m_ContentBrowserPanel.onImGuiRender(); }, ImGuiMod_Ctrl | ImGuiKey_Space);
        editor.AddDrawer(console, [this] { m_Console.Draw(); });
        editor.SetPreferences(&m_Preferences);
        m_MajorTabs.AddEditor(editor);
        editor.SetFindInContentBrowser([this, &editor](const std::filesystem::path& file) {
            m_ContentBrowserPanel.Reveal(file);
            // From a major tab of the main window: the browser drawer of the layout shown there.
            if (editor.ActionHost() == AssetEditorHost::MainWindow && editor.LayoutHost() == AssetEditorHost::MainWindow)
                editor.Panels().ShowDrawer(PanelID::ContentBrowser);
            else if (m_Panels.IsOpen(PanelID::ContentBrowser))
                m_Panels.Open(PanelID::ContentBrowser);
            else
                m_Panels.ShowDrawer(PanelID::ContentBrowser);
        });
    }

    // ------------------------------------------------------------------ frame

    static void ReceiveFiles(GLFWwindow* window, int count, const char** paths)
    {
        auto* viewport = ImGui::FindViewportByPlatformHandle(window);
        if (!viewport)
            return;
        double x, y;
        glfwGetCursorPos(window, &x, &y);
        FileDropTargets::Paths files;
        for (int i = 0; i < count; ++i)
            files.push_back(std::filesystem::u8path(paths[i]));
        if (!FileDropTargets::Receive(
                viewport->ID, {viewport->Pos.x + float(x), viewport->Pos.y + float(y)}, std::move(files)))
            CORE_WARN("Drop files on a folder, the Content Browser, Hierarchy or Viewport.");
    }

    void EditorLayer::PrefabDocument::DrawToolbarExtras()
    {
        if (!Active())
            return;
        if (!Context.expired())
        {
            if (ToolButton("##ShowScene", ICON_FA_GLOBE, "Show scene", ShowScene))
                ShowScene = !ShowScene;
            ImGui::SameLine();
        }
        if (ToolButton("##PreviewLight", ICON_FA_SUN, "Preview light", State->PreviewLight))
        {
            State->PreviewLight = !State->PreviewLight;
            Owner.ApplyPreviewLight();
        }
    }

    void EditorLayer::OnImGuiRender()
    {
        m_Windows.BeginFrame();
        FileDropTargets::Targets.clear();
        if (const char* backend = ImGui::GetIO().BackendPlatformName;
            backend && std::string_view(backend).find("imgui_impl_glfw") == 0)
            for (auto* viewport : ImGui::GetPlatformIO().Viewports)
                if (auto* window = static_cast<GLFWwindow*>(viewport->PlatformHandle))
                    glfwSetDropCallback(window, ReceiveFiles);
        KANS_PROFILE_FUNCTION();
        if (!m_Startup.Finished())
        {
            DrawStartupSplash();
            return;
        }
        if (PlayingHere())
            ScriptInput::EditorCursor(ImGui::IsKeyPressed(ImGuiKey_Escape, false));
        PollProjectThumbnail();
        // The major tabs follow the opened and closed asset documents; Play shows the scene.
        m_MajorTabs.SetScene({m_ScenePath.empty() ? std::string("Untitled scene") : m_ScenePath.stem().u8string(),
                              LevelHistory().IsModified(), m_ScenePath.empty() ? std::string("Not saved yet") : m_ScenePath.u8string()});
        m_MajorTabs.Update(m_Play.IsActive());
        SyncSceneTab();
        if (!PlayingHere() && m_MajorTabs.SceneVisible())
            m_ActiveScene->PreviewVideoPlayers(m_TimelinePanel.VideoClockOwner(), m_TimelinePanel.Playhead(),
                                               m_VideoPreview.ActivePlayer());
        m_SceneUpdate.Preview(m_MajorTabs, *m_ActiveScene, m_VideoPreview, m_ViewportPanel.GetCamera().GetPosition());
        HandleShortcuts();

        // Full-window host for the menu bar, the main toolbar and the dock space.
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        ImGui::SetNextWindowViewport(viewport->ID);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, BandPadding()); // Sets the menu bar (top band) height.
        const ImGuiWindowFlags hostFlags = ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoDocking |
                                           ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                           ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                                           ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                           ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus;
        // The host's tone is what shows in the gaps between docked panels. In play mode the
        // band turns orange-brown, so it is obvious that edits will not be kept.
        ImGui::PushStyleColor(ImGuiCol_WindowBg, EditorTheme::Colors().App);
        ImGui::PushStyleColor(ImGuiCol_MenuBarBg, m_Play.IsActive() ? ImVec4 {0.24f, 0.15f, 0.07f, 1.0f} : EditorTheme::Colors().App);
        ImGui::Begin("##EditorDockHost", nullptr, hostFlags);
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(4);
        DrawMenuBar();
        const ImGuiID dockspace = ImGui::GetID("EditorDockSpace");
        // The status bar takes the bottom band; drawers slide up from it over the dock space. The layout keeps a
        // gap from the band, the status bar and the window's edges. An asset tab shows its editor here instead.
        auto status = std::string(ImGui::GetTime()-m_WorkTime<1.0 ? ICON_FA_CIRCLE "  AI: " : "AI: ") + m_Worker;
        m_MajorTabs.DrawContent(m_Panels, dockspace, m_Tools && !m_Tools->Clients().empty() ? &m_Tools->Stopped : nullptr, status.c_str());
        DrawSceneFileDialogs();
        ImGui::End();

        // A Play window that Play no longer needs (stopped, or an error ended it) closes.
        if (m_PlayWindow.IsOpen() && !m_Play.IsActive())
            ClosePlayWindow();
        m_ViewportPanel.SetPlaying(PlayingHere());
        const auto* playViewport = m_PlayWindow.GetViewport();
        m_ViewportPanel.SetGameInOwnWindow(PlayingHere() && m_PlayWindow.IsOpen(),
            playViewport && !(playViewport->Flags & ImGuiViewportFlags_IsMinimized));
        PrepareViewportInput();
        m_ViewportPanel.SetGridLook(m_Preferences.Get().Grid);
        m_FrameTimes[m_FrameTimeCursor] = ImGui::GetIO().DeltaTime * 1000.0f;
        m_FrameTimeCursor               = (m_FrameTimeCursor + 1) % m_FrameTimes.size();
        // The editor view captures every pass only while the Frame Graph window is open.
        if (m_Viewport)
        {
            m_FrameGraphPanel.SetClient(m_Viewport.get());
            m_Viewport->SetDebugCapture(m_Panels.IsOpen(PanelID::FrameGraph) ? m_FrameGraphPanel.CaptureSettings() :
                                                                               GraphCaptureSettings {});
        }
        // The scene's panels (none in its layout while an asset tab shows: the viewport does not render), or the asset
        // tab's.
        auto* previousFocus = GImGui->NavWindow;
        if (auto* doc = CurrentPrefab())
            doc->SubmitContext();
        m_StartupViewportDrawn = false;
        m_MajorTabs.DrawPanels(m_Panels, dockspace);
        if (m_WaitForScene && !m_StartupViewportDrawn && !m_ScenePath.empty() && m_MajorTabs.SceneVisible())
        {
            // A closed sidebar never submits its viewport panel.
            auto size = m_Viewport->GetSize();
            if (!size.x || !size.y)
            {
                size = {unsigned(viewport->Size.x), unsigned(viewport->Size.y)};
                m_Viewport->Resize(size);
                m_ViewportPanel.GetCamera().SetViewportSize(size.x, size.y);
            }
            m_Viewport->RenderEditor(m_ViewportPanel.GetCamera());
        }
        RevealFocusedPanel(m_Panels, previousFocus);
        m_ContentBrowserPanel.DrawDragTooltip();
        if (!m_EditingPrefab)
            DrawPlayWindow();
        DrawProjectBrowser();
        m_Prefabs.Draw();
        m_SpriteEditor.Draw();
        m_MaterialEditor.Draw();
        m_UIDesigner.Draw();
        m_VfxModules.Draw();
        m_VfxSystems.Draw();
        m_Ragdolls.Draw();
        m_AudioEvents.Draw();
        m_Controllers.Window().Draw();
        // The camera and View menu as this frame left them; written a second after they settle.
        if (!m_EditingPrefab && m_ViewState && !OffscreenSession::Current)
            m_ViewState->Track(m_ViewportPanel.GetCameraState(),
                               m_ViewportPanel.GetViewOptions(),
                               m_Play.IsActive(),
                               ImGui::GetTime(),
                               &m_TimelinePanel.Recorder);
        if (PlayingHere() && m_Viewport)
            m_Play.RecordRender(m_Viewport->GetLastResult().FrameStats);
        // The Profiler records every frame while it is open (Edit and Play), even behind another tab,
        // after the panels drew: the viewport renders this frame inside its panel.
        if (m_Panels.IsOpen(PanelID::Profiler))
        {
            const auto& app = Application::Get();
#ifndef KS_DIST
            const ApplicationFrameProfile& previous = app.GetLastFrameProfile();
#else
            // Dist keeps no application profile: the previous frame's wall time stands in for it.
            const ApplicationFrameProfile previous {
                app.GetFrameNumber() - 1, double(ImGui::GetIO().DeltaTime) * 1000.0, 0, 0, {}};
#endif
            m_ProfilerPanel.Record(app.GetFrameNumber(),
                                   m_Viewport ? &m_Viewport->GetLastResult().FrameStats : nullptr,
                                   previous.Frame ? &previous : nullptr);
        }
        DrawFileConflicts();
        if (m_PlayErrorNotification)
        {
            ImGui::OpenPopup("Play stopped after an error");
            m_PlayErrorNotification = false;
        }
        if (ImGui::BeginPopupModal("Play stopped after an error", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            ImGui::TextColored(EditorTheme::Colors().Danger, "%s", m_Play.GetLastUpdateError().c_str());
            ImGui::TextUnformatted("The editor is in Edit mode.");
            if (ImGui::Button("Dismiss"))
                ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        DrawClothInfo();
        DrawVfxDialogs();
        // Bottom right of the editor window, above every panel, wherever the panels are docked.
        if (!OffscreenSession::Current)
            m_ProgressPopup.Draw(m_Progress, std::nullopt);
        // The floating windows' titlebars over their tabs, then the drop zones over every window.
        m_Windows.DrawOverlays();
        // Keep input disabled even when the script asks for a cursor in the image.
        if (OffscreenSession::Current && ImGui::GetIO().MouseDrawCursor)
        {
            auto size = ImGui::GetIO().DisplaySize;
            ImGui::RenderMouseCursor({size.x * .5f, size.y * .5f}, EditorTheme::Scale(), ImGuiMouseCursor_Arrow,
                                     IM_COL32_WHITE, IM_COL32_BLACK, IM_COL32(0, 0, 0, 48));
            ImGui::GetIO().MouseDrawCursor = false;
        }
        if (!m_DeferProjectImports)
        {
            WatchAssetFolder();
            UpdateMaterialThumbnails();
        }
        TrackSceneEdits();
        TickAutosave();
        auto start = EditorLink::Clock::now();
        PumpTools();
        m_PumpMs = std::chrono::duration<double, std::milli>(EditorLink::Clock::now() - start).count();
#ifdef _WIN32
        if (!m_ExportCloseReason.empty())
        {
            if (!ImGui::IsPopupOpen("Cancel Export?"))
                ImGui::OpenPopup("Cancel Export?");
            if (ImGui::BeginPopupModal("Cancel Export?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            {
                const bool busy = m_Export.Busy();
                ImGui::Text(busy ? "Cancel the game export before %s?" : "Export ended. Continue %s?",
                            m_ExportCloseReason.c_str());
                bool cancel = ImGui::Button(busy ? "Cancel Export and Continue" : "Continue");
                ImGui::SameLine();
                if (ImGui::Button("Stay Here") || ImGui::IsKeyPressed(ImGuiKey_Escape, false) || cancel)
                {
                    ImGui::CloseCurrentPopup();
                    ResolveExportClose(cancel);
                }
                ImGui::EndPopup();
            }
        }
#endif
        if (m_Question)
        {
            ImGui::SetNextWindowSize({EditorTheme::Px(410), 0}, ImGuiCond_Always);
            if (m_ShownQuestion != m_Question)
            {
                ImGui::SetNextWindowFocus();
                ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, {.5f,.5f});
                m_ShownQuestion = m_Question;
            }
            ImGui::Begin("AI permission", nullptr, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize |
                         ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
            ImGui::BeginChild("Request", {ImGui::GetFontSize() * 35, ImGui::GetFontSize() * 15});
            ImGui::TextWrapped("%s", m_QuestionText.c_str());
            ImGui::EndChild();
            ImGui::TextDisabled("Refusing in %d seconds", m_SecondsLeft);
            if (ImGui::Button("Refuse") || ImGui::IsKeyPressed(ImGuiKey_Escape))
                m_Answer = -1;
            ImGui::SameLine();
            if (ImGui::Button("Allow once"))
                m_Answer = 1;
            ImGui::SameLine();
            if (ImGui::Button("Allow for session"))
                m_Answer = 2;
            ImGui::End();
        }
        FinishViewportInput(*Application::Get().GetImGuiLayer());
    }

    void EditorLayer::PrepareViewportInput()
    {
        const bool docked = PlayingHere() && !m_Play.IsSimulating() && !m_PlayWindow.IsOpen();
        const bool running = docked && m_Play.GetState() == ScenePlaySession::State::Playing;
        if (running && m_FocusGame && m_ViewportPanel.ShowsSceneCamera())
            m_Panels.Open(PanelID::Viewport, true);
        m_ViewportPanel.BeginGameInput(running ? &m_GameInput : nullptr);
    }

    void EditorLayer::FinishViewportInput(ImGuiLayer& overlay)
    {
        auto& io = ImGui::GetIO();
        bool prompt = m_Question || !m_Recovery.empty() || m_Unsaved.Asking() || m_SceneFileDialog.IsOpen();
        for (auto* editor : AssetEditors())
            prompt |= editor->IsAsking();
        const bool owned = m_GameInput.Owned;
        const bool click = m_ViewportPanel.GameClicked();
        m_GameInput.Update({PlayingHere(),
                            m_Play.IsSimulating(),
                            m_PlayWindow.IsOpen(),
                            m_ViewportPanel.ShowsSceneCamera(),
                            m_Play.GetState() == ScenePlaySession::State::Paused,
                            !io.AppFocusLost && m_MajorTabs.SceneActive() && m_ViewportPanel.GameFocused(),
                            ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup),
                            prompt,
                            io.WantTextInput || ImGui::GetCurrentContext()->PlatformImeData.WantTextInput},
                           m_FocusGame,
                           click);
        m_FocusGame = false;
        if (owned && !m_GameInput.Owned)
            ReleaseGameInput();
        bool detached = false;
        if (m_GameInput.Owned)
        {
            auto* window     = m_ViewportPanel.GameViewport().Window;
            detached         = window != ImGui::GetMainViewport()->PlatformHandle;
            const bool moved = owned && Input::GameNativeWindow() != window;
            if (moved)
                ScenePlaySession::ReleaseInput(m_UIInput);
            Input::SetGameWindow(detached ? window : nullptr);
            if (!owned)
                m_InputSince = ImGui::GetTime();
            if (!owned || click || moved)
                ScriptInput::AllowCursorCapture(true);
            if (detached)
            {
                CaptureGameKeyboard(m_UIInput, true);
                for (auto key : m_UIInput.KeyDown)
                    if (GameKeyPressed(key))
                    {
                        m_UIInput.Keys.erase(key);
                        break;
                    }
            }
            // EndFrame clears the wheel before the next scene update.
            if (!ScriptInput::CursorLocked())
                m_ViewportPanel.GameInput(m_UIInput);
        }
        m_ViewportPanel.DrawInputHint(ImGui::GetTime() - m_InputSince < 4.0);
        io.ConfigFlags &= ~m_GameFlags;
        m_GameFlags = 0;
        if (m_GameInput.Owned)
        {
            m_GameFlags =
                ((detached ? 0 : ImGuiConfigFlags_NoKeyboard) |
                 (m_UIInput.PointerInside || ScriptInput::CursorLocked() ? ImGuiConfigFlags_NoMouseCursorChange : 0) |
                 (ScriptInput::CursorLocked() ? ImGuiConfigFlags_NoMouse : 0)) &
                ~io.ConfigFlags;
            io.ConfigFlags |= m_GameFlags;
        }
        else if (m_PlayWindow.IsOpen() && m_PlayWindow.IsFocused() && m_PlayWindow.IsHovered())
        {
            m_GameFlags = ImGuiConfigFlags_NoMouseCursorChange & ~io.ConfigFlags;
            io.ConfigFlags |= m_GameFlags;
        }
        overlay.BlockEvents(!m_GameInput.Owned && m_MajorTabs.SceneVisible() &&
                            (m_ViewportPanel.IsFocused() || m_ViewportPanel.IsHovered()));
    }

    void EditorLayer::BeginUpgrade(bool keepCopy)
    {
        m_CancelScan = false;
        m_VersionNotice.clear();
        try
        {
            m_Upgrade         = std::async(std::launch::async, [this, keepCopy] {
                WorkCancellation cancel(m_CancelScan);
                return UpgradeProject(m_ProjectFile, m_SavedVersion, keepCopy, m_UpgradeCopy);
            });
            m_UpgradeProgress = m_Progress.Begin(EditorProgressCategory::Import,
                                                 keepCopy ? "Copying and upgrading project" : "Upgrading project",
                                                 [this] { m_CancelScan = true; });
        }
        catch (const std::system_error& error)
        {
            m_VersionNotice = error.what();
        }
    }

    EditorProgressState EditorLayer::PollUpgrade()
    {
        if (m_Upgrade.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return EditorProgressState::Running;
        const auto error = m_Upgrade.get();
        const auto state = !error       ? EditorProgressState::Succeeded :
                           m_CancelScan ? EditorProgressState::Cancelled :
                                          EditorProgressState::Failed;
        m_CancelScan     = false;
        m_Progress.Finish(m_UpgradeProgress, state);
        m_Progress.Dismiss(m_UpgradeProgress);
        if (error)
        {
            m_VersionNotice = state == EditorProgressState::Cancelled ? "Upgrade cancelled." : error->Message;
            return state;
        }
        m_SavedVersion  = EngineVersion;
        m_VersionNotice = m_UpgradeCopy.empty() ? "" : "Copy saved in " + m_UpgradeCopy.u8string();
        return state;
    }

    // Inspection never starts an editing session. No project lock, imports, scripts, autosave or recovery.
    bool EditorLayer::OpenInspection()
    {
        auto loaded = LoadProjectFile(m_ProjectFile);
        if (const auto* error = std::get_if<AssetError>(&loaded))
        {
            m_VersionNotice = "This editor cannot read the project. " + error->Message;
            return false;
        }
        const auto& file = std::get<ProjectFile>(loaded);
        if (file.SavedEngineVersion != m_SavedVersion)
        {
            m_VersionNotice = "The project version changed. Open it again.";
            return false;
        }
        auto scanned = AssetScanner::Scan(m_ProjectFile.parent_path() / file.AssetDirectory, true);
        if (const auto* error = std::get_if<AssetError>(&scanned))
        {
            m_VersionNotice = error->Message;
            return false;
        }
        const auto& scan = std::get<AssetScanResult>(scanned);
        auto&       view = m_Inspection.emplace();
        view.Name        = file.Name;
        for (const auto& source : scan.Database.GetAllSources())
            view.Assets.push_back(file.AssetDirectory / source.Path.GetPath());
        // Files without sidecars can still be inspected directly. Never generate identities for them.
        for (const auto& path : scan.Skipped)
            view.Assets.push_back(file.AssetDirectory / path.GetPath());
        std::sort(view.Assets.begin(), view.Assets.end());
        if (!file.StartupScene.empty())
            InspectAsset(file.StartupScene);
        return true;
    }

    void EditorLayer::InspectAsset(const std::filesystem::path& asset)
    {
        auto& view    = *m_Inspection;
        view.Selected = asset;
        view.Level.reset();
        view.Picture.reset();
        const auto      path = m_ProjectFile.parent_path() / asset;
        std::error_code error;
        const auto      bytes = std::filesystem::file_size(path, error);
        if (error)
        {
            view.Detail = error.message();
            return;
        }
        view.Detail          = std::to_string(bytes) + " bytes";
        const auto extension = asset.extension();
        if (extension == ".kans")
        {
            auto scene = SceneSerializer::DeserializeChecked(path);
            if (const auto* failure = std::get_if<AssetError>(&scene))
                view.Detail = failure->Message;
            else
                view.Level = std::get<Ref<Scene>>(scene);
        }
        else if (extension == ".png" || extension == ".jpg" || extension == ".jpeg")
            view.Picture = Texture2D::Create(TextureSpecification {}, path);
    }

    void EditorLayer::DrawInspection()
    {
        const auto& view = *m_Inspection;
        ImGui::Text("%s   (read-only)", view.Name.c_str());
        ImGui::SameLine();
        if (ImGui::Button("Close") || ImGui::IsKeyPressed(ImGuiKey_Escape))
            Application::Get().Close();
        ImGui::Separator();
        ImGui::BeginChild("Assets",
                          {ImGui::GetContentRegionAvail().x * 0.35f, 0},
                          ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::TextUnformatted("Assets");
        for (const auto& asset : view.Assets)
            if (ImGui::Selectable(asset.generic_u8string().c_str(), view.Selected == asset))
                InspectAsset(asset);
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("Inspector", {}, ImGuiChildFlags_Borders);
        ImGui::TextUnformatted(view.Selected.generic_u8string().c_str());
        ImGui::TextWrapped("%s", view.Detail.c_str());
        if (view.Level)
        {
            ImGui::SeparatorText(view.Level->GetName().c_str());
            const auto draw = [&](auto& self, Entity entity) -> void {
                if (!ImGui::TreeNodeEx(reinterpret_cast<void*>(uintptr_t(uint32_t(entity))),
                                       ImGuiTreeNodeFlags_None,
                                       "%s",
                                       entity.GetComponent<TagComponent>().Tag.c_str()))
                    return;
                const auto& transform = entity.GetComponent<TransformComponent>();
                const auto  vector    = [](const char* label, const glm::vec3& value) {
                    ImGui::TextUnformatted(label);
                    ImGui::SameLine(EditorTheme::Px(104));
                    ImGui::Text("%.3f   %.3f   %.3f", value.x, value.y, value.z);
                };
                vector("Position", transform.Position);
                vector("Rotation", transform.Rotation);
                vector("Scale", transform.Scale);
                for (auto child : view.Level->GetChildren(entity))
                    self(self, child);
                ImGui::TreePop();
            };
            for (auto entity : view.Level->GetRootEntities())
                draw(draw, entity);
        }
        if (view.Picture)
        {
            const auto size = ImGui::GetContentRegionAvail();
            const auto w = float(view.Picture->GetWidth()), h = float(view.Picture->GetHeight());
            const auto scale = std::min(size.x / w, size.y / h);
            if (scale > 0)
                ImGui::Image(static_cast<ImTextureID>(uintptr_t(view.Picture->GetImGuiTextureID())),
                             {w * scale, h * scale});
        }
        ImGui::EndChild();
    }

    bool EditorLayer::DrawProjectVersion()
    {
        if (m_Inspection)
        {
            DrawInspection();
            return true;
        }
        if (!m_ProjectChecked)
        {
            m_ProjectChecked = true;
            auto loaded      = ReadProject(m_ProjectFile, ProjectRead::Version);
            if (const auto* file = std::get_if<ProjectFile>(&loaded))
                if (ProjectVersionProblem(*file))
                {
                    m_SavedVersion = file->SavedEngineVersion;
                    Application::Get().SetExitCode(3);
                }
        }
        if (m_SavedVersion.empty())
            return false;

        constexpr auto title = "Project version";
        if (!ImGui::IsPopupOpen(title))
            ImGui::OpenPopup(title);
        if (!ImGui::BeginPopupModal(
                title, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
            return true;
        auto row = [](const char* label, const char* value) {
            ImGui::TextUnformatted(label);
            ImGui::SameLine(EditorTheme::Px(104));
            ImGui::TextUnformatted(value);
        };
        row("Project", m_SavedVersion.c_str());
        row("Editor", EngineVersion);
        ImGui::Separator();
        auto&      app    = Application::Get();
        const auto status = CompareProjectVersion(m_SavedVersion);
        if (status == ProjectVersion::Compatible)
        {
            ImGui::TextUnformatted("The project now records this engine version and build.");
            ImGui::TextUnformatted("Check your plugins and scripts after opening.");
            if (!m_VersionNotice.empty())
                ImGui::TextWrapped("%s", m_VersionNotice.c_str());
            if (ImGui::Button("Continue"))
            {
                m_SavedVersion.clear();
                ImGui::CloseCurrentPopup();
            }
        }
        else if (m_Upgrade.valid())
        {
            ImGui::TextUnformatted(m_Progress.Tasks().at(m_UpgradeProgress).Title.c_str());
            ImGui::ProgressBar(-float(ImGui::GetTime()), {EditorTheme::Px(320), 0}, "");
            if (m_CancelScan)
                ImGui::TextUnformatted("Cancelling...");
            else if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape))
                m_Progress.Cancel(m_UpgradeProgress);
            const auto state = PollUpgrade();
            if (state != EditorProgressState::Running)
                app.SetExitCode(state == EditorProgressState::Succeeded ? 0 :
                                state == EditorProgressState::Cancelled ? 3 :
                                                                          1);
        }
        else
        {
            if (status == ProjectVersion::Newer)
            {
                ImGui::TextUnformatted("This project needs a newer editor.");
                if (ImGui::Button("Open read-only") && OpenInspection())
                {
                    app.SetExitCode(0);
                    ImGui::CloseCurrentPopup();
                }
            }
            else
            {
                ImGui::TextUnformatted("This project uses an older engine. Upgrading updates the project file.");
                ImGui::TextUnformatted("You can keep a copy beside the original.");
                if (ImGui::Button("Copy and upgrade"))
                    BeginUpgrade(true);
                ImGui::SameLine();
                if (ImGui::Button("Upgrade"))
                    BeginUpgrade(false);
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape))
                app.Close();
            ImGui::SetItemDefaultFocus();
            if (!m_VersionNotice.empty())
                ImGui::TextWrapped("%s", m_VersionNotice.c_str());
        }
        ImGui::EndPopup();
        return true;
    }

    bool EditorLayer::DrawPluginPermission()
    {
        if (m_PluginNames.empty())
            return false;
        constexpr auto title = "Run project plugins?";
        if (!ImGui::IsPopupOpen(title))
            ImGui::OpenPopup(title);
        if (ImGui::BeginPopupModal(
                title, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
        {
            ImGui::TextUnformatted("These plugins can run code with your permissions.");
            ImGui::TextUnformatted("Allow them only if you trust this project.");
            ImGui::BeginChild("Plugins", {EditorTheme::Px(420), EditorTheme::Px(125)});
            ImGui::TextWrapped("%s", m_PluginNames.c_str());
            ImGui::EndChild();
            ImGui::TextDisabled("Remember this choice for this project.");
            const bool deny = ImGui::Button("Skip project plugins") || ImGui::IsKeyPressed(ImGuiKey_Escape);
            ImGui::SameLine();
            const bool allow = ImGui::Button("Allow plugins");
            if (deny || allow)
            {
                m_AllowProjectBinaries = allow && !deny;
                if (!PluginPermission(m_ProjectFile).Save(m_AllowProjectBinaries))
                    CORE_WARN("Could not save the plugin choice for {}.", m_ProjectFile.u8string());
                m_PluginNames.clear();
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        return true;
    }

    void EditorLayer::DrawStartupSplash()
    {
        using EditorTheme::Px;
        const auto&          theme    = EditorTheme::Colors();
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        ImGui::SetNextWindowViewport(viewport->ID);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0.0f, 0.0f});
        ImGui::PushStyleColor(ImGuiCol_WindowBg, theme.App);
        ImGui::Begin("##EditorStartup",
                     nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                         ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoNav);
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(3);

        // The project's own name once its file is read, its file name until then.
        const std::string name = m_ProjectName.empty() ? m_ProjectFile.stem().u8string() : m_ProjectName;
        if (m_Titlebar.IsCustom())
        {
            auto&             window = Application::Get().GetWindow();
            const std::string title  = EditorWindowTitle(name);
            RunTitlebarButton(
                DrawWindowTitlebar(m_Titlebar, title.c_str(), window.IsMaximized(), window.GetTitlebarButtonState()));
        }

        if (DrawProjectVersion() || DrawPluginPermission())
        {
            ImGui::End();
            return;
        }

        // One column in the middle of the window, a little above the centre.
        const bool   failed = m_Startup.Failed();
        const ImVec2 area   = ImGui::GetCursorScreenPos();
        const ImVec2 avail  = ImGui::GetContentRegionAvail();
        const float  width  = std::max(1.0f, std::min(Px(440.0f), avail.x - Px(EditorTheme::Space4) * 2.0f));
        const float  height = failed ? Px(180.0f) : Px(96.0f);
        const float  left   = IM_ROUND(area.x + (avail.x - width) * 0.5f);
        ImGui::SetCursorScreenPos({left, IM_ROUND(area.y + std::max(0.0f, (avail.y - height) * 0.42f))});
        ImGui::BeginGroup();
        ImGui::PushTextWrapPos(left + width);
        auto& fonts = ImGui::GetIO().Fonts->Fonts;
        ImGui::PushFont(fonts.Size > 1 ? fonts[1] : ImGui::GetFont(), 20.0f);
        ImGui::TextUnformatted(name.c_str());
        ImGui::PopFont();
        ImGui::PushStyleColor(ImGuiCol_Text, theme.TextDim);
        ImGui::TextUnformatted(m_ProjectFile.parent_path().u8string().c_str());
        ImGui::PopStyleColor();
        ImGui::Dummy({0.0f, Px(EditorTheme::Space4)});

        if (!failed)
        {
            // The progress bar of the progress popup: an inset track with the accent fill.
            auto*        draw = ImGui::GetWindowDrawList();
            const float  barH = Px(4.0f);
            const ImVec2 a    = ImGui::GetCursorScreenPos();
            const ImVec2 b {a.x + width, a.y + barH};
            draw->AddRectFilled(a, b, ImGui::GetColorU32(theme.Inset), barH * 0.5f);
            if (const float done = m_Startup.Progress(); done > 0.0f)
                draw->AddRectFilled(a, {a.x + width * done, b.y}, ImGui::GetColorU32(theme.Accent), barH * 0.5f);
            ImGui::Dummy({width, barH});
            ImGui::Dummy({0.0f, Px(EditorTheme::Space1)});
            ImGui::PushStyleColor(ImGuiCol_Text, theme.TextDim);
            const std::string step    = m_Startup.CurrentLabel() + "\xE2\x80\xA6";
            const std::string percent = m_OpeningProject.valid() ?
                                            std::to_string(m_ScanProgress.Completed.load()) + " / " +
                                                std::to_string(m_ScanProgress.Total.load()) :
                                            std::to_string(int(m_Startup.Progress() * 100.0f + 0.5f)) + "%";
            const ImVec2      row     = ImGui::GetCursorScreenPos();
            ImGui::TextUnformatted(step.c_str());
            ImGui::SameLine();
            ImGui::SetCursorScreenPos({left + width - ImGui::CalcTextSize(percent.c_str()).x, row.y});
            ImGui::TextUnformatted(percent.c_str());
            ImGui::PopStyleColor();
        }
        else
        {
            ImGui::PushStyleColor(ImGuiCol_Text, theme.Danger);
            ImGui::TextUnformatted(ICON_FA_TRIANGLE_EXCLAMATION "  The project could not be opened");
            ImGui::PopStyleColor();
            ImGui::Dummy({0.0f, Px(EditorTheme::Space1)});
            ImGui::TextUnformatted(m_Startup.Error().c_str());
            ImGui::Dummy({0.0f, Px(EditorTheme::Space4)});
            ImGui::BeginDisabled(m_LeavingStartup);
            ImGui::PushStyleColor(ImGuiCol_Button, theme.Accent);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme.AccentHover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme.AccentPressed);
            if (ImGui::Button(ICON_FA_ARROW_LEFT "  Back to projects"))
                BackToProjects();
            ImGui::PopStyleColor(3);
            ImGui::EndDisabled();
            if (!m_BackError.empty())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, theme.Danger);
                ImGui::TextUnformatted(m_BackError.c_str());
                ImGui::PopStyleColor();
            }
        }
        ImGui::PopTextWrapPos();
        ImGui::EndGroup();
        ImGui::End();

        // The next stage runs after this frame is shown, so the label names the work in progress.
        if (m_OpeningProject.valid() && m_OpeningProject.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return;
        if (m_Startup.Running() && !m_StartupStepQueued)
        {
            m_StartupStepQueued = true;
            Application::Get().SubmitPostFrame([this] {
                m_StartupStepQueued = false;
                m_Startup.RunNext();
                if (m_Startup.Failed())
                    Application::Get().SetExitCode(1);
                if (m_Startup.Finished())
                    CORE_INFO("Editor started: {}", m_ProjectFile.u8string());
            });
        }
    }

    void EditorLayer::BackToProjects()
    {
        if (m_LeavingStartup)
            return;
        auto& app = Application::Get();
        if (m_LeaveProject && EditorProcess::OpensInProcess() &&
            EditorProcess::HubExecutable(KansFileSystem::GetExecutableDirectory()).empty())
        {
            // After the frame: replacing this layer deletes it.
            m_LeavingStartup = true;
            app.SubmitPostFrame([open = m_LeaveProject, this] { open(this, false); });
            return;
        }
        if (auto error = EditorProcess::LaunchHub())
        {
            m_BackError = *error;
            return;
        }
        m_LeavingStartup = true;
        app.Close();
    }

    void EditorLayer::TickAutosave(bool beforePlay)
    {
        if (!m_Autosave || !m_Recovery.empty())
            return;
        const auto& preferences = m_Preferences.Get();
        m_Autosave->Enabled     = preferences.Autosave;
        m_Autosave->Every       = preferences.AutosaveMinutes;
        m_Autosave->Copies      = preferences.AutosaveCopies;
        const bool busy = ImGui::IsAnyItemActive() || ImGui::IsAnyMouseDown() || m_ViewportPanel.IsGizmoDragging() ||
                          m_ViewportPanel.GetClothPaint().Session().InStroke() || m_Question ||
                          ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup) || m_Unsaved.Asking() ||
                          m_Unsaved.WaitingForSaveAs() || m_SceneDialog != SceneDialog::None ||
                          m_SceneFileDialog.IsOpen() || m_OpeningScene || m_SceneOpen.IsOpening();
        m_Autosave->Tick(busy, beforePlay, [this] {
            AutosaveBatch batch;
            for (auto& document : DirtyDocuments())
                document.Capture(batch);
            return batch;
        });
        m_Panels.Autosaved = m_Autosave->LastSaved != Autosave::Clock::time_point {} &&
                             Autosave::Clock::now() - m_Autosave->LastSaved < std::chrono::seconds(3);
        if (!m_Autosave->Error.empty() && !m_AutosaveErrorShown)
            Record(AssetError {AssetErrorCode::IoError, "Autosave failed. " + m_Autosave->Error});
        m_AutosaveErrorShown = !m_Autosave->Error.empty();
    }

    void EditorLayer::CommitSceneEdits()
    {
        if (!m_ActiveScene || PlayingHere())
            return;
        m_TimelinePanel.StopPreview();
        // An active property drag may have changed the scene without releasing a key or button.
        m_History.Record(*m_ActiveScene);
        m_EditPending = false;
    }

    void EditorLayer::TrackSceneEdits()
    {
        const bool assigned = m_PropertiesPanel.ConsumeDeferredEdit();
        if (!m_ActiveScene)
            return;
        // Changes made while playing are discarded on stop, not recorded.
        if (PlayingHere())
        {
            m_EditPending = false;
            return;
        }
        // Edits come from user input; record once the interaction has ended
        // (drags released, text fields left, gizmo let go), so one drag is one step.
        m_EditPending |= m_TimelinePanel.ApplyPendingPlayers() || assigned;
        const ImGuiIO& io = ImGui::GetIO();
        for (int button = 0; button < IM_ARRAYSIZE(io.MouseReleased); ++button)
            m_EditPending |= io.MouseReleased[button];
        for (int key = ImGuiKey_NamedKey_BEGIN; key < ImGuiKey_NamedKey_END && !m_EditPending; ++key)
            m_EditPending |= ImGui::IsKeyReleased(ImGuiKey(key));
        m_TimelinePanel.CaptureEdits(ImGui::IsAnyItemActive() || m_ViewportPanel.IsGizmoDragging() || ImGui::IsAnyMouseDown());
        // A timeline preview changes the scene temporarily; it is not an edit.
        if (m_EditPending && !m_TimelinePanel.IsPreviewing() && !ImGui::IsAnyItemActive() && !m_ViewportPanel.IsGizmoDragging() &&
            !ImGui::IsAnyMouseDown())
        {
            if (m_TimelinePanel.IsPlaying())
            {
                // File-only playback has no scene state to restore.
                m_History.Record(*m_ActiveScene);
                m_EditPending = false;
            }
            else
                CommitSceneEdits();
        }
    }

    VfxSystemEditing::SystemDocument* EditorLayer::ViewportVfxDocument()
    {
        Entity selected = m_HierarchyPanel.GetSelected();
        if (!selected || !selected.HasComponent<ParticleSystemComponent>() || m_VfxSceneHandles.IsDragging())
            return nullptr;
        const auto* choice = m_VfxSceneHandles.Find(selected.GetUUID());
        if (!choice || !choice->Edit)
            return nullptr;
        // Only an open system editor's document: its undo, dirty marker and Save.
        const auto source = m_VfxSceneHandles.Resolve(selected.GetComponent<ParticleSystemComponent>().System, false);
        return source.Editor ? source.Document : nullptr;
    }

    void EditorLayer::UndoScene(int steps, bool routed)
    {
        if (!m_ActiveScene || PlayingHere())
            return;
        CommitSceneEdits();
        // With a VFX asset edited in the viewport, the newer of its step and the scene's goes first.
        auto* asset = routed ? ViewportVfxDocument() : nullptr;
        for (int i = 0; i < steps; ++i)
        {
            if (UndoRouting::Undo(m_History, *m_ActiveScene, asset) == UndoRouting::Target::None)
            {
                if (m_History.CanUndo() && !m_History.Refusal().empty())
                    m_SceneFileError = m_History.Refusal();
                break;
            }
        }
    }

    void EditorLayer::RedoScene(int steps, bool routed)
    {
        if (!m_ActiveScene || PlayingHere())
            return;
        CommitSceneEdits();
        auto* asset = routed ? ViewportVfxDocument() : nullptr;
        for (int i = 0; i < steps; ++i)
        {
            if (UndoRouting::Redo(m_History, *m_ActiveScene, asset) == UndoRouting::Target::None)
            {
                if (m_History.CanRedo() && !m_History.Refusal().empty())
                    m_SceneFileError = m_History.Refusal();
                break;
            }
        }
    }

    void EditorLayer::HandleShortcuts()
    {
        if (m_GameInput.Owned || m_Unsaved.Asking() || m_Unsaved.WaitingForSaveAs())
            return;
        const ImGuiIO& io = ImGui::GetIO();
        if (io.WantTextInput)
            return;
        // The asset editors have their own undo, redo and save while they have focus.
        const bool others =
            m_RenderTexturePanel.HasFocus() ||
            m_MaterialParameterCollectionPanel.HasFocus() || m_PhysicsMaterialPanel.HasFocus() ||
            m_AudioMixerPanel.HasFocus() || m_AudioAttenuationPanel.HasFocus() ||
            m_MusicSetPanel.HasFocus() || m_ActionMarkersPanel.HasFocus() || m_TimelinePanel.HasFocus();
        // The asset editors first (a separate window or an asset's major tab with the keyboard: Ctrl+S, Ctrl+Z, Ctrl+Y
        // and Ctrl+Space act on its document and layout, not the scene).
        const auto route    = MainWindowCommands::RouteAssetShortcuts(m_MajorTabs, AssetEditors(), others);
        const bool material = route.OwnsKeys;
        // Cloth painting has its own stroke undo and saves the .cloth file.
        if (io.KeyCtrl && m_ViewportPanel.IsPaintingCloth() && !material && m_ActiveScene)
        {
            auto& paint = m_ViewportPanel.GetClothPaint();
            if (ImGui::IsKeyPressed(ImGuiKey_S, false) && !io.KeyShift)
                paint.Save();
            else if (ImGui::IsKeyPressed(ImGuiKey_Z, true))
                io.KeyShift ? paint.Redo(*m_ActiveScene) : paint.Undo(*m_ActiveScene);
            else if (ImGui::IsKeyPressed(ImGuiKey_Y, true))
                paint.Redo(*m_ActiveScene);
            if (ImGui::IsKeyPressed(ImGuiKey_S, false) || ImGui::IsKeyPressed(ImGuiKey_Z, false) ||
                ImGui::IsKeyPressed(ImGuiKey_Y, false) || ImGui::IsKeyDown(ImGuiKey_S) || ImGui::IsKeyDown(ImGuiKey_Z) ||
                ImGui::IsKeyDown(ImGuiKey_Y))
                return;
        }
        // A transform in progress (gizmo, handle or modal G/R/S, where Ctrl toggles snapping) holds
        // the keys (the viewport's DragCapture gate): it ends before the scene can be saved, replaced,
        // undone or played.
        const DragCapture capture = m_ViewportPanel.Capture();
        MainWindowCommands::SceneCommands commands;
        commands.NewScene    = [this] { ConfirmDiscard("creating a new scene", [this] { Record(NewScene()); }); };
        commands.OpenScene   = [this] { ConfirmDiscard("opening another scene", [this] { m_SceneDialog = SceneDialog::Open; }); };
        commands.SaveScene   = [this] { SaveCurrentScene(); };
        commands.SaveSceneAs = [this] { if (!m_EditingPrefab) m_SceneDialog = SceneDialog::Save; };
        commands.UndoScene   = [this] { if (m_TimelinePanel.IsAutoKeying()) m_TimelinePanel.Undo(); else UndoScene(); };
        commands.RedoScene   = [this] { if (m_TimelinePanel.IsAutoKeying()) m_TimelinePanel.Redo(); else RedoScene(); };
        commands.StartPlay   = [this] { StartPlay(); };
        commands.StopPlay    = [this] { StopPlay(); };
        commands.TogglePause = [this] { TogglePause(); };
        commands.Playing     = [this] { return m_Play.IsActive(); };
        commands.CaptureActive = capture.Active();
        commands.Captured      = [&capture, &io](ImGuiKey key) { return capture.Captures(key, io.KeyCtrl); };
        MainWindowCommands::RouteSceneShortcuts(route, m_Panels, commands);
    }

    // ------------------------------------------------------------------ play mode

    bool EditorLayer::ShowLevel()
    {
        if (!SwitchSceneTab({}))
            return false;
        m_MajorTabs.ActivateScene();
        return true;
    }

#ifdef _WIN32
    std::string EditorLayer::ExportBlock()
    {
        if (m_Export.Busy())
            return "An export is already running";
        if (!m_AssetImports || m_ProjectFile.empty())
            return "Open a project";
        if (m_Play.IsActive() || m_WaitingPlay || m_Scripts.WaitingForPlay())
            return "Stop Play before exporting";
        if (m_TestStep)
            return "Finish or cancel tests before exporting";
        if (m_Scripts.Building() || m_ProbeBake.Progress)
            return "Wait for the build to finish";
        if (m_SceneOpen.IsOpening() || m_OpeningScene)
            return "Wait for the scene to open";
        if (!m_Recovery.empty() || m_Question || m_Unsaved.Asking() || m_Unsaved.WaitingForSaveAs())
            return "Finish the open dialog";
        if (auto error = m_AssetImports->CheckIdle())
            return error->Message;
        return {};
    }

    void EditorLayer::RequestExport()
    {
        if (auto reason = ExportBlock(); !reason.empty())
        {
            m_SceneFileError = reason;
            return;
        }
        CommitSceneEdits();
        auto documents = DirtyDocuments();
        for (auto& document : documents)
            document.RequireSave = true;
        ConfirmListed(std::move(documents), "exporting the game", [this, file = m_ProjectFile] {
            m_Export.Waiting = file;
            PumpExport();
        });
    }

    void EditorLayer::ResolveExportClose(bool accept)
    {
        auto close = std::exchange(m_AfterExport, {});
        auto what  = std::exchange(m_ExportCloseReason, {});
        if (!accept)
            return;
        m_Export.Cancel();
        // Drain the worker before resuming the normal unsaved-document checks.
        m_AfterExport = [this, what, close] {
            if (RequestClose(what, close))
                close();
        };
    }

    void EditorLayer::PumpExport()
    {
        if (m_AfterExport && m_ExportCloseReason.empty() && !m_Export.Busy())
        {
            std::exchange(m_AfterExport, {})();
            return;
        }
        if (m_Export.Waiting.empty())
            return;
        if (m_Export.Waiting != m_ProjectFile || m_Export.Waiting != m_Export.File || !m_AssetImports)
        {
            m_Export.Waiting.clear();
            m_SceneFileError = m_Export.Status = "Project changed before export";
            return;
        }
        const auto snapshot = m_AssetImports->GetSnapshot();
        if (auto* job = std::get_if<EditorAssetImportSnapshot>(&snapshot);
            job && job->State == EditorAssetImportState::Building)
            return;
        auto file      = std::exchange(m_Export.Waiting, {});
        m_Export.Block = ExportBlock();
        if (!m_Export.Block.empty() || !DirtyDocuments().empty())
        {
            m_SceneFileError = m_Export.Status =
                m_Export.Block.empty() ? "Save changes before exporting" : m_Export.Block;
            return;
        }
        m_Export.Start(*m_AssetImports, m_Progress, [this, file] {
            if (file != m_ProjectFile)
                throw std::runtime_error("Project changed during export");
            return ExportEditorState {
                m_Play.IsActive(), bool(m_TestStep), m_Scripts.Building(), !DirtyDocuments().empty()};
        });
        if (!m_Export.Task)
            m_SceneFileError = m_Export.Status;
    }

    void EditorLayer::LocateExportIssue(const std::string& message)
    {
        if (!m_Export.Result)
            return;
        const auto& targets = m_Export.Result->Targets;
        auto        found   = targets.find(message);
        if (found == targets.end())
        {
            m_Export.Status = "No matching object or asset in this project";
            return;
        }
        const auto& target = found->second;
        if (m_ActiveScene && target.File == m_ScenePath.lexically_normal() && !target.Entity.empty())
        {
            uint64_t    id     = 0;
            const auto& text   = target.Entity;
            const auto  parsed = std::from_chars(text.data(), text.data() + text.size(), id);
            if (parsed.ec == std::errc {} && parsed.ptr == text.data() + text.size())
                if (auto entity = m_ActiveScene->GetEntityByUUID(UUID(id)))
                {
                    m_HierarchyPanel.SetSelected(entity);
                    m_Panels.Open(PanelID::Hierarchy);
                    return;
                }
        }
        m_Panels.Open(PanelID::ContentBrowser);
        m_ContentBrowserPanel.Reveal(target.File);
    }

    void EditorLayer::DrawExportGame()
    {
        if (ImGui::IsWindowAppearing() && !ImGui::IsWindowDocked() &&
            !ImGui::FindWindowSettingsByID(ImGui::GetCurrentWindow()->ID))
            ImGui::SetWindowSize({EditorTheme::Px(660), EditorTheme::Px(640)});
        if (!m_Export.Busy() && m_Export.File != m_ProjectFile)
            m_Export.Bind(m_ProjectFile, m_AssetImports.get());
        m_Export.Block = ExportBlock();
        auto action    = m_Export.Draw();
        if (action == ExportGamePanel::Action::Export)
            RequestExport();
        if (action == ExportGamePanel::Action::Locate)
            LocateExportIssue(m_Export.Issue);
        if (action == ExportGamePanel::Action::Close)
            m_Panels.Close(PanelID::ExportGame);
        if (action == ExportGamePanel::Action::Settings || action == ExportGamePanel::Action::Include)
        {
            m_ProjectSettingsPanel.ShowPage(action == ExportGamePanel::Action::Settings ?
                                                ProjectSettingsPanel::Page::Game :
                                                ProjectSettingsPanel::Page::Export);
            m_Panels.Open(PanelID::ProjectSettings);
        }
    }
#endif

    void EditorLayer::StartPlay()
    {
#ifdef _WIN32
        if (m_Export.Busy())
        {
            m_SceneFileError = "Finish or cancel the game export first";
            return;
        }
#endif
        if (m_EditingPrefab && !ShowLevel())
            return;
        if (m_TestStep)
        {
            m_SceneFileError = "Finish or cancel tests before playing";
            return;
        }
        if (!m_Play.IsActive() && !m_Scripts.RequestPlay())
        {
            if (!m_Scripts.WaitingForPlay() && !m_Scripts.Building() && !m_Scripts.FirstError.empty())
            {
                CORE_ERROR("Play blocked by {}", m_Scripts.FirstError);
                m_Panels.ShowDrawer(PanelID::Console);
            }
            return;
        }
        if (!m_ActiveScene || (!m_Play.IsActive() && WaitForSceneImports(false)))
            return;
        if (m_Play.IsActive())
            BeginPlay();
        else
            ConfirmDocuments("starting Play", [this] { BeginPlay(); }, PanelID::Viewport);
    }

    void EditorLayer::BeginPlay()
    {
        if (m_EditingPrefab && !ShowLevel())
            return;
        if (!m_Play.IsActive() && !FinishClothPaint())
            return;
        m_TimelinePanel.StopPreview();
        m_AudioPreview.Stop();         // The scene's own sources take over.
        m_AudioEvents.StopAuditions();
        m_MusicSetPanel.StopPreview();
        m_VideoPreview.End();          // Before the runtime starts: the players start over from their clock.
        m_MajorTabs.ActivateScene();   // Play shows the scene (Stop leaves it there).
        if (!m_Play.IsActive())
        {
            SecondaryMotionEditing::SetPreview(*m_ActiveScene, false);
            // Pending edits become a step first; play itself is not recorded.
            m_History.Record(*m_ActiveScene);
            m_EditPending = false;
            TickAutosave(true);
            // SceneManager.Load paths are relative to the project root.
            std::error_code error;
            m_Play.SetInitialScene(m_ScenePath);
            m_Play.SetProjectRoot(m_AssetImports ? m_AssetImports->GetConfig().RootDirectory : std::filesystem::current_path(error));
            if (m_AssetImports)
                m_Play.SetAssetImport([this](const std::vector<AssetID>& missing) {
                    auto required = m_SceneAssetImports.Require(*m_AssetImports, missing);
                    return ScenePlaySession::ImportState {required.Item, std::move(required.Error)};
                });
        }
        const bool starting = !m_Play.IsActive();
        if (starting && !m_TimelinePanel.RememberEditScene(*m_ActiveScene))
        {
            m_Panels.Open(PanelID::Timeline);
            return Record(AssetError {AssetErrorCode::InvalidData, m_TimelinePanel.GetStatus()});
        }
        m_Play.Play(*m_ActiveScene);
        if (starting && m_Play.IsActive())
            m_TimelinePanel.PlayStarted();
        else if (starting)
            m_TimelinePanel.PlayFailed();
        m_PropertiesPanel.SetPlaying(m_Play.IsActive());
        if (!m_Play.IsActive() && !m_Play.GetLastUpdateError().empty())
            m_PlayErrorNotification = true;
        // Play options: in the selected (docked) viewport, or in a New Editor Window at the
        // preferences' resolution (0 x 0: the desktop's), centred or at its left and top.
        if (starting && m_Play.IsActive() && m_Preferences.Get().Mode == PlayMode::NewEditorWindow)
        {
            const ImGuiPlatformMonitor* monitor = ImGui::GetViewportPlatformMonitor(ImGui::GetMainViewport());
            const glm::ivec2 desktopPosition = monitor ? glm::ivec2(monitor->WorkPos.x, monitor->WorkPos.y) : glm::ivec2(0);
            const glm::uvec2 desktopSize =
                monitor ? glm::uvec2(monitor->MainSize.x, monitor->MainSize.y) :
                          glm::uvec2(ImGui::GetMainViewport()->Size.x, ImGui::GetMainViewport()->Size.y);
            m_PlayWindow.Open(PlacePlayWindow(m_Preferences.Get(), desktopPosition, desktopSize));
        }
        m_FocusGame = m_Play.IsActive() && !m_PlayWindow.IsOpen();
    }

    bool EditorLayer::WaitForSceneImports(bool simulate)
    {
        if (m_WaitingPlay)
        {
            CancelWaitingPlay();
            return true;
        }
        const size_t pending = m_AssetImports ? m_SceneAssetImports.PendingOfScene(*m_AssetImports) : 0;
        if (!pending)
            return false;
        auto& waiting    = m_WaitingPlay.emplace();
        waiting.Owner    = m_ActiveScene;
        waiting.Simulate = simulate;
        waiting.Total    = waiting.Pending = pending;
        waiting.Progress = m_Progress.Begin(EditorProgressCategory::Import,
                                            simulate ? "Simulate waits for the assets of the scene" :
                                                       "Play waits for the assets of the scene",
                                            [this] { CancelWaitingPlay(); });
        return true;
    }

    void EditorLayer::CancelWaitingPlay()
    {
        if (!m_WaitingPlay)
            return;
        m_Progress.Finish(m_WaitingPlay->Progress, EditorProgressState::Cancelled);
        m_WaitingPlay.reset();
    }

    void EditorLayer::PumpWaitingPlay()
    {
        if (!m_WaitingPlay)
            return;
        auto& waiting = *m_WaitingPlay;
        if (!m_AssetImports || m_Play.IsActive() || waiting.Owner.lock() != m_ActiveScene)
            return CancelWaitingPlay();
        const size_t pending = m_SceneAssetImports.PendingOfScene(*m_AssetImports);
        waiting.Pending      = pending;
        waiting.Total        = std::max(waiting.Total, pending);
        m_Progress.Update(waiting.Progress,
                          std::to_string(pending) + (pending == 1 ? " file left" : " files left"),
                          waiting.Total - pending,
                          waiting.Total);
        if (pending)
            return;
        m_Progress.Finish(waiting.Progress, EditorProgressState::Succeeded);
        const bool simulate = waiting.Simulate;
        m_WaitingPlay.reset();
        simulate ? StartSimulate() : StartPlay();
    }

    void EditorLayer::OpenEditorPreferences(EditorPreferencesPanel::Page page)
    {
        m_PreferencesPanel.ShowPage(page);
        m_Panels.Open(PanelID::EditorPreferences);
    }

    ImTextureID EditorLayer::RenderPlayWindow(glm::uvec2 size)
    {
        if (!m_ActiveScene || !m_Viewport)
            return {};
        if (!m_GameClient)
        {
            m_GameClient = CreateScope<ViewportClient>();
            m_GameClient->SetAssetManager(m_Assets.get());
            if (m_AssetImports)
                m_AssetImports->GetPluginHost().InstallRenderFeatures(m_GameClient->GetFeatures());
        }
        if (m_GameClient->GetScene() != m_ActiveScene)
        {
            m_GameClient->SetScene(m_ActiveScene);
            m_GameClient->PrepareEnvironment();
        }
        m_GameClient->SetQuality(m_Viewport->GetQuality());
        m_GameClient->GetDynamicResolution() = m_Viewport->GetDynamicResolution();
        // The game renders at exactly the window's size; the scene's cameras take its aspect.
        m_GameClient->Resize(size);
        m_ActiveScene->OnViewportResize(size.x, size.y);
        if (!m_GameClient->RenderGame())
            m_GameClient->RenderEditor(m_ViewportPanel.GetCamera(), "Game window (no camera)");
        return static_cast<ImTextureID>(m_GameClient->GetOutput());
    }

    UIDesignerPanel::SceneImage EditorLayer::RenderUIDesignerScene(const Ref<Scene>& scene, glm::uvec2 size)
    {
        if (!scene || !m_Viewport || !m_Assets)
            return {};
        if (!m_UIDesignerScene)
        {
            m_UIDesignerScene = CreateScope<ViewportClient>();
            m_UIDesignerScene->SetAssetManager(m_Assets.get());
            if (m_AssetImports)
                m_AssetImports->GetPluginHost().InstallRenderFeatures(m_UIDesignerScene->GetFeatures());
        }
        if (m_UIDesignerScene->GetScene() != scene)
        {
            m_UIDesignerScene->SetScene(scene);
            m_UIDesignerScene->PrepareEnvironment();
        }
        m_UIDesignerScene->SetQuality(m_Viewport->GetQuality());
        m_UIDesignerScene->Resize(size);
        if (!m_UIDesignerScene->RenderGameBackdrop())
            return {};
        return {m_UIDesignerScene->GetBackdropTexture(), !m_UIDesignerScene->IsWaitingForAssets()};
    }

    void EditorLayer::DrawPlayWindow()
    {
        if (!m_PlayWindow.IsOpen())
            return;
        // The titlebar names the project and the scene, as the main window's.
        m_PlayWindow.SetSubtitle(m_ProjectName + "  \xC2\xB7  " +
                                 (m_ScenePath.empty() ? std::string("Untitled scene") : m_ScenePath.filename().u8string()));
        if (!m_PlayWindow.Draw([this](glm::uvec2 size) {
                const auto output = RenderPlayWindow(size);
                if (output && m_GameClient->GetRenderError().Message().empty())
                    return output;
                const auto&  image = m_PlayWindow.GetImage();
                const ImVec2 start {image.Position.x, image.Position.y};
                const ImVec2 end {start.x + image.Size.x, start.y + image.Size.y};
                const auto&  theme = EditorTheme::Colors();
                auto*        draw  = ImGui::GetWindowDrawList();
                draw->AddRectFilled(start, end, ImGui::GetColorU32(theme.Panel));
                draw->PushClipRect(start, end, true);
                draw->AddText({start.x + EditorTheme::Px(8), start.y + EditorTheme::Px(8)},
                              ImGui::GetColorU32(theme.Text),
                              "Game view unavailable. Retrying...");
                draw->PopClipRect();
                return ImTextureID {};
            }))
        {
            // Closing the window stops Play.
            StopPlay();
            ClosePlayWindow();
            return;
        }
        // The game's keys, buttons and pointer come from the window it plays in.
        const ImGuiViewport* viewport = m_PlayWindow.GetViewport();
        Input::SetGameWindow(viewport && viewport != ImGui::GetMainViewport() ? viewport->PlatformHandle : nullptr);
    }

    void EditorLayer::ClosePlayWindow()
    {
        m_PlayWindow.Close();
        Input::SetGameWindow(nullptr);
        m_GameClient.reset();
        m_ViewportPanel.SetGameInOwnWindow(false);
    }

    void EditorLayer::StartSimulate()
    {
#ifdef _WIN32
        if (m_Export.Busy())
        {
            m_SceneFileError = "Finish or cancel the game export first";
            return;
        }
#endif
        if (m_EditingPrefab && !ShowLevel())
            return;
        if (m_TestStep)
        {
            m_SceneFileError = "Finish or cancel tests before simulation";
            return;
        }
        if (!m_ActiveScene || m_Play.IsActive() || WaitForSceneImports(true))
            return;
        ConfirmDocuments("starting simulation", [this] { BeginSimulate(); }, PanelID::Viewport);
    }

    void EditorLayer::BeginSimulate()
    {
        if (m_EditingPrefab && !ShowLevel())
            return;
        if (!FinishClothPaint())
            return;
        m_TimelinePanel.StopPreview();
        m_AudioPreview.Stop();
        m_AudioEvents.StopAuditions();
        m_MusicSetPanel.StopPreview();
        m_VideoPreview.End();
        m_MajorTabs.ActivateScene(); // Simulate runs in the scene's viewport.
        SecondaryMotionEditing::SetPreview(*m_ActiveScene, false);
        m_History.Record(*m_ActiveScene);
        m_EditPending = false;
        TickAutosave(true);
        m_Play.Simulate(*m_ActiveScene);
        m_PropertiesPanel.SetPlaying(m_Play.IsActive());
        if (!m_Play.IsActive() && !m_Play.GetLastUpdateError().empty())
            m_PlayErrorNotification = true;
    }

    void EditorLayer::StopPlay()
    {
        if (m_EditingPrefab && !ShowLevel())
            return;
        if (!m_ActiveScene || !m_Play.IsActive())
            return;
        m_TimelinePanel.EndTake("Play stopped.");
        // Restoring keeps UUIDs, so the selection can be found again.
        const UUID selected = m_HierarchyPanel.GetSelected() ? m_HierarchyPanel.GetSelected().GetUUID() : UUID(0);
        if (m_PlayWindow.IsOpen())
            ClosePlayWindow();
        if (m_GameInput.Owned)
            ReleaseGameInput();
        m_Play.Stop(*m_ActiveScene);
        m_HierarchyPanel.SetSelected(selected ? m_ActiveScene->GetEntityByUUID(selected) : Entity {});
        AssignPendingRagdolls(); // Ragdolls published during Play, given in the restored scene.
        m_Controllers.Assign(m_ActiveScene, !PlayingHere(), m_History);
        ResumePendingEdits();
    }

    void EditorLayer::ResumePendingEdits()
    {
        // Publication may have happened while the runtime owned the scene. Only write to
        // the restored edit scene. Later publications use the normal import completion path.
        m_PropertiesPanel.SetPlaying(false);
        AssignPendingSlotInstances();
        AssignPendingCloth();
        AssignPendingVideoTargets();
        if (m_PendingPlacement || !m_PendingAudio.empty())
        {
            PlacePendingModel();
            PlacePendingAudio();
            m_History.Record(*m_ActiveScene);
        }
    }

    void EditorLayer::TogglePause()
    {
        // The transport shows the level's paused state while a prefab is open.
        // Let the requested command decide whether to resume it.
        if (m_EditingPrefab)
            m_ResumeLevel = false;
        if (m_EditingPrefab && !ShowLevel())
            return;
        if (!m_ActiveScene || !m_Play.IsActive())
            return;
        if (m_Play.GetState() == ScenePlaySession::State::Paused)
        {
            m_Play.Play(*m_ActiveScene);
            m_FocusGame = true;
        }
        else
        {
            m_Play.Pause();
            if (m_GameInput.Owned)
                ReleaseGameInput();
        }
    }

    float EditorLayer::DrawPlayControls(ImVec2 position)
    {
        using State = ScenePlaySession::State;
        const State state = m_Play.GetState();
        float       right = position.x;
        // While Play waits for imports its button stops the waiting.
        const bool waiting = m_WaitingPlay && !m_WaitingPlay->Simulate;
        switch (Widgets::TransportControls(position, state != State::Edit || waiting, state == State::Paused, &right))
        {
            case Widgets::Transport::PlayStop:
                if (state == State::Edit)
                    StartPlay();
                else
                    StopPlay();
                break;
            case Widgets::Transport::Pause:
                TogglePause();
                break;
            case Widgets::Transport::Step:
                m_ResumeLevel = false;
                if (ShowLevel())
                    m_Play.Step();
                break;
            case Widgets::Transport::None:
                break;
        }
        // Simulate (as in Unreal): physics, animation and timelines run without scripts, from
        // the edit state that Stop restores. Selection and editing stay available.
        const bool simulating = m_Play.IsSimulating() || (m_WaitingPlay && m_WaitingPlay->Simulate);
        right                 = Widgets::Pill({right + EditorTheme::Px(EditorTheme::Space2), position.y}, [&] {
            const char* tip = simulating           ? "Stop simulating and restore the scene" :
                              state == State::Edit ? "Simulate: run physics without scripts" :
                                                     "Stop playing to simulate";
            if (ToolButton("##Simulate", ICON_FA_ATOM, tip, simulating, state == State::Edit || simulating))
            {
                if (m_Play.IsSimulating())
                    StopPlay();
                else
                    StartSimulate();
            }
        });
        // Play options: where Play runs (remembered per user, Editor Preferences > Play).
        right = Widgets::Pill({right + EditorTheme::Px(EditorTheme::Space2), position.y}, [&] {
            if (ToolButton("##PlayOptions", ICON_FA_ELLIPSIS_VERTICAL, "Play options"))
                ImGui::OpenPopup("##PlayOptionsMenu");
            if (ImGui::BeginPopup("##PlayOptionsMenu"))
            {
                Widgets::PushMenuStyle();
                auto       preferences = m_Preferences.Get();
                const auto mode        = preferences.Mode;
                EditorMenus::DrawSections(EditorMenus::PlayOptions().Sections, [&](const EditorMenus::Entry& entry) {
                    const auto choice = entry.Id == EditorMenus::Item::PlayNewEditorWindow ? PlayMode::NewEditorWindow :
                                                                                             PlayMode::SelectedViewport;
                    if (EditorMenus::DrawItem(entry, mode == choice))
                        preferences.Mode = choice;
                });
                if (preferences.Mode != mode)
                {
                    m_Preferences.Set(preferences);
                    (void)m_Preferences.Flush(); // A failed write keeps the choice for this session.
                }
                Widgets::PopMenuStyle();
                ImGui::EndPopup();
            }
        });
        return right;
    }

    // ------------------------------------------------------------------ menu bar and main toolbar

    void EditorLayer::DrawProjectMenu()
    {
        const auto* file = EditorMenus::FindMainMenu("File");
        for (const auto& section : file->Sections)
            if (section.Title && std::strcmp(section.Title, "Project") == 0)
                for (const auto& entry : section.Entries)
                {
                    ImGui::PushID(int(entry.Id));
                    DrawMainMenuItem(entry);
                    ImGui::PopID();
                }
    }

    void EditorLayer::DrawRecentProjects(const EditorMenus::Entry& entry)
    {
        const auto openBrowser = [this](ProjectBrowser::Page page) -> ProjectBrowser& {
            return m_ProjectBrowser.Open(page, (KansFileSystem::GetResoucesFolder() / ".." / "Templates").lexically_normal());
        };
        if (!Widgets::BeginIconMenu(entry.Icon, entry.Label))
            return;
        const int frame = ImGui::GetFrameCount();
        if (m_RecentFrame + 1 != frame)
        {
            m_RecentMenu.clear();
            m_RecentError.clear();
            RecentProjects recent(RecentProjects::DefaultStorageFile());
            if (auto error = recent.Load())
                m_RecentError = error->Message;
            std::error_code ec;
            const auto      current = std::filesystem::weakly_canonical(m_ProjectFile, ec);
            for (const auto& project : recent.Entries())
            {
                if (project.ProjectFile == current)
                    continue;
                m_RecentMenu.emplace_back(project, RecentProjects::Exists(project));
                if (m_RecentMenu.size() == 10)
                    break;
            }
        }
        m_RecentFrame = frame;
        for (const auto& [project, exists] : m_RecentMenu)
        {
            if (ImGui::MenuItem(project.Name.c_str(), nullptr, false, exists))
                SwitchProject(project.ProjectFile);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s%s", project.ProjectFile.u8string().c_str(), exists ? "" : "\n(missing)");
        }
        if (!m_RecentError.empty())
            ImGui::TextDisabled("%s", m_RecentError.c_str());
        else if (m_RecentMenu.empty())
            ImGui::TextDisabled("No other recent projects");
        ImGui::Separator();
        if (ImGui::MenuItem("Show All..."))
            openBrowser(ProjectBrowser::Page::Recent);
        Widgets::EndMenu();
    }

    void EditorLayer::DrawMainMenuItem(const EditorMenus::Entry& entry)
    {
        using EditorMenus::DrawItem;
        using EditorMenus::Item;
        if (entry.EditorKind)
        {
            if (DrawItem(entry))
                m_MajorTabs.ShowEditor(entry.EditorKind);
            return;
        }
        const auto openBrowser = [this](ProjectBrowser::Page page) -> ProjectBrowser& {
            return m_ProjectBrowser.Open(page, (KansFileSystem::GetResoucesFolder() / ".." / "Templates").lexically_normal());
        };
        switch (entry.Id)
        {
            // File.
            case Item::NewScene:
                if (DrawItem(entry))
                    ConfirmDiscard("creating a new scene", [this] { Record(NewScene()); });
                break;
            case Item::OpenScene:
                if (DrawItem(entry))
                    ConfirmDiscard("opening another scene", [this] { m_SceneDialog = SceneDialog::Open; });
                break;
            case Item::SaveScene:
                if (auto* prefab = CurrentPrefab())
                {
                    if (ImGui::MenuItem("Save Prefab", "Ctrl+S"))
                        prefab->Save();
                    if (ImGui::MenuItem("Save All Prefabs"))
                        m_Prefabs.SaveAll();
                    if (ImGui::MenuItem("Revert Prefab"))
                        prefab->Revert();
                }
                else if (DrawItem(entry, false, !m_Play.IsActive()))
                    SaveCurrentScene();
                break;
            case Item::BakeReflectionProbes:
                if (DrawItem(entry, false, BakeProbes(0,false))) BakeProbes(0,true);
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                {
                    if (m_Play.IsActive()) ImGui::SetTooltip("Stop playing before baking lighting.");
                    else if (m_ScenePath.empty()) ImGui::SetTooltip("Save the scene before baking lighting.");
                    else if (!BakeProbes(0,false)) ImGui::SetTooltip("Lighting is unavailable or a bake is running.");
                }
                break;
            case Item::SaveSceneAs:
                if (!m_EditingPrefab && DrawItem(entry, false, !m_Play.IsActive()))
                    m_SceneDialog = SceneDialog::Save;
                break;
            case Item::RecoverAutosave:
                if (DrawItem(entry, false, m_Autosave && !m_Play.IsActive()))
                    ShowAutosaves();
                break;
            case Item::NewProject:
                if (DrawItem(entry))
                    openBrowser(ProjectBrowser::Page::New);
                break;
            case Item::OpenProject:
                if (DrawItem(entry))
                    openBrowser(ProjectBrowser::Page::Recent).BrowseForProject();
                break;
            case Item::Benchmark:
                if (DrawItem(entry, false, m_LeaveProject && !m_Play.IsActive()))
                {
                    auto benchmark = [this] {
                        Application::Get().SubmitPostFrame([leave = m_LeaveProject, this] { leave(this, true); });
                    };
                    if (RequestClose("running a benchmark", benchmark))
                        benchmark();
                }
                break;
            case Item::RecentProjects:
                DrawRecentProjects(entry);
                break;
            case Item::Exit:
                if (DrawItem(entry) && RequestClose()) // As the window's close button: every unsaved asset asks too.
                    Application::Get().Close();
                break;
            // Edit.
            case Item::Undo:
            case Item::Redo:
            {
                const bool  redo  = entry.Id == Item::Redo;
                const auto* asset = ViewportVfxDocument();
                const auto  next  = UndoRouting::Describe(m_History, asset, redo);
                const auto  label = next.empty() ? std::string(entry.Label) : std::string(entry.Label) + " " + next;
                if (Widgets::IconMenuItem(entry.Icon, label.c_str(), entry.Shortcut, false, !next.empty() && !PlayingHere()))
                    redo ? RedoScene() : UndoScene();
                break;
            }
            case Item::UndoHistory:
            {
                // Jump several steps at once.
                const auto undo = m_History.UndoLabels();
                const auto redo = m_History.RedoLabels();
                if (Widgets::BeginIconMenu(entry.Icon, entry.Label, (!undo.empty() || !redo.empty()) && !PlayingHere()))
                {
                    for (size_t i = redo.size(); i-- > 0;)
                    {
                        ImGui::PushID(int(1000 + i));
                        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                        if (ImGui::MenuItem(redo[i].c_str()))
                            RedoScene(int(i + 1), false); // The scene's own steps.
                        ImGui::PopStyleColor();
                        ImGui::PopID();
                    }
                    Widgets::IconMenuItem(ICON_FA_CHECK, "Current state", nullptr, true, false);
                    for (size_t i = 0; i < undo.size(); ++i)
                    {
                        ImGui::PushID(int(i));
                        if (ImGui::MenuItem(undo[i].c_str()))
                            UndoScene(int(i + 1), false);
                        ImGui::PopID();
                    }
                    Widgets::EndMenu();
                }
                break;
            }
            case Item::EditorPreferences:
                if (DrawItem(entry))
                    OpenEditorPreferences(EditorPreferencesPanel::Page::Play);
                break;
#ifdef _WIN32
            case Item::ExportGame:
#endif
            case Item::ProjectSettings:
                if (DrawItem(entry))
                    m_Panels.Open(entry.Panel);
                break;
            case Item::Plugins:
                if (DrawItem(entry))
                    m_Panels.Open(entry.Panel); // PanelID::Plugins.
                break;
            case Item::PluginCommands:
                if (m_AssetImports)
                    for (const auto& item : m_AssetImports->GetPluginHost().MenuItems())
                        if (ImGui::MenuItem(item.Name.c_str()))
                            item.Execute();
                break;
            // Tools.
            case Item::CreateScriptProject:
            case Item::OpenScriptProject:
            case Item::CopyEditorPID:
            case Item::BuildScripts:
            case Item::ScriptStatus:
                DrawScriptsMenuItem(entry);
                break;
            // Window.
            case Item::WindowPanels:
                m_Panels.DrawWindowMenu();
                break;
            default:
                break;
        }
    }

    void EditorLayer::DrawProjectBrowser()
    {
        // A window of its own beside the editor (not modal); choosing a project switches to it as before.
        m_ProjectBrowser.Draw([this](const std::filesystem::path& project) { SwitchProject(project); });
    }

    void EditorLayer::SwitchProject(const std::filesystem::path& project, bool restart)
    {
        std::error_code ec;
        if (!restart && std::filesystem::equivalent(project, m_ProjectFile, ec))
            return;
        const auto selection = Launcher::ResolveSelection(project);
        if (const auto* error = std::get_if<AssetError>(&selection))
        {
            Record(*error);
            return;
        }
        const auto* file = std::get_if<std::filesystem::path>(&selection);
        if (!file)
        {
            Record(AssetError {AssetErrorCode::NotFound, "Missing project file in " + project.u8string()});
            return;
        }
        if (restart)
        {
            const auto reopen = [this, project = *file] {
                if (m_Placements)
                    m_Placements->Remember(Application::Get().GetWindow().GetPlacement());
                // Detach finishes imports and destroying the layer releases the project lock.
                Application::Get().SubmitPostFrame([this, project, launch = m_LaunchProject] {
                    auto& app = Application::Get();
                    app.PopLayer(this);
                    if (auto error = launch(project))
                    {
                        CORE_ERROR("Cannot restart the editor: {}", *error);
                        app.SetExitCode(1);
                    }
                    app.Close();
                });
            };
            m_AudioEvents.StopAuditions();
            if (RequestClose("restarting the editor", reopen))
                reopen();
            return;
        }
        const auto launch = [this, project = *file] {
            // Before the next editor starts, so it opens where this one is.
            if (m_Placements)
                m_Placements->Remember(Application::Get().GetWindow().GetPlacement());
            if (auto error = m_LaunchProject(project))
            {
                Record(AssetError {AssetErrorCode::IoError, *error});
                return;
            }
            Application::Get().Close();
        };
        m_AudioEvents.StopAuditions(); // Nothing auditions while the editor asks and closes.
        // As closing the editor: every unsaved asset (UI assets, materials, in either host) asks, then the scene.
        if (RequestClose("switching projects", launch))
            launch();
    }

    void EditorLayer::DrawMenuBar()
    {
        // The band's padding centres the menu labels; menus and popups use the normal one.
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, BandPadding());
        const bool bar = ImGui::BeginMenuBar();
        ImGui::PopStyleVar();
        if (!bar)
            return;
        using EditorTheme::Px;
        const ImRect band = ImGui::GetCurrentWindow()->MenuBarRect();
        m_BandRight       = band.Max.x;
        // On Windows the band is the window's titlebar: the icon first, the window buttons
        // last, and everything that is not a control drags the window. (Without it the regions are
        // recorded too, unused.)
        const bool custom = m_Titlebar.IsCustom();
        m_Titlebar.Begin(band.Min, band.Max, ImGui::GetMainViewport()->Pos);
        if (custom)
        {
            ImGui::GetCurrentWindow()->DC.CursorPos.x = m_Titlebar.Icon(band.Min.x + Px(EditorTheme::Space3)) + Px(EditorTheme::Space1);
            m_BandRight = m_Titlebar.ButtonsLeft();
        }
        // The active major tab's menus: the scene's, or its asset editor's (File, Edit, Asset, Window).
        const float menusLeft = ImGui::GetCursorScreenPos().x;
        if (!m_MajorTabs.DrawMenus())
            DrawMenus();
        const float menusRight = ImGui::GetCursorScreenPos().x;
        m_Titlebar.Client({menusLeft, band.Min.y}, {menusRight, band.Max.y});
        // The major tabs after the menus, in the room the band's controls leave (the scene's save and undo, the
        // project pill without the titlebar, the play controls in the middle); they shrink, then scroll.
        const float stripLeft  = menusRight + Px(EditorTheme::Space3);
        const float controls   = (m_MajorTabs.SceneActive() ? Px(100.0f) : 0.0f) + (custom ? 0.0f : Px(160.0f)) + Px(EditorTheme::Space4);
        const float centreLeft = (band.Min.x + band.Max.x - Widgets::TransportWidth()) * 0.5f;
        const float stripRight = std::max(stripLeft + Px(220.0f), centreLeft - controls);
        ImGui::GetCurrentWindow()->DC.CursorPos.x = m_MajorTabs.DrawStrip(stripLeft, stripRight, m_Titlebar);
        DrawToolbar();
        if (custom)
        {
            auto& window = Application::Get().GetWindow();
            RunTitlebarButton(m_Titlebar.WindowButtons(window.IsMaximized(), window.GetTitlebarButtonState()));
        }
        m_Titlebar.End();
        ImGui::EndMenuBar();
    }

    void EditorLayer::DrawMenus()
    {
        // File, Edit, Tools and Window, drawn from their tables (UI/EditorMenus). Play, pause and
        // step live on the band's play controls (and Ctrl+P / Ctrl+Shift+P).
        for (const auto& menu : EditorMenus::MainMenus())
            if (Widgets::BeginMenu(menu.Name))
            {
                EditorMenus::DrawSections(menu.Sections, [this](const EditorMenus::Entry& entry) { DrawMainMenuItem(entry); });
                Widgets::EndMenu();
            }
    }

    void EditorLayer::DrawToolbar()
    {
        // Runs inside the menu bar: groups of tool buttons on pills, play controls in the
        // middle and the scene status on the right, all centred in the band's height.
        const ImRect bar     = ImGui::GetCurrentWindow()->MenuBarRect();
        const float  buttonH = EditorTheme::Px(26.0f);
        const float  y       = bar.Min.y + (bar.GetHeight() - buttonH) * 0.5f;
        const float  gap     = EditorTheme::Px(EditorTheme::Space2);
        float        x       = ImGui::GetCursorScreenPos().x + EditorTheme::Px(EditorTheme::Space3);

        const bool        custom    = m_Titlebar.IsCustom();
        const auto* prefab = CurrentPrefab();
        const auto& path = prefab ? prefab->File : m_ScenePath;
        const std::string sceneName = (path.empty() ? std::string("Untitled scene") : path.filename().u8string()) +
                                      (m_History.IsModified() ? "  " ICON_FA_CIRCLE : "");
        // The Scene tab names the scene; with the titlebar the project is named at the band's right end (the project
        // commands are in File).
        if (!custom)
            // The project name opens the project commands (new, open, recent).
            x = Widgets::Pill({x, y}, [&] {
                    if (Widgets::TextButton(ICON_FA_CUBES, m_ProjectName.c_str(), "Projects", false, true))
                        ImGui::OpenPopup("##ProjectMenu");
                    if (ImGui::BeginPopup("##ProjectMenu"))
                    {
                        Widgets::PushMenuStyle();
                        DrawProjectMenu();
                        Widgets::PopMenuStyle();
                        ImGui::EndPopup();
                    }
                }) + gap;
        // Only the actions used all the time; the rest live in the menus and shortcuts. They act on the scene: an
        // asset tab has its own toolbar.
        const float toolsLeft = x;
        if (m_MajorTabs.SceneActive())
            x = Widgets::Pill({x, y}, [&] {
                if (auto* doc = CurrentPrefab(); doc && !m_MajorTabs.SceneDetached())
                {
                    doc->DrawToolbarExtras();
                    ImGui::SameLine();
                }
                if (ToolButton("##SaveScene", ICON_FA_FLOPPY_DISK, m_EditingPrefab ? "Save prefab (Ctrl+S)" : "Save scene (Ctrl+S)", false, !PlayingHere()))
                    SaveCurrentScene();
                ImGui::SameLine();
                const auto* asset   = ViewportVfxDocument();
                const auto  undo    = UndoRouting::Describe(m_History, asset, false);
                const auto  redo    = UndoRouting::Describe(m_History, asset, true);
                const auto  undoTip = undo.empty() ? std::string("Nothing to undo") : "Undo " + undo + " (Ctrl+Z)";
                const auto  redoTip = redo.empty() ? std::string("Nothing to redo") : "Redo " + redo + " (Ctrl+Y)";
                const bool  editing = !PlayingHere();
                if (ToolButton("##Undo", ICON_FA_UNDO, undoTip.c_str(), false, editing && !undo.empty()))
                    UndoScene();
                ImGui::SameLine();
                if (ToolButton("##Redo", ICON_FA_REDO, redoTip.c_str(), false, editing && !redo.empty()))
                    RedoScene();
            }) + gap;
        if (custom && x > toolsLeft)
            m_Titlebar.Client({toolsLeft, bar.Min.y}, {x - gap, bar.Max.y});

        // Play controls in the middle of the band unless the left side reaches past it.
        // Same height and centre as the pills, so the groups' edges line up.
        const float playTop = bar.Min.y + (bar.GetHeight() - Widgets::BandGroupHeight()) * 0.5f;
        const float playLeft = std::max(x + gap, (bar.Min.x + bar.Max.x - Widgets::TransportWidth()) * 0.5f);
        x = DrawPlayControls({playLeft, playTop}) + gap;
        if (custom)
            m_Titlebar.Client({playLeft, bar.Min.y}, {x - gap, bar.Max.y});
        // Play mode: an accent line under the band (the band itself is tinted by the host).
        if (m_Play.IsActive())
            ImGui::GetWindowDrawList()->AddRectFilled({bar.Min.x, bar.Max.y - EditorTheme::Px(2.0f)}, bar.Max,
                                                      ImGui::GetColorU32(EditorTheme::Colors().TypeModel));

        // Right side: the last error, import progress and the scene name (in the titlebar
        // the scene is named next to the project instead).
        std::string status = custom ? m_ProjectName + "  " + EngineVersion : ICON_FA_CUBE "  " + sceneName;
        if (m_Play.IsActive())
        {
            char clock[64];
            std::snprintf(clock,
                          sizeof(clock),
                          "%s %.1f s   ",
                          m_Play.GetState() == ScenePlaySession::State::Paused ? "Paused" :
                          m_Play.IsSimulating()                                ? "Simulating" :
                                                                                 "Playing",
                          m_Play.GetPlayTime());
            status = clock + status;
        }
        // The first running task, in short; the progress popup has the details.
        const auto        sceneLoad    = m_ActiveScene ? m_ActiveScene->GetLoadState() : SceneLoadState {};
        const std::string progressText = Launcher::EllipsizeMiddle(
            ProgressUI::StatusText(m_Progress.Tasks(), &sceneLoad), EditorTheme::Px(420.0f), [](std::string_view text) {
                return ImGui::CalcTextSize(text.data(), text.data() + text.size()).x;
            });
        const auto        sceneLoadFailed = sceneLoad.HasFailures();
        const std::string importText =
            progressText.empty() ? "" :
                                   (sceneLoadFailed ? ICON_FA_CIRCLE_XMARK "  " : ICON_FA_SPINNER "  ") + progressText;
        const bool  opening = m_SceneOpen.IsOpening() || m_OpeningScene || (m_Viewport && m_Viewport->IsOpeningScene());
        const float progressWidth = EditorTheme::Px(150.0f);
        // While a VFX asset is edited in the viewport, which document Ctrl+Z changes next.
        std::string undoText;
        if (const auto* asset = m_Play.IsActive() ? nullptr : ViewportVfxDocument())
            if (const auto next = UndoRouting::Describe(m_History, asset, false); !next.empty())
                undoText = ICON_FA_UNDO "  Ctrl+Z: " + next;
        const std::string errorText =
            m_SceneFileError.empty() ? "" : ICON_FA_CIRCLE_XMARK "  " + m_SceneFileError.substr(0, 80);
        const float spacing = EditorTheme::Px(EditorTheme::Space4);
        float width = ImGui::CalcTextSize(status.c_str()).x;
        if (!importText.empty())
            width += ImGui::CalcTextSize(importText.c_str()).x + spacing;
        if (!errorText.empty())
            width += ImGui::CalcTextSize(errorText.c_str()).x + spacing;
        if (!undoText.empty())
            width += ImGui::CalcTextSize(undoText.c_str()).x + spacing;
        if (opening)
            width += progressWidth + spacing;
        const float textY = bar.Min.y + (bar.GetHeight() - ImGui::GetTextLineHeight()) * 0.5f;
        ImGui::SetCursorScreenPos({std::max(x, m_BandRight - width - EditorTheme::Px(EditorTheme::Space3)), textY});
        ImGui::GetCurrentWindow()->DC.CurrLineTextBaseOffset = 0.0f; // textY is already centred.
        if (!errorText.empty())
        {
            ImGui::TextColored(EditorTheme::Colors().Danger, "%s", errorText.c_str());
            if (custom)
                m_Titlebar.ClientItem(); // Clicking it opens the console.
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s\nClick to open the console and dismiss.", m_SceneFileError.c_str());
            if (ImGui::IsItemClicked())
            {
                m_SceneFileError.clear();
                m_Panels.Open(PanelID::Console);
            }
            ImGui::SameLine(0, spacing);
        }
        if (!importText.empty())
        {
            ImGui::TextColored(AccentColor, "%s", importText.c_str());
            ImGui::SameLine(0, spacing);
        }
        if (opening)
        {
            const float fraction = m_OpeningScene && m_SceneOpenTotal ?
                                       1.0f - float(m_SceneOpenPending) / float(m_SceneOpenTotal) :
                                       -float(ImGui::GetTime());
            ImGui::ProgressBar(fraction, {progressWidth, ImGui::GetTextLineHeight()}, "Opening scene");
            ImGui::SameLine(0, spacing);
        }
        if (!undoText.empty())
        {
            ImGui::TextColored(EditorTheme::Colors().TextDim, "%s", undoText.c_str());
            ImGui::SameLine(0, spacing);
        }
        ImGui::PushStyleColor(ImGuiCol_Text, m_Play.IsActive() ? EditorTheme::Colors().TypeModel : EditorTheme::Colors().TextDim);
        ImGui::TextUnformatted(status.c_str());
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s%s",
                              path.empty() ? "Not saved yet" : path.u8string().c_str(),
                              m_History.IsModified() ? "\nUnsaved changes" : "");
    }

    // ------------------------------------------------------------------ stats

    void EditorLayer::DrawStats()
    {
        const ImGuiIO& io     = ImGui::GetIO();
        const auto&    result = m_Viewport->GetLastResult();
        const auto&    stats  = result.FrameStats;
        const auto     ms     = [](double value) {
            char text[32];
            std::snprintf(text, sizeof(text), "%.3f ms", value);
            return std::string(text);
        };
        const auto optionalMs = [&](const std::optional<double>& value) { return value ? ms(*value) : "-"; };
        const auto count      = [](uint64_t value) { return std::to_string(value); };
        const auto mib        = [](const std::optional<uint64_t>& bytes) {
            return bytes ? std::to_string(*bytes / (1024 * 1024)) + " MiB" : std::string("unavailable");
        };
        if (!ImGui::BeginChild("##Cards", {0, 0}, ImGuiChildFlags_None))
        {
            ImGui::EndChild();
            return;
        }

        char fps[48];
        std::snprintf(fps, sizeof(fps), "%.0f FPS", io.Framerate);
        PropertyGrid::CardOptions frameCard;
        frameCard.Note = fps;
        if (PropertyGrid::BeginCard("Frame", ICON_FA_CHART_LINE, "Frame", frameCard))
        {
            // Frame time history; the right end is the newest sample.
            std::array<float, 240> ordered;
            float                  peak = 1.0f;
            for (size_t i = 0; i < ordered.size(); ++i)
            {
                ordered[i] = m_FrameTimes[(m_FrameTimeCursor + i) % m_FrameTimes.size()];
                peak       = std::max(peak, ordered[i]);
            }
            const std::string overlay = "max " + std::to_string(int(peak)) + " ms";
            ImGui::PlotLines("##frametimes",
                             ordered.data(),
                             int(ordered.size()),
                             0,
                             overlay.c_str(),
                             0.0f,
                             peak * 1.1f,
                             {-FLT_MIN, EditorTheme::Px(56.0f)});
            PropertyGrid::Begin("Frame");
            PropertyGrid::Text("Frame time", ms(io.Framerate > 0.0f ? 1000.0 / io.Framerate : 0.0));
            const auto viewport = m_Viewport->GetSize();
            PropertyGrid::Text("Viewport", std::to_string(viewport.x) + " x " + std::to_string(viewport.y));
            // The mode the renderer used (MSAA falls back to a supported sample count).
            PropertyGrid::Text("Anti-aliasing", AntiAliasingName(stats.EffectiveAA));
            if (stats.RenderSize != stats.DisplaySize)
                PropertyGrid::Text("Resolution", RenderResolutionText(stats.RenderSize, stats.DisplaySize));
            PropertyGrid::Text("Editor UI",
                               std::to_string(io.MetricsRenderVertices) + " vertices, " +
                                   std::to_string(io.MetricsRenderIndices) + " indices",
                               true);
            PropertyGrid::End();
        }
        PropertyGrid::EndCard();

        if (PropertyGrid::BeginCard("SpotShadows", ICON_FA_LAYER_GROUP, "Spot shadows"))
        {
            PropertyGrid::Begin("SpotShadows");
            const auto& shadow = result.View.ShadowStats;
            const bool overBudget = shadow.SpotMapsRequested > result.View.MaxShadowedSpotLights;
            if (overBudget)
                ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().Warning);
            PropertyGrid::Text("Maps", count(shadow.SpotMapsAssigned) + " assigned / " +
                               count(shadow.SpotMapsRequested) + " requested");
            if (overBudget)
                ImGui::PopStyleColor();
            PropertyGrid::End();
        }
        PropertyGrid::EndCard();
        if (PropertyGrid::BeginCard("Render", ICON_FA_LAYER_GROUP, "Render"))
        {
            DrawClusterStatistics(result.Stats.Clusters);
            DrawShadowClusterStatistics(result.Stats);
            if (PropertyGrid::BeginGroup("CPU"))
            {
                PropertyGrid::Text("Sync / extract", ms(stats.WorldSyncExtractMilliseconds));
                PropertyGrid::Text("Graph build", ms(stats.GraphBuildMilliseconds));
                PropertyGrid::Text("Compile", ms(stats.CompileMilliseconds));
                PropertyGrid::Text("Execute / submit", ms(stats.ExecuteSubmitMilliseconds));
                PropertyGrid::Text("Total", ms(stats.TotalMilliseconds));
                if (stats.Draws)
                {
                    PropertyGrid::Text("Draw calls", count(stats.Draws->DrawCalls));
                    PropertyGrid::Text("Triangles", count(stats.Draws->Triangles));
                    for (size_t level = 0; level < result.Stats.TrianglesByLod.size(); ++level)
                        PropertyGrid::Text(("LOD" + std::to_string(level) + " triangles").c_str(),
                                           count(result.Stats.TrianglesByLod[level]));
                }
                PropertyGrid::EndGroup();
            }
            if (PropertyGrid::BeginGroup("Passes"))
            {
                if (stats.Gpu)
                    PropertyGrid::Text("GPU total",
                                       ms(stats.Gpu->PassMilliseconds) + "  (frame " + count(stats.Gpu->SourceFrame) +
                                           ")");
                else
                    PropertyGrid::Text("GPU total", "arrives a few frames later", true);
                PropertyGrid::BeginFree();
                if (ImGui::BeginTable("##passes",
                                      5,
                                      ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                          ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp))
                {
                    ImGui::TableSetupColumn("Pass", ImGuiTableColumnFlags_WidthStretch, 3.0f);
                    ImGui::TableSetupColumn("CPU");
                    ImGui::TableSetupColumn("GPU");
                    ImGui::TableSetupColumn("Draws");
                    ImGui::TableSetupColumn("Tris");
                    ImGui::TableHeadersRow();
                    for (const auto& pass : stats.Passes)
                    {
                        if (pass.Culled)
                            continue;
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(pass.Name.c_str());
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(optionalMs(pass.CpuRecordMilliseconds).c_str());
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(optionalMs(pass.GpuMilliseconds).c_str());
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(count(pass.Draws ? pass.Draws->DrawCalls : 0).c_str());
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(count(pass.Draws ? pass.Draws->Triangles : 0).c_str());
                    }
                    ImGui::EndTable();
                }
                if (ImGui::Button(ICON_FA_DRAW_POLYGON "  Open Frame Graph", {-FLT_MIN, 0.0f}))
                    m_Panels.Open(PanelID::FrameGraph);
                PropertyGrid::EndFree();
                PropertyGrid::EndGroup();
            }
        }
        PropertyGrid::EndCard();

        if (PropertyGrid::BeginCard("Scene", ICON_FA_CUBES, "Scene"))
        {
            PropertyGrid::Begin("Scene");
            PropertyGrid::Text("Mesh sections",
                               count(stats.Culling.SectionProxies) + "  (" + count(stats.Culling.InFrustum) +
                                   " in view, " + count(stats.Culling.Drawn) + " drawn)");
            PropertyGrid::Text("Lights",
                               std::to_string(stats.DirectionalLights) + " directional, " +
                                   std::to_string(stats.PointLights) + " point (" +
                                   std::to_string(stats.ShadowedLights) + " shadowed, " +
                                   std::to_string(stats.SkippedShadowLights) + " skipped)");
            const auto& probes = stats.ReflectionProbes;
            PropertyGrid::Text("Reflection probes", count(probes.Visible) + " visible, " +
                count(probes.Resident) + " resident, " + count(probes.Skipped) + " skipped");
            PropertyGrid::Text("Probe atlas", count(probes.AtlasBytes) + " bytes");
            PropertyGrid::Text("Probe capture", count(probes.FacesCaptured) + " faces, " +
                count(probes.Filtered) + " filtered, " + std::to_string(probes.CpuMilliseconds) + " ms CPU");
            const auto& volumes = stats.IrradianceVolumes;
            PropertyGrid::Text("Irradiance volumes", count(volumes.Visible) + " visible, " +
                count(volumes.TextureBytes) + " bytes, " + count(volumes.Invalid) + " invalid");
            PropertyGrid::Text("Volume bake", count(volumes.Captured) + " captured, " +
                std::to_string(volumes.CpuMilliseconds) + " ms CPU");
            PropertyGrid::Text("Proxies",
                               "+" + count(stats.ProxiesCreated) + "  ~" + count(stats.ProxiesUpdated) + "  -" +
                                   count(stats.ProxiesRemoved),
                               true);
            if (stats.BloomMipCount)
                PropertyGrid::Text("Bloom mips", std::to_string(stats.BloomMipCount));
            const auto& sprites = result.SpriteStats;
            PropertyGrid::Text(
                "2D", std::to_string(sprites.DrawCalls) + " draws, " + std::to_string(sprites.QuadCount) + " quads");
            const auto& batches = stats.StaticBatches;
            if (batches.Batches)
                PropertyGrid::Text("Static batches",
                                   count(batches.Batches) + " batches, " + count(batches.Sections) + " sections, " +
                                       count(batches.Rebuilt) + " rebuilt, " +
                                       std::to_string(batches.BufferBytes / 1024) + " KiB, " +
                                       ms(batches.PrepareMilliseconds));
            PropertyGrid::Text("Static shadow cache",
                               std::to_string(stats.StaticShadowCacheBytes / 1024) + " KiB, " +
                                   count(stats.CachedShadowCasters) + " cached / " +
                                   count(stats.StaticShadowCastersRendered) + " static redrawn / " +
                                   count(stats.MovableShadowCastersRendered) + " movable");
            PropertyGrid::End();
            if (!stats.Shadows.empty() && PropertyGrid::BeginGroup("Shadow passes", nullptr, nullptr, false))
            {
                for (const auto& shadow : stats.Shadows)
                    PropertyGrid::Text(shadow.Name.c_str(),
                                       count(shadow.CastersDrawn) + " drawn, " + count(shadow.CachedCasters) +
                                           " cached, " + count(shadow.CastersCulled) + " culled");
                PropertyGrid::EndGroup();
            }
        }
        PropertyGrid::EndCard();

        if (PropertyGrid::BeginCard("Memory", ICON_FA_MICROCHIP, "Memory"))
        {
            if (PropertyGrid::BeginGroup("GPU"))
            {
                PropertyGrid::Text("Textures", mib(stats.DeviceTextureBytes));
                PropertyGrid::Text("Buffers", mib(stats.DeviceBufferBytes));
                PropertyGrid::Text("Transient slots", std::to_string(stats.TransientTextureSlots));
                PropertyGrid::EndGroup();
            }
            if (PropertyGrid::BeginGroup("Assets"))
            {
                PropertyGrid::Text("Resident", std::to_string(m_Assets ? m_Assets->GetResidentCount() : size_t(0)));
                if (m_AssetImports)
                    if (auto snapshot = m_AssetImports->GetSnapshot();
                        std::holds_alternative<EditorAssetImportSnapshot>(snapshot))
                    {
                        const char* states[] = {"Idle", "Building", "Succeeded", "Failed", "Cancelled"};
                        PropertyGrid::Text(
                            "Last import",
                            states[static_cast<int>(std::get<EditorAssetImportSnapshot>(snapshot).State)]);
                    }
                PropertyGrid::EndGroup();
            }
        }
        PropertyGrid::EndCard();

        // Timeline audio: the running players' voices (Play) and the Timeline window's preview.
        if (m_ActiveScene)
        {
            const auto timeline = TimelineAudioEditing::CombineStats(TimelineAudioEditing::SceneStats(*m_ActiveScene),
                                                                     m_TimelinePanel.GetPreviewAudioStats());
            ComponentEditors::AudioStatsInput audio;
            audio.Engine               = AudioSystem::Get();
            audio.TimelineVoices       = timeline.ActiveVoices;
            audio.TimelineDriftSeconds = timeline.DriftSeconds;
            audio.Playing              = m_Play.IsActive();
            audio.EventName            = [this](AssetID event) { return AudioEventName(event); };
            ComponentEditors::DrawAudioStats(audio);
        }

        // Video: the scene's players (Play, and the Video Player card's edit-mode preview).
        if (m_ActiveScene)
            ComponentEditors::DrawVideoStats(m_ActiveScene->GetVideoPlayerStats());

        if (m_ActiveScene)
        {
            PropertyGrid::CardOptions debugCard;
            debugCard.DefaultOpen = false;
            if (PropertyGrid::BeginCard("DebugRendering", ICON_FA_BUG, "Debug Rendering", debugCard))
            {
                auto  resource = m_ActiveScene->GetRenderWorld().Settings;
                auto& state    = resource.Piplinestate;
                PropertyGrid::Begin("DebugRendering");
                PropertyGrid::Checkbox("Grid", state.EnableGridShader);
                PropertyGrid::Checkbox("Outline", state.EnableOutline);
                PropertyGrid::Checkbox("Stencil", state.EnableStencil);
                PropertyGrid::Checkbox("Debug normals", state.EnableDebugNormal);
                PropertyGrid::End();
                m_ActiveScene->GetRenderWorld().Settings = resource;
            }
            PropertyGrid::EndCard();
        }
        ImGui::EndChild();
    }
} // namespace Kans
