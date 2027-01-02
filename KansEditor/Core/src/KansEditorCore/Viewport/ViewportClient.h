#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <glm/glm.hpp>
#include "Kans3D/Renderer/Lighting/BeamSelection.h"
#include "Kans3D/Renderer/Features/RenderFeature.h"
#include "Kans3D/Renderer/View/RenderView.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Renderer/Resource/Texture.h"
#include "Kans3D/Renderer/View/ViewTarget.h"
#include "Kans3D/Scene/Scene.h"
#include "KansEditorCore/Viewport/EditorCamera.h"
#include "KansEditorCore/Workspace/EditorVisibilityStore.h"

namespace Kans
{
    class AssetManager;

    class ViewportReadback
    {
    public:
        struct Snapshot
        {
            uint32_t             Width = 0, Height = 0;
            std::vector<uint8_t> Pixels; // RGBA8, top row first, opaque.
        };
        bool Request(RenderHardware::Device&, const RenderHardware::Handle<RenderHardware::Texture>&);
        bool Pending() const { return bool(m_Snapshot); }
        std::optional<Snapshot> Poll(RenderHardware::Device&);

    private:
        RenderHardware::Handle<RenderHardware::Buffer> m_Snapshot;
        glm::uvec2                                     m_SnapshotSize {0, 0};
    };

    // One editor viewport: its render target, its feature set (editor overlays
    // plus authored material passes), its asset and environment leases, and the
    // per-frame intents (highlight, drag preview, view mode). Each frame builds a
    // fresh RenderView and renders the bound scene's world through Renderer::Render.
    class ViewportClient
    {
    public:
        // Defaults to Cache/Editor/Visibility.yaml; pass the configured project cache path when customized.
        explicit KANS_EDITOR_API ViewportClient(std::filesystem::path visibilityFile = {});
        KANS_EDITOR_API ~ViewportClient();
        ViewportClient(const ViewportClient&)            = delete;
        ViewportClient& operator=(const ViewportClient&) = delete;

        // Binds a scene. Its world takes the previous world's render settings and
        // environment, so reloading or playing a scene keeps the viewport's look.
        KANS_EDITOR_API void SetScene(Ref<Scene> scene, std::string visibilityKey = {}, bool resumeTab = false);
        const Ref<Scene>& GetScene() const { return m_Scene; }

        // The manager must outlive its use here; pass nullptr before destroying it.
        KANS_EDITOR_API void                     SetAssetManager(AssetManager* assets);
        const std::shared_ptr<RenderAssetCache>& GetAssetCache() const { return m_Assets; }

        // Loads the environment named by the bound world (IBL, skybox, BRDF LUT).
        KANS_EDITOR_API void                        PrepareEnvironment(EnvironmentPrecomputeSizes sizes = {});
        const std::shared_ptr<EnvironmentLighting>& GetEnvironment() const { return m_Lighting; }
        const std::shared_ptr<Renderer>&            GetRenderer() const { return m_Renderer; }

        std::optional<float> PreviewExposure;
        KANS_EDITOR_API void      Resize(glm::uvec2 size);
        glm::uvec2 GetSize() const { return m_Size; }
        KANS_EDITOR_API uintptr_t GetOutput() const;
        bool ShowingCameraPicture() const { return bool(m_CameraPicture); }
        // The image GetOutput shows, for sampling in another render.
        RenderHardware::Handle<RenderHardware::Texture> GetOutputTexture() const
        {
            if (m_CameraPicture)
                return m_CameraPicture->GetResource();
            return m_Target->GetColors().empty() ? RenderHardware::Handle<RenderHardware::Texture>() :
                                                   m_Target->GetColors()[0];
        }

        const ErrorBoundary& GetRenderError() const { return m_Target->GetError(); }

        RenderFeatureSet& GetFeatures() { return m_Features; }
        void              SetReflectionDebug(int mode) { m_ReflectionDebug = mode; }
        void              SetAmbientOcclusionDebug(bool enabled) { m_AmbientOcclusionDebug = enabled; }
        void              SetBentNormalsDebug(bool enabled) { m_BentNormalsDebug = enabled; }
        PathTracerSettings PathTracer;
        bool               PathBeamWarning() const { return PathOmitsBeams(*m_Target); }
        uint32_t PathSamples() const { return m_Target->PathSamples; }
        double PathSeconds() const { return m_Target->PathSeconds; }
        uint32_t ShadowMaskSlice = 0;
        bool UseProjectSpotShadows = true;
        bool                    Planar = false, UnlitSprites = false;
        std::optional<uint32_t> IsolatedLayer;
        bool               SortingColours        = false;
        bool               LayerColours          = false;
        uint32_t           VisibleRenderLayers   = UINT32_MAX;
        bool               ShowPixels            = false;
        UUID               SoloCamera            = 0;
        void              SetViewMode(SceneViewMode mode) { m_ViewMode = mode; }
        // The editor view's grid look; its plane follows the camera (see RenderEditor).
        void              SetGrid(const GridSettings& grid) { m_Grid = grid; }
        // Per-pass captures of the editor view (Frame Graph window); off by default.
        ScalabilityTier            GetQuality() const { return m_Quality; }
        void                       SetQuality(ScalabilityTier quality) { m_Quality = quality; }
        DynamicResolutionSettings& GetDynamicResolution() { return m_DynamicResolution; }
        void SetDebugCapture(GraphCaptureSettings settings) { m_Debug = std::move(settings); }
        // The editor view's capture store: display textures and pixel probes.
        std::shared_ptr<GraphCapture> GetGraphCapture() { return m_Target->GetGraphCapture(); }
        // Consumed by the next rendered frame.
        void SetHighlights(ViewHighlights highlights) { m_Highlights = std::move(highlights); }
        void SetSurroundings(std::vector<ViewShaderDraw> draws) { m_Surroundings = std::move(draws); }
        void SetPreview(AssetID prefab, const glm::mat4& transform) { m_Preview = PrefabPreview {prefab, transform}; }
        // Transform handles for the next editor frame (drawn by the TransformGizmo feature).
        void SetGizmo(std::vector<GizmoDraw> draws) { m_Gizmo = std::move(draws); }

        // Renders through the editor camera, or through the scene's primary camera
        // with no editor features (false when the scene has no camera).
        KANS_EDITOR_API void RenderEditor(const EditorCamera& camera, const std::string& name = "Editor viewport");
        KANS_EDITOR_API bool RenderGame();
        // As RenderGame, for a backdrop under UI drawn elsewhere: the scene's own screen and world
        // UI are left out, and the camera takes this target's aspect without changing the scene. A
        // camera with a fixed aspect is letterboxed (black bars) as the game view does. The image is
        // GetBackdropTexture, of this client's size.
        KANS_EDITOR_API bool                                   RenderGameBackdrop();
        const RenderHardware::Handle<RenderHardware::Texture>& GetBackdropTexture() const { return m_Backdrop; }
        // Whether the last render is incomplete for something still loading (assets that failed
        // to load are not waited for).
        KANS_EDITOR_API bool IsWaitingForAssets() const;

        // A copy of the image the viewport last rendered, read back without waiting: Request
        // records the copy, Poll returns it once the GPU has finished (then forgets it).
        using Snapshot = ViewportReadback::Snapshot;
        KANS_EDITOR_API bool    RequestSnapshot();
        bool                    HasPendingSnapshot() const { return m_Readback.Pending(); }
        KANS_EDITOR_API std::optional<Snapshot> PollSnapshot();

        EditorVisibilityStore& Visibility() { return m_Visibility; }
        // Snapshot shared by app-side overlay gatherers; includes descendants, empty in play/simulate.
        KANS_EDITOR_API const std::unordered_set<UUID>& HiddenInEditor() const;

        KANS_EDITOR_API ScenePickHit Pick(const glm::mat4&           viewProjection,
                                          glm::uvec2                 pixel,
                                          bool                       materialDrop = false,
                                          std::vector<ScenePickHit>* stack        = nullptr);
        const RenderResult& GetLastResult() const { return m_Last; }
        bool                IsOpeningScene() const { return m_Scene && m_Preparing.lock() == m_Scene; }
        KANS_EDITOR_API void         BeginSceneRenderPreparation();

    private:
        ScalabilityTier           m_Quality = ScalabilityTier::High;
        DynamicResolutionSettings m_DynamicResolution;
        KANS_EDITOR_API void      Render(RenderView view, bool editorFeatures);
        KANS_EDITOR_API bool      RenderGameView(bool backdrop);
        KANS_EDITOR_API void      RefreshEnvironment();

        std::shared_ptr<Renderer>            m_Renderer;
        std::unique_ptr<ViewTarget>          m_Target;
        Ref<Texture2D>                                  m_CameraPicture;
        RenderFeatureSet                     m_Features;
        Ref<Scene>                           m_Scene;
        std::weak_ptr<Scene>                            m_Preparing;
        bool                                            m_RenderedOpeningFrame = false;
        bool                                            m_MaterialDrawPending = false;
        std::shared_ptr<void>                           m_Preparation;
        KANS_EDITOR_API void                            EndSceneRenderPreparation();
        EditorVisibilityStore                          m_Visibility;
        bool                                           m_LastWasEditor = true;
        std::shared_ptr<RenderAssetCache>    m_Assets;
        std::shared_ptr<EnvironmentLighting> m_Lighting = std::make_shared<EnvironmentLighting>();
        EnvironmentPrecomputeSizes           m_EnvironmentSizes;
        std::filesystem::path                m_EnvironmentSource;
        glm::uvec2                           m_Size {0, 0};
        bool                                           m_AmbientOcclusionDebug = false, m_BentNormalsDebug = false;
        int                                            m_ReflectionDebug       = 0;
        SceneViewMode                        m_ViewMode = SceneViewMode::Lit;
        GridSettings                         m_Grid;
        GraphCaptureSettings                 m_Debug;
        ViewHighlights                       m_Highlights;
        ViewHighlights                       m_LastEditorHighlights;
        std::optional<PrefabPreview>         m_Preview;
        std::vector<ViewShaderDraw>          m_Surroundings;
        std::vector<GizmoDraw>               m_Gizmo;
        RenderResult                         m_Last;
        RenderHardware::Handle<RenderHardware::Texture> m_Backdrop;
        ViewportReadback                                m_Readback;

        std::chrono::steady_clock::time_point m_StartTime = std::chrono::steady_clock::now();
    };
} // namespace Kans
