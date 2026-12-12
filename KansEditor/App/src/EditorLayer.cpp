#include "EditorLayer.h"
#include "UI/MainWindowCommands.h"
#include <imgui.h>
#include <filesystem>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include "KansEditorCore/Components/MaterialAssignment.h"

// TestInclude
#include "Kans3D/Audio/AudioSystem.h"
#include "Kans3D/Core/Input/Input.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/ImGui/PlatformWindowFrames.h"
#include "UI/FloatingWindows.h"
#include <Kans3D/Core/Hash.h>
#include <Kans3D/Core/UUID.h>
#include "KansEditorCore/Renderer/EditorRenderFeatures.h"

namespace Kans
{
    EditorLayer::EditorLayer(std::filesystem::path                          projectFile,
                             std::shared_ptr<Launcher::WindowPlacementFlow> placements,
                             InProcessHubOpener                             openHubInProcess) :
        Layer("EditorLayer"), m_ProjectFile(std::move(projectFile)), m_Placements(std::move(placements)),
        m_OpenHubInProcess(std::move(openHubInProcess))
    {}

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
        m_ContentBrowserPanel.InstallSettingsHandler();
        m_TimelinePanel.InstallSettingsHandler();
        m_MaterialEditor.Window().InstallSettingsHandler();
        m_UIDesigner.Window().InstallSettingsHandler();
        m_VfxModules.Window().InstallSettingsHandler();
        m_VfxSystems.Window().InstallSettingsHandler();
        m_Ragdolls.Window().InstallSettingsHandler();
        m_AudioEvents.Window().InstallSettingsHandler();
        m_Controllers.Window().InstallSettingsHandler();
        // The splash keeps the window's own titlebar, so it can be moved and closed while loading.
        m_Titlebar.Attach(Application::Get().GetWindow());
        Application::Get().GetWindow().SetTitle(m_ProjectFile.stem().u8string() + " - Kans3D Editor");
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
        // Every unsaved asset of the asset editors (their windows and the major tabs) asks first, then the scene.
        MainWindowCommands::CloseRequest request;
        request.Editors       = AssetEditors();
        request.SceneModified = [this] { return m_History.IsModified(); };
        request.ConfirmScene  = [this, what](std::function<void()> then) { ConfirmDiscard(what, std::move(then)); };
        request.Close         = close ? std::move(close) : [] { Application::Get().Close(); };
        return MainWindowCommands::RequestClose(request);
    }

    void EditorLayer::BuildStartup()
    {
        // Weights roughly follow how long each stage takes on a typical project.
        m_Startup.Add("Opening the project", 3.0f, [this] { return OpenProject(); });
        m_Startup.Add("Loading project scripts", 1.0f, [this] {
            LoadProjectScripts();
            return std::nullopt;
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
            if (!m_StartupScene.empty() && std::holds_alternative<std::monostate>(m_StartupAssets))
                Record(OpenScene(KansFileSystem::GetProjectRoot() / m_StartupScene));
            // Imports of what the scene misses run in the background, in the progress popup.
            QueueMissingSceneAssets();
            return std::nullopt;
        });
        m_Startup.Add("Restoring the layout", 1.0f, [this] {
            LoadLayout();
            return std::nullopt;
        });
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
        const auto defaultEnvironment = KansFileSystem::GetResoucesFolder() / "Environment/studio_country_hall_2k.hdr";
        m_ActiveScene->GetRenderWorld().EnvironmentPath = defaultEnvironment;
        m_ActiveScene->GetRenderWorld().EnvironmentRoot = std::filesystem::current_path();
        m_PropertiesPanel.SetDefaultEnvironment(defaultEnvironment);
        m_Viewport->PrepareEnvironment();
        // Material previews share the viewport's renderer and environment; their
        // asset cache is bound when the project's assets are (RefreshProductAssets).
        m_MaterialPreview =
            CreateScope<MaterialPreviewRenderer>(m_Viewport->GetRenderer(), nullptr, m_Viewport->GetEnvironment());
        m_ThumbnailRenderer =
            CreateScope<MaterialPreviewRenderer>(m_Viewport->GetRenderer(), nullptr, m_Viewport->GetEnvironment());
        m_MaterialEditor.SetPreviewRenderer(m_MaterialPreview.get());
        m_UIDesigner.SetScene([this] { return m_ActiveScene; },
                              [this](const Ref<Scene>& scene, glm::uvec2 size) { return RenderUIDesignerScene(scene, size); },
                              [this] { return m_History.Version(); });
        m_ContentBrowserPanel.SetMaterialThumbnailProvider(
            [this](const std::filesystem::path& file, uint32_t size) { return MaterialThumbnail(file, size); });
        m_PropertiesPanel.SetMaterialThumbnailProvider(
            [this](const std::filesystem::path& file, uint32_t size) { return MaterialThumbnail(file, size); });
        m_PropertiesPanel.SetBrowserSelection([this] { return m_ContentBrowserPanel.GetSelectedFiles(); });
        m_ViewportPanel.SetHighlightSource(
            [this](ViewHighlights& highlights) { m_PropertiesPanel.AppendSlotHighlights(highlights); });
        m_ViewportPanel.SetContext(m_ActiveScene, m_Viewport.get());
        // The project's View menu and toolbar choices; scene cameras come back as scenes open.
        m_ViewState = CreateScope<EditorViewStateStore>(m_ProjectConfig.RootDirectory / m_ProjectConfig.CacheDirectory /
                                                        "Editor/ViewState.yaml");
        m_ViewState->Load();
        m_ViewportPanel.ApplyViewOptions(m_ViewState->Options());
        // Per-user editor preferences (Play options, grid look), not in the project.
        m_Preferences.Load();
        m_ViewportPanel.SetFileDropCallback(
            [this](const std::filesystem::path& file, std::optional<glm::vec3> position) {
                if (file.extension() == ".kans")
                    ConfirmDiscard("opening " + file.filename().u8string(), [this, file] { Record(OpenScene(file)); });
                else if (file.has_extension())
                    PlaceAsset(file, {}, position);
            });
        m_ViewportPanel.SetMaterialDropCallback([this](Entity part, uint32_t slot, const std::filesystem::path& file) {
            const AssetID material = FindPublishedMaterial(file);
            if (!material.IsValid())
                Record(AssetError {AssetErrorCode::InvalidArgument,
                                   file.filename().u8string() + " is not imported yet; try again once it is."});
            else if (m_ActiveScene)
                AssignMaterial(*m_ActiveScene, part, slot, material);
        });
        m_ViewportPanel.SetModelResolver([this](const std::filesystem::path& file) {
            const auto source = file.has_extension() ? FindModelSource(file) : std::nullopt;
            return source ? FindPublishedModel(*source) : AssetID {};
        });
    }

    void EditorLayer::SaveViewState()
    {
        if (!m_ViewState)
            return;
        // While the scene plays the saved Edit camera is kept (see EditorViewStateStore::Track).
        m_ViewState->Track(
            m_ViewportPanel.GetCameraState(), m_ViewportPanel.GetViewOptions(), m_Play.IsActive(), ImGui::GetTime());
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
        io.IniFilename = layout.c_str();
        // Explicit, now that every settings handler is installed and the content browser is bound.
        if (std::filesystem::exists(m_LayoutFile, ec))
            ImGui::LoadIniSettingsFromDisk(layout.c_str());
    }

    void EditorLayer::OnDetach()
    {
        CancelSceneOpen();
        Application::Get().SetCloseRequestHandler({});
        SaveViewState(); // Before play mode is discarded and the viewport unbound.
        m_Titlebar.Detach();
        PlatformWindowFrames::Uninstall();
        if (m_Placements)
            m_Placements->Remember(Application::Get().GetWindow().GetPlacement());
        if (m_ThumbnailWrite.valid())
            m_ThumbnailWrite.wait();
        m_Panels.UninstallSettingsHandler();
        m_ContentBrowserPanel.UninstallSettingsHandler();
        m_TimelinePanel.UninstallSettingsHandler();
        m_MaterialEditor.Window().UninstallSettingsHandler();
        m_UIDesigner.Window().UninstallSettingsHandler();
        m_VfxModules.Window().UninstallSettingsHandler();
        m_VfxSystems.Window().UninstallSettingsHandler();
        m_Ragdolls.Window().UninstallSettingsHandler();
        m_AudioEvents.Window().UninstallSettingsHandler();
        m_Controllers.Window().UninstallSettingsHandler();
        m_ContentBrowserPanel.Bind(nullptr);
        m_ContentBrowserPanel.SetOpenFileCallback({});
        m_ContentBrowserPanel.SetCreateMaterialCallback({});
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
        m_Controllers.Choices.clear();
        m_AudioEvents.Bind(nullptr, nullptr, nullptr);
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
        (void)m_Preferences.Flush();
        if (m_Viewport)
        {
            m_ViewportPanel.SetContext({}, nullptr);
            if (m_MaterialPreview)
                m_MaterialPreview->SetResources({}, {});
            if (m_ThumbnailRenderer)
                m_ThumbnailRenderer->SetResources({}, {});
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
            m_MaterialThumbnails.clear();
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
        m_AssetImports.reset();
        m_Console.Detach();
    }

    void EditorLayer::OnUpdate(TimeStep ts)
    {
        KANS_PROFILE_FUNCTION();
        // The startup splash runs the startup stages (OnImGuiRender); nothing else runs until then.
        if (!m_Startup.Finished())
            return;
        PumpSceneOpen();
        PollScriptBuild();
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
                m_Controllers.Assign(m_ActiveScene, !m_Play.IsActive(), m_History);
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
                Record(m_Controllers.CompleteBuild());
                // Dependencies can be published even when the root build fails.
                Record(RefreshProductAssets());
                AssignPendingSlotInstances();
                AssignPendingCloth();
                AssignPendingRagdolls();
                m_Controllers.Assign(m_ActiveScene, !m_Play.IsActive(), m_History);
                AssignPendingVideoTargets();
                if (m_PendingPlacement && m_PendingPlacementWaiting)
                    StartPendingPlacementBuild();
                else
                    PlacePendingModel();
                PlacePendingAudio();
                // The open-time sweep may have discovered previously unknown scene sources. The scene's
                // references were captured when it opened; serializing it again here froze the editor.
                Record(m_SceneAssetImports.Rematch(*m_AssetImports));
                if (!m_Play.IsActive())
                    m_History.Record(*m_ActiveScene);
            }
        }

        Record(m_Controllers.StartNextBuild());
        StartNextAutoImport();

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

        // The scene only runs in play mode; IK and saved shape keys of models without an
        // Animator still show while editing.
        m_TimelinePanel.StopPreviewIfHidden();
        if (m_Play.IsActive())
        {
            // The game's UI sees the pointer over the viewport image and the keys typed into it.
            auto input = m_UIInput;
            // From the window the game plays in: the viewport, or a New Editor Window.
            if (m_PlayWindow.IsOpen())
            {
                m_PlayWindow.GameInput(input);
                m_Play.FeedUIInput(input, m_PlayWindow.GameViewport());
            }
            else
            {
                m_ViewportPanel.GameInput(input);
                m_Play.FeedUIInput(input, m_ViewportPanel.GameViewport());
            }
            m_UIInput.Buttons = input.Buttons; // Held buttons carry over to the next frame.
            m_UIInput.NextFrame();
        }
        else
            m_UIInput = {};
        const uint64_t loads   = m_Play.GetSceneLoadCount();
        const bool     wasPlaying = m_Play.IsActive();
        const UUID     selected   = m_HierarchyPanel.GetSelected() ? m_HierarchyPanel.GetSelected().GetUUID() : UUID(0);
        const bool     updated    = m_Play.Update(*m_ActiveScene, ts);
        if (wasPlaying && !m_Play.IsActive() && !m_Play.GetLastUpdateError().empty())
        {
            m_HierarchyPanel.SetSelected(selected ? m_ActiveScene->GetEntityByUUID(selected) : Entity {});
            m_PlayErrorNotification = true;
            m_EditPending           = false;
            QueueMissingSceneAssets();
        }
        // A script loaded another scene: the selection named entities of the one it replaced.
        if (m_Play.GetSceneLoadCount() != loads)
        {
            m_HierarchyPanel.SetSelected({});
            QueueMissingSceneAssets();
        }
        // The Video Player card's preview: it ends on deselection and in Play, and requests its frame while editing.
        m_VideoPreview.Sync(m_ActiveScene.get(), m_HierarchyPanel.GetSelected(), m_Play.IsActive());
        if (!m_Play.IsActive())
            m_VideoPreview.Update(double(ts));
        if (!updated && !m_Play.IsActive())
        {
            m_ActiveScene->BeginTransformConstraintFrame();
            m_ActiveScene->UpdateModelPoses();
            // Springs and cloth on the edit pose; nothing is written to the scene.
            SecondaryMotionEditing::StepPreview(*m_ActiveScene, double(ts));
            m_ActiveScene->UpdateTransformConstraints(double(ts));
            m_ActiveScene->UpdateVfxPreview(float(ts), m_ViewportPanel.GetCamera().GetPosition());
        }
        // The viewport panel renders the scene during the UI frame.
    }

    void EditorLayer::OnEvent(Event& e)
    {
        // Editor shortcuts are handled in the ImGui frame (HandleShortcuts). While playing in the viewport,
        // keys and text typed with it focused also reach the game's UI (the pointer comes from ImGui). A New
        // Editor Window is another OS window: its keys and text come through PlayWindow::GameInput.
        // Minimized, the frames draw no UI: the Audio Event editor's audition stops now (audio still updates).
        m_AudioEvents.OnEvent(e);
        const auto type = e.GetEventType();
        if (m_Play.IsActive() && m_ViewportPanel.IsFocused() && !m_PlayWindow.IsOpen() &&
            (type == EventType::KeyPressed || type == EventType::KeyReleased || type == EventType::KeyTyped))
            m_UIInput.Feed(e);
        else if (type == EventType::KeyReleased)
            m_UIInput.Feed(e); // A key held when focus left still has to come up.
    }

} // namespace Kans
