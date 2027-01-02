#include "EditorLayer.h"
#include "Kans3D/Renderer/Resource/TextureStreaming.h"
#include <imgui.h>
#include <filesystem>
#include <GLFW/glfw3.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include "Kans3D/ImGui/OffscreenSession.h"
#include "Debug/CaptureControls.h"
#include "KansEditorCore/Components/MaterialAssignment.h"
#include "KansEditorCore/Launcher/EditorProcess.h"
#include "Panels/ContentBrowser/FileDropTargets.h"
#include "UI/Windows/EditorTitle.h"
#include "UI/Windows/MainWindowCommands.h"

// TestInclude
#include "Kans3D/Audio/AudioSystem.h"
#include "Kans3D/Core/Input/Input.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/ImGui/PlatformWindowFrames.h"
#include "UI/Docking/FloatingWindows.h"
#include <Kans3D/Core/Hash.h>
#include <Kans3D/Core/UUID.h>
#include "KansEditorCore/Renderer/EditorRenderFeatures.h"

namespace Kans
{
    EditorLayer::EditorLayer(std::filesystem::path                          projectFile,
                             std::shared_ptr<Launcher::WindowPlacementFlow> placements,
                             LeaveProject                                   leaveProject) :
        Layer("EditorLayer"), m_ProjectFile(std::move(projectFile)), m_Placements(std::move(placements)),
        m_LeaveProject(std::move(leaveProject))
    {
        const auto saveProject = [this](const std::filesystem::path& file, const ProjectFile& project) {
            if (file != m_ProjectSettingsPanel.GetFile())
                return SaveProjectFile(file, project);
            return m_ProjectSettingsPanel.SaveIndependentEdit(project);
        };
        m_AudioMixerPanel.SaveProject         = saveProject;
        m_PluginsPanel.Settings().SaveProject = saveProject;
        m_PluginsPanel.CloseForDebug = [this] {
            if (RequestClose())
                Application::Get().Close();
        };
        m_LaunchProject = EditorProcess::LaunchWithProject;
        m_PluginsPanel.Restart = [this] { SwitchProject(m_ProjectFile, true); };
        m_PluginsPanel.Report = [this](const auto& result) {
            m_Console.ReplaceDiagnostics(result, "Plugins");
            if (!result.Success || !result.Diagnostics.empty())
                m_Panels.ShowDrawer(PanelID::Console);
        };
        m_Console.OpenPluginSource = [this](const auto& diagnostic) { m_PluginsPanel.OpenSource(diagnostic); };
        m_PropertiesPanel.TileDocuments = &m_AssetTools;
        m_PropertiesPanel.ReloadTiles = [this](const std::filesystem::path& path) {
            auto reload = [this, path] {
                if (auto* document = m_AssetTools.WorkingCopy(path, false))
                    document->Reset({}, {});
            };
            auto* document = m_AssetTools.WorkingCopy(path, false);
            if (document && document->Dirty())
                ConfirmDocuments("reloading the tile set", reload, path.u8string());
            else
                reload();
        };
        m_HierarchyPanel.TransformCaptured = [this] { return m_ViewportPanel.Capture().Active(); };
        m_HierarchyPanel.DrawAlignment = [this] {
            if (ImGui::MenuItem("Align view to selected", nullptr, false, CanAlign(false)))
                AlignSelection(false);
            if (ImGui::MenuItem("Align selected to view", nullptr, false, CanAlign(true)))
                AlignSelection(true);
        };
    }

    void EditorLayer::OnAttach()
    {
        EnsureBuiltinComponents();
        KANS_PROFILE_FUNCTION();
        // Before anything logs, so the console shows the whole session.
        m_Console.Attach();
        RegisterPanels();
        m_PropertiesPanel.SetAudioPreview(&m_AudioPreview);
        m_ContentBrowserPanel.SetAudioPreview(&m_AudioPreview);
        m_PropertiesPanel.SetVideoPreview(&m_VideoPreview);
        m_PropertiesPanel.SetCreateVideoTarget(
            [this](Entity player, bool browserFolder) { CreateVideoTarget(player, browserFolder); });
        m_Panels.InstallSettingsHandler();
        DockDropOverlay::Configure(ImGui::GetIO());
        // Floating panels, the Play window and the project browser are OS windows with the Kans3D titlebar (the
        // native frame on Windows).
        FloatingWindows::Configure(ImGui::GetIO());
        PlatformWindowFrames::Install([](ImGuiViewport* viewport) {
            return FloatingWindows::HasTitlebar(viewport) || PlayWindow::OwnsViewport(viewport) ||
                   ProjectBrowserWindow::OwnsViewport(viewport) || AssetEditorWindow::OwnsViewport(viewport);
        });
        {
            const auto& edge = EditorTheme::Colors().TextOff;
            PlatformWindowFrames::SetWindowEdgeColor(edge.x, edge.y, edge.z);
        }
        m_MajorTabs.InstallSettingsHandler();
        m_ContentBrowserPanel.InstallSettingsHandler();
        m_TimelinePanel.InstallSettingsHandler();
        m_MaterialEditor.Window().InstallSettingsHandler();
        m_UIDesigner.Window().InstallSettingsHandler();
        m_SpriteEditor.InstallSettingsHandler();
        m_UIDesigner.Styles().InstallSettingsHandler();
        m_UIDesigner.Tables().InstallSettingsHandler();
        m_VfxModules.Window().InstallSettingsHandler();
        m_VfxSystems.Window().InstallSettingsHandler();
        m_Ragdolls.Window().InstallSettingsHandler();
        m_AudioEvents.Window().InstallSettingsHandler();
        m_Controllers.Window().InstallSettingsHandler();
        // The splash keeps the window's own titlebar, so it can be moved and closed while loading.
        m_Titlebar.Attach(Application::Get().GetWindow());
        Application::Get().GetWindow().SetTitle(EditorWindowTitle(m_ProjectFile.stem().u8string()));
        // Closing the window asks about unsaved changes like File > Exit; nothing is unsaved
        // before the editor has started.
        Application::Get().SetCloseRequestHandler([this] {
            if (!m_Startup.Finished())
                return true;
            return RequestClose();
        });
        BuildStartup();
    }

    bool EditorLayer::RequestClose(std::string what, std::function<void()> close)
    {
        if (!m_Recovery.empty() || m_Question || m_Unsaved.Asking() || m_Unsaved.WaitingForSaveAs())
        {
            Record(AssetError {AssetErrorCode::InvalidArgument, "Skipped " + what + ". A dialog is open."});
            return false;
        }
#ifdef _WIN32
        if (m_AfterExport)
        {
            Record(AssetError {AssetErrorCode::InvalidArgument, "Skipped " + what + ". A close request is pending."});
            return false;
        }
        if (m_Export.Busy())
        {
            m_ExportCloseReason = what;
            m_AfterExport = close ? std::move(close) : [] { Application::Get().Close(); };
            return false;
        }
#endif
        if (m_EditingPrefab)
            CommitSceneEdits();
        if (m_Prefabs.HasUnsavedChanges())
        {
            if (m_Play.IsActive())
                StopPlay();
            CommitSceneEdits();
            auto pending = DirtyDocuments();
            const bool scene = LevelHistory().IsModified();
            if (scene)
                pending.pop_back(); // The scene is last, and may need the Save As dialog.
            m_PromptDocument.Name = pending.size() == 1 && !scene ? pending.front().Name : "all open documents";
            m_PromptDocument.Save = [this, pending = std::move(pending)] {
                for (const auto& document : pending)
                    if (document.Save && !document.Save())
                        return false;
                return true;
            };
            m_SaveLevelAfterDocuments = scene;
            m_Unsaved.Request(true, what, close ? std::move(close) : [] { Application::Get().Close(); });
            m_UnsavedPromptRequested = true;
            return false;
        }
        // Every unsaved asset of the asset editors (their windows and the major tabs) asks first, then the scene.
        MainWindowCommands::CloseRequest request;
        request.Editors       = AssetEditors();
        request.SceneModified = [this] {
            CommitSceneEdits();
            return !DirtyDocuments().empty();
        };
        request.ConfirmScene  = [this, what](std::function<void()> then) { ConfirmDiscard(what, std::move(then), true); };
        request.Close         = close ? std::move(close) : [] { Application::Get().Close(); };
        // The close sequence removes tabs while asking about changes. Keep the original strip only on success.
        auto session = m_MajorTabs.Session();
        request.Close = [this, session, finish = std::move(request.Close)] {
            m_MajorTabs.KeepSession(session);
            finish();
        };
        if (!MainWindowCommands::RequestClose(request))
            return false;
        m_MajorTabs.KeepSession(std::move(session));
        return true;
    }

    void EditorLayer::BuildStartup()
    {
        // Weights roughly follow how long each stage takes on a typical project.
        m_Startup.Add("Opening the project", 0.5f, [this] { return OpenProject(); });
        m_Startup.Add("Scanning assets", 2.5f, [this] { return CheckProjectPlugins(); });
        m_Startup.Add("Starting plugins", 0.5f, [this] { return FinishOpeningProject(); });
        m_Startup.Add("Loading project scripts", 1.0f, [this] {
            OpenProjectScripts();
            return OffscreenSession::Current && !m_StartupDiagnostic.empty() ?
                       std::optional<std::string>(m_StartupDiagnostic) : std::nullopt;
        });
        m_Startup.Add("Loading editor resources", 1.0f, [] {
            EditorResources::Init();
            return std::nullopt;
        });
        m_Startup.Add("Creating the scene", 1.0f, [this] {
            CreateDefaultScene();
            return std::nullopt;
        });
        m_Startup.Add("Preparing the environment", 4.0f, [this] {
            CreateViewport();
            return std::nullopt;
        });
        m_Startup.Add("Loading project assets", 2.0f, [this] {
            Record(m_StartupAssets = RefreshProductAssets());
            return std::nullopt;
        });
        m_Startup.Add("Opening the startup scene", 3.0f, [this] {
            if (!m_StartupRecovery)
                LoadStartupScene();
            return std::nullopt;
        });
        m_Startup.Add("Restoring the layout", 1.0f, [this] {
            LoadLayout();
            return std::nullopt;
        });
    }

    bool EditorLayer::WaitingForStartupTextures(const TextureStreamingStats& stats)
    {
        // Demand is staggered and the first draw can register a texture after its demand check.
        if (stats.TextureCount && m_DemandFrames++ <= TextureDemandInterval)
            return true;
        // PendingUploads also counts wanted detail which cannot fit or failed to read.
        return stats.PendingBytes || stats.UploadedBytes;
    }

    bool EditorLayer::StartupScenePending(std::string& label, float& progress)
    {
        if (!m_WaitForScene || !m_Startup.Finished() || m_StartupRecovery || m_StartupScene.empty() ||
            !m_Viewport || !m_Assets)
            return false;
        const auto now = std::chrono::steady_clock::now();
        if (m_SceneDeadline == std::chrono::steady_clock::time_point {})
            m_SceneDeadline = now + std::chrono::minutes(2);
        if (now >= m_SceneDeadline)
        {
            CORE_WARN("Startup scene still pending, continuing in the editor");
            return false;
        }
        label = "Loading the scene";
        const float steps = float(m_Startup.StageCount());
        progress = steps / (steps + 2);
        if (m_ImportingScene)
        {
            auto snapshot = m_AssetImports->GetSnapshot();
            if (const auto* job = std::get_if<EditorAssetImportSnapshot>(&snapshot); job && job->Total)
            {
                label = "Importing assets  " + std::to_string(job->Completed) + " of " + std::to_string(job->Total) +
                        "  " + std::filesystem::u8path(job->SourcePath).filename().u8string();
                progress = (steps + float(job->Completed) / job->Total) / (steps + 2);
            }
            return true;
        }
        if (m_SceneOpen.IsOpening())
            return true;
        progress = (steps + 1) / (steps + 2);
        if (m_OpeningScene)
        {
            if (m_SceneOpenTotal)
                progress += (1 - float(m_SceneOpenPending) / m_SceneOpenTotal) / (steps + 2);
            return true;
        }
        if (m_ScenePath.empty() || !m_MajorTabs.SceneVisible() || !m_Viewport->GetRenderError().Message().empty())
            return false;
        if (m_Viewport->IsWaitingForAssets())
        {
            m_DemandFrames = 0;
            return true;
        }
        if (WaitingForStartupTextures(m_Viewport->GetAssetCache()->GetTextureStreamingStats()))
            return true;
        CORE_INFO("Startup scene ready: {}", m_ScenePath.u8string());
        return false;
    }

    void EditorLayer::LoadStartupScene()
    {
        if (!m_StartupScene.empty() && std::holds_alternative<std::monostate>(m_StartupAssets))
            Record(OpenScene(KansFileSystem::GetProjectRoot() / m_StartupScene, !m_StartupRecovery));
        QueueMissingSceneAssets();
    }

    void EditorLayer::CreateDefaultScene()
    {
        m_ActiveScene = CreateRef<Scene>("Untitled");
        m_ActiveScene->OnViewportResize((uint32_t)Application::Get().GetWindow().GetWidth(),
                                        (uint32_t)Application::Get().GetWindow().GetHeight());
        auto pointlight = m_ActiveScene->CreateEntity("PointLight");

        auto& plightCMP              = pointlight.AddComponent<PointLightComponent>();
        plightCMP.Color              = glm::vec3(1.0);
        pointlight.PatchComponent<TransformComponent>([](auto& t) { t.Position = {20.0f, 20.0f, 1.0f}; });

        auto  DirLight            = m_ActiveScene->CreateEntity("DirLight");
        auto& dirCMP              = DirLight.AddComponent<DirLightComponent>();
        dirCMP.Color              = glm::vec3(1.0);

        m_CameraEntity = m_ActiveScene->CreateEntity("mainCamera");
        m_CameraEntity.PatchComponent<TransformComponent>([](auto& t) { t.Position = {0.0f, 0.7f, 1.5f}; });
        auto& cmp = m_CameraEntity.AddComponent<CameraComponent>();
        cmp.SceneCamera.SetViewportSize(1920, 1080);

        m_HierarchyPanel.SetScene(m_ActiveScene);
        m_History.Reset(*m_ActiveScene);
    }

    void EditorLayer::CreateViewport()
    {
        m_Viewport = CreateScope<ViewportClient>(m_ProjectConfig.RootDirectory / m_ProjectConfig.CacheDirectory /
                                                 "Editor/Visibility.yaml");
        m_Viewport->SetScene(m_ActiveScene);
        m_AssetImports->GetPluginHost().InstallRenderFeatures(m_Viewport->GetFeatures());
        // The Hierarchy's eye column edits the visibility the editor view renders with.
        m_HierarchyPanel.SetVisibility(&m_Viewport->Visibility());
        // Scenes without environment settings show the editor's default map; a scene's own
        // map is relative to the project directory.
        const auto defaultEnvironment = KansFileSystem::GetResoucesFolder() / "Environment/sea_of_clouds_2k.hdr";
        m_ActiveScene->GetRenderWorld().EnvironmentPath = defaultEnvironment;
        m_ActiveScene->GetRenderWorld().EnvironmentRoot = std::filesystem::current_path();
        m_SceneSettingsPanel.SetDefaultEnvironment(defaultEnvironment);
        if (CaptureControls::PreviewLighting)
            m_Viewport->PrepareEnvironment({32, 8, 32, 32});
        else
            m_Viewport->PrepareEnvironment();
        // Material previews share the viewport's renderer and environment; their
        // asset cache is bound when the project's assets are (RefreshProductAssets).
        m_MaterialPreview =
            CreateScope<MaterialPreviewRenderer>(m_Viewport->GetRenderer(), nullptr, m_Viewport->GetEnvironment());
        m_MaterialThumbnails = CreateScope<MaterialThumbnailCache>(
            m_ProjectConfig.RootDirectory / m_ProjectConfig.CacheDirectory, m_Viewport->GetEnvironment());
        m_ThumbnailRenderer =
            CreateScope<MaterialPreviewRenderer>(m_Viewport->GetRenderer(), nullptr, m_Viewport->GetEnvironment());
        m_MaterialEditor.SetPreviewRenderer(m_MaterialPreview.get());
        m_UIDesigner.SetScene([this] { return LevelScene(); },
                              [this](const Ref<Scene>& scene, glm::uvec2 size) { return RenderUIDesignerScene(scene, size); },
                              [this] { return LevelHistory().Version(); });
        m_ContentBrowserPanel.BrokenPrefab = [this](const std::filesystem::path& file) {
            const auto* build = m_AssetImports ? m_AssetImports->LastBuild(file) : nullptr;
            return (build && build->Failed) || (m_MaterialThumbnails && m_MaterialThumbnails->Broken(file));
        };
        m_ContentBrowserPanel.SetMaterialThumbnailProvider(
            [this](const std::filesystem::path& file, uint32_t size) { return MaterialThumbnail(file, size); });
        m_PropertiesPanel.SetMaterialThumbnailProvider([this](AssetID id, uint32_t size) {
            if (auto record = m_Assets ? m_Assets->GetRegistry()->Find(id, EditorAssetTarget) : std::nullopt;
                record && record->Metadata.Type == AssetType::Sprite)
                return m_ContentBrowserPanel.SpriteThumbnail(id, size);
            return m_MaterialThumbnails->Get(id, size);
        });
        m_PropertiesPanel.SetBrowserSelection([this] { return m_ContentBrowserPanel.GetSelectedFiles(); });
        m_ViewportPanel.SetHighlightSource(
            [this](ViewHighlights& highlights) { m_PropertiesPanel.AppendSlotHighlights(highlights); });
        m_ViewportPanel.SetContext(m_ActiveScene, m_Viewport.get());
        // The project's View menu and toolbar choices; scene cameras come back as scenes open.
        m_ViewState = CreateScope<EditorViewStateStore>(m_ProjectConfig.RootDirectory / m_ProjectConfig.CacheDirectory /
                                                        "Editor/ViewState.yaml");
        m_ViewState->Load();
        m_ViewportPanel.ApplyViewOptions(m_ViewState->Options());
        m_ContentBrowserPanel.OutsideDrop = [this](auto files, const auto& directory) {
            m_OutsideFiles.push_back({std::move(files), directory});
        };
        m_HierarchyPanel.OutsideDrop = [this](auto files, UUID parent) {
            m_OutsideFiles.push_back(
                {std::move(files), m_ContentBrowserPanel.GetCurrentFolder(), !PlayingHere(), parent});
        };
        m_ViewportPanel.OutsideDrop = [this](auto files, auto position) {
            m_OutsideFiles.push_back(
                {std::move(files), m_ContentBrowserPanel.GetCurrentFolder(), !PlayingHere(), 0, position});
            if (position && m_ViewportPanel.SnapPlacement())
                m_OutsideFiles.back().SpriteOrigin = m_ViewportPanel.DropOrigin();
        };
        m_HierarchyPanel.PlaceNew  = [this](Entity entity) { m_ViewportPanel.Place2D(entity); };
        m_ViewportPanel.SpriteDrop = [this](AssetID id, std::optional<glm::vec3> position) {
            DropSprite(id, {}, position);
        };
        m_HierarchyPanel.SpriteDrop = [this](AssetID id, Entity parent) { DropSprite(id, parent, {}); };
        m_ViewportPanel.SetFileDropCallback(
            [this](const std::filesystem::path& file, std::optional<glm::vec3> position) {
                if (file.extension() == ".kans")
                    ConfirmDiscard("opening " + file.filename().u8string(), [this, file] { Record(OpenScene(file)); });
                else if (file.has_extension())
                    DropAssets(file, {}, position);
            });
        m_ViewportPanel.SetMaterialDropCallback(
            [this](Entity part, SortPart renderer, uint32_t slot, const std::filesystem::path& file) {
                const AssetID material = FindAsset(file, AssetType::Material);
                if (!material.IsValid())
                    Record(AssetError {AssetErrorCode::InvalidArgument,
                                       file.filename().u8string() + " is not a material of the project."});
                else if (!m_ActiveScene || !AssignMaterial(*m_ActiveScene, part, slot, material, renderer))
                    Record(AssetError {AssetErrorCode::InvalidArgument, "This surface cannot accept the material."});
            });
        m_ViewportPanel.SetSpriteResolver([this](const std::filesystem::path& file) {
            return SingleSprite(FindPublished(file, AssetType::Texture));
        });
        m_ViewportPanel.SetModelResolver([this](const std::filesystem::path& file) {
            const auto source = file.has_extension() ? FindModelSource(file, true) : std::nullopt;
            return source ? FindPublishedModel(*source) : AssetID {};
        });
    }

    void EditorLayer::SaveViewState()
    {
        if (!m_ViewState)
            return;
        // While the scene plays the saved Edit camera is kept (see EditorViewStateStore::Track).
        m_ViewState->Track(m_EditingPrefab ? m_Level.Camera : m_ViewportPanel.GetCameraState(),
                           m_ViewportPanel.GetViewOptions(),
                           m_Play.IsActive(),
                           ImGui::GetTime(),
                           &m_TimelinePanel.Recorder);
        (void)m_ViewState->Flush(); // A failed write keeps this session's state.
    }

    void EditorLayer::LoadLayout()
    {
        // ImGui keeps the pointer and saves through it until the context goes away, after this layer.
        static std::string layout;
        layout = m_LayoutFile.u8string();
        std::error_code ec;
        std::filesystem::create_directories(m_LayoutFile.parent_path(), ec);
        auto& io       = ImGui::GetIO();
        io.IniFilename = OffscreenSession::Current ? nullptr : layout.c_str();
        m_MajorTabs.SetSources(m_AssetImports.get());
        // Explicit, now that every settings handler is installed and the content browser is bound.
        if (std::filesystem::exists(m_LayoutFile, ec))
            ImGui::LoadIniSettingsFromDisk(layout.c_str());
        if (!OffscreenSession::Current)
            m_MajorTabs.Restore([this](AssetEditorWindow& editor, const std::filesystem::path& file) {
                if (&editor == &m_SpriteEditor)
                    OpenSprite(file);
                else if (&editor == &m_Prefabs)
                    OpenPrefab(file);
                else
                    m_ContentBrowserPanel.OpenSource(file);
            });
    }

    void EditorLayer::OnDetach()
    {
        m_CancelScan = true;
        if (m_Upgrade.valid())
            m_Upgrade.wait();
        if (m_OpeningProject.valid())
            m_OpeningProject.wait();
#ifdef _WIN32
        if (m_Export.Task)
        {
            // Stop queued editor callbacks and join the worker while its editor state is intact.
            if (auto stopped = m_AssetImports->CancelAndWait(); std::holds_alternative<AssetError>(stopped))
                CORE_ERROR("Export cancellation: {}", std::get<AssetError>(stopped).Message);
            m_Export.Poll(m_Progress, m_ProjectFile);
        }
        m_Export = {};
#endif
        if (m_Autosave)
        {
            try
            {
                m_Autosave->EndSession();
            }
            catch (const std::exception& error)
            {
                CORE_ERROR("Cannot close the autosave session: {}", error.what());
            }
        }
        ImGui::GetIO().ConfigFlags &= ~m_GameFlags;
        SwitchSceneTab({});
        m_Tools.reset();
        m_TestStep = {};
        m_Scripts.Close();
        CancelSceneOpen();
        Application::Get().SetCloseRequestHandler({});
        m_TimelinePanel.EndTake("Scene closed.");
        if (!OffscreenSession::Current) SaveViewState(); // Before play mode is discarded and the viewport unbound.
        m_Titlebar.Detach();
        CancelFileDrops();
        FileDropTargets::Targets.clear();
        if (const char* backend = ImGui::GetIO().BackendPlatformName;
            backend && std::string_view(backend).find("imgui_impl_glfw") == 0)
            for (auto* viewport : ImGui::GetPlatformIO().Viewports)
                if (auto* window = static_cast<GLFWwindow*>(viewport->PlatformHandle))
                    glfwSetDropCallback(window, nullptr);
        PlatformWindowFrames::Uninstall();
        // Cancelling the loading window leaves the hidden editor at its temporary creation rectangle.
        auto& app = Application::Get();
        if (m_Placements &&
            (!app.GetSpecification().InitiallyHidden ||
             glfwGetWindowAttrib(static_cast<GLFWwindow*>(app.GetWindow().GetNativeWindow()), GLFW_VISIBLE)))
            m_Placements->Remember(app.GetWindow().GetPlacement());
        if (m_ThumbnailWrite.valid())
            m_ThumbnailWrite.wait();
        m_Panels.UninstallSettingsHandler();
        m_MajorTabs.UninstallSettingsHandler();
        m_ContentBrowserPanel.UninstallSettingsHandler();
        m_TimelinePanel.UninstallSettingsHandler();
        m_MaterialEditor.Window().UninstallSettingsHandler();
        m_UIDesigner.Window().UninstallSettingsHandler();
        m_SpriteEditor.UninstallSettingsHandler();
        m_UIDesigner.Styles().UninstallSettingsHandler();
        m_UIDesigner.Tables().UninstallSettingsHandler();
        m_VfxModules.Window().UninstallSettingsHandler();
        m_VfxSystems.Window().UninstallSettingsHandler();
        m_Ragdolls.Window().UninstallSettingsHandler();
        m_AudioEvents.Window().UninstallSettingsHandler();
        m_Controllers.Window().UninstallSettingsHandler();
        m_ContentBrowserPanel.Bind(nullptr);
        m_ContentBrowserPanel.SetOpenFileCallback({});
        m_ContentBrowserPanel.NewAssets.clear();
        m_ContentBrowserPanel.SetImportCallback({});
        m_ContentBrowserPanel.SetImportSettingsCallback({});
        m_ContentBrowserPanel.SetExtractMaterialsCallback({});
        m_ContentBrowserPanel.SetErrorCallback({});
        m_ProductImportPanel.Bind(nullptr);
        m_TimelinePanel.StopPreview();
        m_TimelinePanel.Bind(nullptr);
        m_PhysicsMaterialPanel.Bind(nullptr);
        m_AudioMixerPanel.Bind(nullptr, nullptr, {});
        m_AudioProfilerPanel.Bind(nullptr);
        m_AudioMixerPanel.SetProjectLayoutCallback({});
        // The Audio Event documents' auditions play through the engine with the asset manager: every document goes
        // (unsaved or not: the close request has asked), its audition stopped.
        m_AudioEvents.Window().DiscardAll();
        m_Controllers.Window().DiscardAll();
        m_Controllers.ResetImports();
        m_Controllers.Choices = {};
        m_AudioEvents.Bind(nullptr, nullptr, nullptr);
        m_VolumePath.clear();
        m_AudioAttenuationPanel.Bind(nullptr);
        m_MusicSetPanel.Bind(nullptr, nullptr, nullptr);
        m_MusicSetPanel.SetAssetChoices({});
        m_ActionMarkersPanel.Bind(nullptr);
        m_ActionMarkersPanel.SetAssetChoices({});
        m_AudioEvents.SetAssetChoices({});
        m_AudioEventNames.clear();
        m_RenderTexturePanel.SetResources({});
        m_RenderTexturePanel.Bind(nullptr);
        m_MaterialParameterCollectionPanel.Bind(nullptr);
        m_ProjectSettingsPanel.Bind({});
        m_ProjectSettingsPanel.SetAudio(nullptr, nullptr);
        m_ProjectSettingsPanel.SetAssetChoices({});
        m_ProjectSettingsPanel.SetAudioChangedCallback({});
        m_PluginsPanel.Bind({});
        m_UIDesigner.Bind(nullptr);
        m_MaterialEditor.Bind(nullptr);
        m_PropertiesPanel.SetImportService(nullptr);
        // The VFX documents go before the services they use (a running compile is waited for; each system's preview
        // client holds asset leases).
        m_VfxModules.Window().DiscardAll();
        m_VfxSystems.Window().DiscardAll();
        if (m_AssetImports)
        {
            if (const auto task = m_ImportProgress.Task())
                m_Progress.Dismiss(*task); // Its cancel action refers to the service.
            auto stopped = m_AssetImports->Shutdown();
            if (const auto* error = std::get_if<AssetError>(&stopped))
                CORE_ERROR("Project import shutdown: {}", error->Message);
        }
        m_VideoPreview.End(); // Its decoder holds the clip.
        m_PendingVideoTargets.Clear();
        if (m_ActiveScene)
        {
            m_Play.Discard(*m_ActiveScene);
            m_ActiveScene->SetAudioEngine(nullptr);
        }
        // Before the asset manager; the application shuts its audio engine down after the layers.
        m_PropertiesPanel.SetAudioPreview(nullptr);
        m_ContentBrowserPanel.SetAudioPreview(nullptr);
        m_AudioPreview.Bind(nullptr, nullptr);
        m_TimelinePanel.SetAudioEngine(nullptr);
        m_PendingAudio.clear();
        m_Drops.clear();
        // The ragdoll documents' preview scenes and their renderers hold asset leases: every document goes, unsaved or
        // not (the close request has asked).
        m_Ragdolls.Window().DiscardAll();
        m_Ragdolls.SetPreviewRenderer({});
        m_Ragdolls.SetAssetManager(nullptr);
        // The Play window's client holds asset leases too.
        m_PlayWindow.Close();
        Input::SetGameWindow(nullptr);
        m_GameClient.reset();
        // The UI Designer's preview and scene backdrop hold asset leases.
        m_UIDesigner.SetRenderer({}, {});
        m_UIDesigner.SetScene({}, {});
        m_UIDesigner.SetResolvers({}, {});
        m_UIDesignerScene.reset();
        if (!OffscreenSession::Current) (void)m_Preferences.Flush();
        if (m_Viewport)
        {
            m_ViewportPanel.SetContext({}, nullptr);
            if (m_MaterialPreview)
                m_MaterialPreview->SetResources({}, {});
            if (m_ThumbnailRenderer)
                m_ThumbnailRenderer->SetResources({}, {});
            m_VfxThumbnails.reset();
            m_Viewport->SetAssetManager(nullptr);
            m_ViewportPanel.SetAssetManager(nullptr);
            m_PropertiesPanel.SetAssetManager(nullptr);
            m_ProjectSettingsPanel.SetAudio(AudioSystem::Get(), nullptr);
            m_PropertiesPanel.SetRenderAssets({});
            m_MaterialEditor.SetAssetManager(nullptr);
            m_TimelinePanel.SetAssetManager(nullptr);
            m_MaterialEditor.SetUsageQuery({});
            m_MaterialEditor.SetSelectCallback({});
            m_MaterialEditor.SetPreviewRenderer(nullptr);
            m_ContentBrowserPanel.SetMaterialThumbnailProvider({});
            m_PropertiesPanel.SetMaterialThumbnailProvider({});
            m_PropertiesPanel.SetBrowserSelection({});
            m_PropertiesPanel.SetMaterialActions({});
            m_PendingSlotInstances.clear();
            m_ViewportPanel.SetHighlightSource({});
            m_ViewportPanel.SetMaterialDropCallback({});
            m_MaterialThumbnails.reset();
            m_MaterialPreview.reset();
            m_ThumbnailRenderer.reset();
            m_HierarchyPanel.SetVisibility(nullptr);
            m_Viewport.reset();
        }
        m_Assets.reset();
        m_HierarchyPanel.SetScene({});

        KANS_PROFILE_FUNCTION();
        CLIENT_INFO_TAG("Editor", "editor layer call detach");

        EditorResources::ShutDown();

        m_ActiveScene.reset();
        m_AssetTools = {};
        m_MajorTabs.SetSources(nullptr);
        m_Panels = {};
        m_AssetImports.reset();
        m_Console.Detach();
    }

    void EditorLayer::PollImports()
    {
        if (m_AssetImports)
        {
            m_Controllers.Service = m_AssetImports.get();
            // Consume source operations before Poll: a just-completed build may
            // publish a newer catalog than this retained immutable notification.
            auto changed = m_AssetImports->ConsumeRuntimeRegistryChange();
            if (const auto* error = std::get_if<AssetError>(&changed))
                Record(*error);
            else if (const auto& snapshot = std::get<std::optional<Ref<const AssetRegistry>>>(changed); snapshot)
            {
                Record(RefreshProductAssets(*snapshot));
                AssignPendingSlotInstances();
                AssignPendingCloth();
                AssignPendingRagdolls();
                m_Controllers.Assign(m_ActiveScene, !PlayingHere(), m_History);
                AssignPendingVideoTargets();
                QueueMissingSceneAssets(); // Includes newly discovered scene sources.
            }
            auto completed = m_AssetImports->Poll();
            // Before anything starts the next queued import: the reporter sees every terminal state.
            m_ImportProgress.Poll(m_Progress, *m_AssetImports, m_SceneAssetImports);
            if (const auto* error = std::get_if<AssetError>(&completed))
                Record(*error);
            else if (std::get<bool>(completed))
            {
                if (const auto done = m_AssetImports->GetSnapshot(); std::holds_alternative<EditorAssetImportSnapshot>(done))
                    if (const auto& build = std::get<EditorAssetImportSnapshot>(done).Result)
                        for (const auto& path : build->MissingSources)
                            CORE_INFO("Import: the file {} no longer exists; what it produced was removed", path);
                Record(m_Controllers.CompleteBuild());
                // Dependencies can be published even when the root build fails.
                const bool startup = bool(m_StartupProducts);
                const bool placing = m_PendingPlacement || !m_PendingAudio.empty() || !m_PendingSlotInstances.empty() ||
                                     !m_PendingCloth.empty() || !m_PendingVideoTargets.Empty() || m_PendingRagdolls.Count();
                Record(RefreshProductAssets({}, std::move(m_StartupProducts)));
                AssignPendingSlotInstances();
                AssignPendingCloth();
                AssignPendingRagdolls();
                m_Controllers.Assign(m_ActiveScene, !PlayingHere(), m_History);
                AssignPendingVideoTargets();
                PlacePendingModel();
                PlacePendingAudio();
                // The open-time sweep may have discovered previously unknown scene sources. The scene's
                // references were captured when it opened; serializing it again here froze the editor.
                Record(m_SceneAssetImports.Rematch(*m_AssetImports));
                // Publishing a catalog alone does not edit the scene. The normal edit tracker
                // still records interactions, and the controller records its own assignments.
                if (!PlayingHere() && ((!startup && !m_ImportingScene) || placing))
                    m_History.Record(*m_ActiveScene);
            }
        }
    }

    void EditorLayer::OnMinimized()
    {
        PumpTools();
#ifdef _WIN32
        if (m_Export.Busy())
        {
            PollImports();
            m_Export.Poll(m_Progress, m_ProjectFile);
            PumpExport();
        }
#endif
    }

    void EditorLayer::OnUpdate(TimeStep ts)
    {
        KANS_PROFILE_FUNCTION();
        // The startup splash runs the startup stages (OnImGuiRender); nothing else runs until then.
        if (!m_Startup.Finished())
            return;
#ifdef _WIN32
        m_Export.Poll(m_Progress, m_ProjectFile);
        if (!m_Panels.IsOpen(PanelID::ExportGame))
            m_Export.ReleasePreview();
#endif
        PumpSceneOpen();
        auto importStart = EditorLink::Clock::now();
        PollImports();
        PumpProbeBake();
        ProcessFileDrops();
        PlaceNextDrop();
        Record(m_Controllers.StartNextBuild());
        StartNextAutoImport();
#ifdef _WIN32
        PumpExport();
#endif
        PumpWaitingPlay();
        m_ImportMs = std::chrono::duration<double, std::milli>(EditorLink::Clock::now() - importStart).count();

        // The scene plays through the application's engine (silent when no device opened). Its
        // sources only sound in Play and Simulate; edit mode is silent unless a clip is previewed.
        m_ActiveScene->SetAudioEngine(AudioSystem::Get());
        m_AudioPreview.Bind(AudioSystem::Get(), m_Assets.get());
        m_AudioPreview.Update();
        // The Audio Event editor's auditions (each stops once its tab is hidden or closed).
        m_AudioEvents.Bind(m_AssetImports.get(), AudioSystem::Get(), m_Assets.get());
        m_AudioAttenuationPanel.Bind(m_AssetImports.get());
        m_ActionMarkersPanel.Bind(m_AssetImports.get());
        // The Music Set editor's audition, likewise.
        m_MusicSetPanel.Bind(m_AssetImports.get(), AudioSystem::Get(), m_Assets.get());
        if (!m_Panels.IsOpen(PanelID::MusicSet))
            m_MusicSetPanel.StopPreview();
        m_TimelinePanel.SetAudioEngine(AudioSystem::Get()); // Its preview's audio tracks.

        m_TimelinePanel.StopPreviewIfHidden(m_MajorTabs.SceneActive());
        UpdateGameInput();
        const uint64_t loads      = m_Play.GetSceneLoadCount();
        const bool     wasPlaying = PlayingHere();
        const UUID     selected   = m_HierarchyPanel.GetSelected() ? m_HierarchyPanel.GetSelected().GetUUID() : UUID(0);
        if (wasPlaying)
            m_PendingView.reset();
        m_SceneUpdate.Update(m_Play, *m_ActiveScene, ts);
        if (m_TimelinePanel.IsEditorTake() && !m_ScenePath.empty())
        {
            std::error_code error;
            if (!std::filesystem::exists(m_ScenePath, error))
                m_TimelinePanel.EndTake(error ? error.message().c_str() : "Scene deleted.");
        }
        m_TimelinePanel.TickTake(PlayingHere(),
                                 m_Play.GetSceneLoadCount() != loads,
                                 m_WaitingPlay.has_value() || m_Scripts.WaitingForPlay() || m_Unsaved.Asking() ||
                                     m_Unsaved.WaitingForSaveAs());
        m_ViewportPanel.SetTakeTime(m_TimelinePanel.TakeTime());
        UpdateFirstView();
        if (wasPlaying && !m_Play.IsActive() && !m_Play.GetLastUpdateError().empty())
        {
            m_HierarchyPanel.SetSelected(selected ? m_ActiveScene->GetEntityByUUID(selected) : Entity {});
            m_PlayErrorNotification = true;
            m_EditPending           = false;
            ResumePendingEdits();
            QueueMissingSceneAssets();
        }
        // A script loaded another scene: the selection named entities of the one it replaced.
        if (m_Play.GetSceneLoadCount() != loads)
        {
            m_HierarchyPanel.SetSelected({});
            QueueMissingSceneAssets();
        }
        auto reloadStart = EditorLink::Clock::now();
        PollScriptBuild();
        m_PluginsPanel.Poll();
        m_ReloadMs = std::chrono::duration<double, std::milli>(EditorLink::Clock::now() - reloadStart).count();
        // End the video preview on deselection or Play even when its tab is hidden.
        m_VideoPreview.Sync(m_ActiveScene.get(), m_HierarchyPanel.GetSelected(), PlayingHere());
    }

    void EditorLayer::ReleaseGameInput()
    {
        m_GameInput.Owned = false;
        ScenePlaySession::ReleaseInput(m_UIInput);
        Input::SetGameWindow(nullptr);
        // A paused scene won't sample the unfocused frame until it resumes.
        if (m_Play.GetState() == ScenePlaySession::State::Paused)
            ScriptInput::Frame(m_UIInput, {}, false);
    }

    void EditorLayer::UpdateGameInput()
    {
        using Action = ViewportInput::Action;
        const auto command = std::exchange(m_GameCommand, Action::Game);
        if (command == Action::Stop || ScriptInput::TakeQuit())
            StopPlay();
        else if (command == Action::Pause)
            TogglePause();
        else if (command == Action::Release)
            ReleaseGameInput();
        if (PlayingHere())
        {
            // The game's UI sees the pointer over the viewport image and the keys typed into it.
            auto input = m_UIInput;
            // From the window the game plays in: the viewport, or a New Editor Window.
            if (m_PlayWindow.IsOpen())
            {
                m_PlayWindow.GameInput(input);
                auto view = m_PlayWindow.GameViewport();
                if (auto window = m_PlayWindow.GetViewport())
                    view.Window = window->PlatformHandle;
                view.Desktop = true;
                m_Play.FeedUIInput(input, view);
            }
            else
            {
                input.GameFocused = m_GameInput.Owned;
                if (!input.GameFocused || ScriptInput::CursorLocked())
                    input.PointerInside = false;
                auto view    = m_ViewportPanel.GameViewport();
                view.Desktop = true;
                m_Play.FeedUIInput(input, view);
            }
            m_UIInput.Buttons = input.Buttons; // Held buttons carry over to the next frame.
            if (m_Play.GetState() != ScenePlaySession::State::Paused || m_PlayWindow.IsOpen())
                m_UIInput.NextFrame();
        }
        else
            m_UIInput = {};
    }

    bool EditorLayer::GameKeyPressed(KeyCode key)
    {
        m_GameCommand = m_GameInput.Press(key, m_UIInput.Control, m_UIInput.Shift);
        if (key == KeyCode::Escape)
            ScriptInput::AllowCursorCapture(false);
        return m_GameCommand != ViewportInput::Action::Game;
    }

    void EditorLayer::OnEvent(Event& e)
    {
        m_AudioEvents.OnEvent(e);
        // These events come from the main window. ImGui handles the other platform windows.
        if (!m_GameInput.Owned || m_PlayWindow.IsOpen() ||
            Input::GameNativeWindow() != ImGui::GetMainViewport()->PlatformHandle)
            return;
        const auto type = e.GetEventType();
        if (type == EventType::WindowResize)
        {
            const auto& resize = static_cast<WindowResizeEvent&>(e);
            if (!resize.GetWidth() || !resize.GetHeight())
            {
                ReleaseGameInput();
                ScriptInput::Frame(m_UIInput, {}, false);
            }
        }
        else if (e.IsInCategory(EventCategoryKeyboard))
        {
            e.Handled = true;
            if (m_GameCommand != ViewportInput::Action::Game ||
                (type == EventType::KeyPressed && GameKeyPressed(static_cast<KeyPressedEvent&>(e).GetKeyCode())))
                return;
            m_UIInput.Feed(e);
        }
        else if (ScriptInput::CursorLocked() && e.IsInCategory(EventCategoryMouse))
        {
            // GLFW's virtual position has no image bounds. ScriptInput samples its unbounded delta.
            if (type != EventType::MouseMoved)
                m_UIInput.Feed(e);
            e.Handled = true;
        }
    }

} // namespace Kans
