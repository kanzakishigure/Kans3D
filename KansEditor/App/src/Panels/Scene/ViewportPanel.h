#pragma once
#include <imgui.h>
#include <filesystem>
#include <functional>
#include <optional>
#include <variant>
#include "Kans3D/Renderer/View/ViewSorting.h"
#include "Kans3D/UI/UIInput.h"
#include "Panels/Physics/ClothPaintTool.h"
#include "HierarchyPanel.h"
#include "KansEditorCore/Audio/AudioSpatialEditing.h"
#include "KansEditorCore/Viewport/EditorCamera.h"
#include "KansEditorCore/Workspace/EditorViewState.h"
#include "KansEditorCore/Gizmo/GizmoTargets.h"
#include "KansEditorCore/Gizmo/Handles.h"
#include "KansEditorCore/Gizmo/ModalTransform.h"
#include "KansEditorCore/Gizmo/TransformGizmo.h"
#include "KansEditorCore/Gizmo/ViewCube.h"
#include "KansEditorCore/Physics/VehicleFieldEditing.h"
#include "KansEditorCore/Viewport/ViewportClient.h"
#include "KansEditorCore/Viewport/ViewportImage.h"
#include "KansEditorCore/Viewport/ViewportInput.h"
#include "MeshEditTool.h"
#include "Panels/VFX/VfxGizmos.h"
#include "UI/Widgets/DragCapture.h"
#include "UI/Windows/EditorMenus.h"

struct ImGuiWindow;
namespace Kans
{
    // The scene view: renders the scene from the editor camera (or the scene's
    // primary camera while playing), handles camera navigation, the transform
    // gizmo, the overlay toolbars and files dropped from the content browser.
    //
    // Navigation: right drag looks around (WASD/QE fly, Shift faster, wheel
    // changes the speed), Alt+left drag orbits, middle drag pans, the wheel
    // dollies, F frames the selection. Q/W/E/R/Y pick the tool (select, move, rotate, scale,
    // all three). The transform gizmo (Gizmo/TransformGizmo) moves the selection about its
    // median point or the active entity; Esc or a right click cancels a drag, and releasing
    // it is one undo step. The axis widget in the corner aligns or orbits the view.
    //
    // Over the view, G, R and S move, rotate and scale the selection from the pointer
    // (Gizmo/ModalTransform, as in Blender), and in face or edge mode E extrudes and moves; R
    // then is not the scale tool's key there (it still is with the pointer elsewhere, or always
    // with SetRPicksScaleTool). Physics and other authored shapes are edited with handles
    // (Gizmo/Handles) that share one hover resolution with the transform gizmo.
    class ViewportPanel
    {
        friend struct CaptureRunner;
        friend struct ViewportInputTest;

    public:
        std::function<void(std::vector<std::filesystem::path>, std::optional<glm::vec3>)> OutsideDrop;
        enum class Tool : uint8_t
        {
            Select,
            Move,
            Rotate,
            Scale,
            Transform, // Move, rotate and scale handles together.
            Rectangle
        };
        // Shows the scene's primary camera outside play mode (timeline camera cuts in preview).
        void SetPreviewSceneCamera(bool show) { m_PreviewSceneCamera = show; }
        // Play mode: where the game image is (letterboxed when the camera constrains its aspect
        // ratio) and the pointer, buttons and wheel over it, for the game's UI.
        UIViewport GameViewport() const;
        void       GameInput(UIInputState& input) const;
        void BeginGameInput(const ViewportInput* game)
        {
            m_GameInput = game;
            m_GameWindow = nullptr;
            m_GameClick = false;
        }
        bool GameClicked() const { return m_GameClick; }
        bool GameFocused() const;
        void DrawInputHint(bool recent) const;
        bool       IsFocused() const { return m_Focused; }
        // A dropped file and, for files dropped on the scene, where it should go.
        using FileDrop = std::function<void(const std::filesystem::path&, std::optional<glm::vec3>)>;
        // The published model or single sprite of a dragged file.
        using AssetResolver = std::function<AssetID(const std::filesystem::path&)>;

        explicit ViewportPanel(HierarchyPanel& hierarchy) : m_Hierarchy(hierarchy) {}

        // The viewport renders `scene` through `client` (both may be null).
        void SetContext(Ref<Scene> scene, ViewportClient* client);
        std::function<void(AssetID, std::optional<glm::vec3>)> SpriteDrop;
        void SetFileDropCallback(FileDrop callback) { m_FileDrop = std::move(callback); }
        void SetModelResolver(AssetResolver resolver) { m_ResolveModel = std::move(resolver); }
        void SetSpriteResolver(AssetResolver resolver) { m_ResolveSprite = std::move(resolver); }
        // Adds highlights other panels ask for (material slot rows) to the selection outline.
        using HighlightSource = std::function<void(ViewHighlights&)>;
        void SetHighlightSource(HighlightSource source) { m_HighlightSource = std::move(source); }
        // A material file dropped on a model part: assign it to the part's slot under the cursor.
        using MaterialDrop =
            std::function<void(Entity part, SortPart renderer, uint32_t slot, const std::filesystem::path& material)>;
        void SetMaterialDropCallback(MaterialDrop callback) { m_MaterialDrop = std::move(callback); }
        // While playing, the scene renders through its primary camera unless the
        // editor camera is chosen in the toolbar.
        void SetPlaying(bool playing) { m_Playing = playing; }
        // Play runs in a New Editor Window: this viewport keeps the editor camera and leaves the
        // scene's viewport size to that window.
        void SetGameInOwnWindow(bool own, bool visible = true)
        {
            m_PlayVisible = own && visible;
            if (own != m_GameInOwnWindow)
                m_Size = {0, 0}; // Re-applies this panel's size to the scene once the window closes.
            m_GameInOwnWindow = own;
        }
        // The grid's look (Editor Preferences > Viewports > Grid).
        void                SetGridLook(const GridSettings& grid) { m_Grid = grid; }
        const GridSettings& GetGridLook() const { return m_Grid; }
        // Viewport Options > Viewport Preferences... opens Editor Preferences at Viewports.
        void SetOpenPreferences(std::function<void()> open) { m_OpenPreferences = std::move(open); }
        // Opens one of the toolbar's dropdowns at its button in the next frame (as a click would).
        void OpenMenu(EditorMenus::ViewportMenu menu) { m_RequestedMenu = menu; }
        // The image rectangle in the panel as last drawn.
        const ViewportImageRect& GetImageRect() const { return m_Image; }
        // The render size as last drawn.
        glm::uvec2 GetRenderSize() const { return m_Size; }
        // The camera the view shows (the scene's primary camera while playing here).
        bool ShowsSceneCamera() const { return UsesSceneCamera(); }
        // The wheel row the Vehicle card has selected (-1: none), highlighted in the view.
        void SetWheelSelection(std::function<int(Entity)> selected) { m_SelectedWheel = std::move(selected); }
        // The handles of a selected particle entity's system (shown read-only unless the card's
        // "Edit asset in viewport" is on); null: none.
        void SetVfxHandles(VfxGizmos::SceneHandles* handles) { m_VfxHandles = handles; }
        // The assets audio gizmos read (attenuation assets for a source's ranges); may be null.
        void SetAssetManager(AssetManager* assets) { m_Assets = assets; }
        // Show > Visualize > Audio sources and zones: every source's and reverb zone's gizmo, not only the selection's.
        void SetShowAllAudio(bool show) { m_ShowAllAudio = show; }
        bool ShowsAllAudio() const { return m_ShowAllAudio; }
        // Show > Visualize > Occlusion rays: while on, the scene's audio engine reports the rays its
        // occlusion casts (in Play) and the view draws them. Off removes the engine's hook.
        void                                             SetShowOcclusionRays(bool show) { m_ShowOcclusionRays = show; }
        bool                                             ShowsOcclusionRays() const { return m_ShowOcclusionRays; }
        const AudioSpatialEditing::OcclusionRayRecorder& GetOcclusionRays() const { return m_OcclusionRays; }
        // The toolbar's gizmo size, pick radius and snapping (other viewports' handles use them).
        Gizmo::Settings ToolbarSettings() const;

        void Draw();

        bool          IsHovered() const { return m_Hovered; }
        // Whether a transform gizmo drag is in progress (the editor records undo steps after it).
        // Whether a transform is in progress: a gizmo or handle drag, or a modal G/R/S (the editor
        // records undo steps after it and holds back its own shortcuts).
        bool IsGizmoDragging() const
        {
            return m_TileDrag || m_Rect.Active() || m_Gizmo.IsDragging() || m_MeshTool.GetGizmo().IsDragging() ||
                   m_Modal.IsActive() || m_Handles.IsDragging() || (m_VfxHandles && m_VfxHandles->IsDragging());
        }
        // The "input captured by drag" gate (UI/DragCapture.h): this viewport's shortcuts and the
        // editor's both ask it before acting on a key.
        DragCapture Capture() const;
        bool        CapturesKey(ImGuiKey key, bool ctrl) const { return Capture().Captures(key, ctrl); }
        bool                         IsModal() const { return m_Modal.IsActive(); }
        const Gizmo::ModalTransform& GetModal() const { return m_Modal; }
        const Gizmo::HandleContext&  GetHandles() const { return m_Handles; }
        MeshEditTool&                GetMeshTool() { return m_MeshTool; }
        // The industry-standard choice for R: the scale tool even over the view (G and S stay modal).
        void SetRPicksScaleTool(bool on) { m_RPicksScaleTool = on; }
        bool RPicksScaleTool() const { return m_RPicksScaleTool; }
        // The overlay toolbar as last drawn: the left groups' right edge, the right group's left
        // edge, and how far it collapsed (0: full, 1: tight, 2: some groups in the overflow menu).
        struct ToolbarLayout
        {
            float LeftEnd = 0.0f, RightStart = 0.0f;
            int   Level = 0;
        };
        ToolbarLayout GetToolbarLayout() const { return m_ToolbarLayout; }
        // The handle ID the transform gizmo takes part in hover resolution under.
        static constexpr Gizmo::HandleId GizmoHandleId = 0x7472616E73666F72ull;
        Tool          GetTool() const { return m_Tool; }
        void          SetTool(Tool tool) { m_Tool = tool; }
        void          SetGizmoOrientation(Gizmo::Orientation orientation) { m_Orientation = orientation; }
        void          SetPivotMode(Gizmo::PivotMode mode) { m_PivotMode = mode; }
        void          SetGizmoSnap(bool snap) { m_GizmoSnap = snap; }
        const Gizmo::TransformGizmo& GetGizmo() const { return m_Gizmo; }
        bool          IsNavigating() const { return m_Navigation != Navigation::None; }
        bool                             Is2D() const { return m_ReturnCamera.has_value(); }
        void                             Set2D(bool enabled);
        void                             Place2D(Entity entity);
        bool                             SnapPlacement() const;
        std::optional<glm::vec3>         DropOrigin() const { return m_DropOrigin; }
        void                             SnapPlaced(Entity entity, bool snap);
        void                             EditRectangle(const std::vector<Entity>& targets,
                                                       Gizmo::RectHit             hit,
                                                       glm::vec2                  delta,
                                                       bool                       snap,
                                                       bool                       shift,
                                                       bool                       alt);

        void SetUnlitSprites(bool on) { m_UnlitSprites = on; }
        bool UnlitSprites() const { return m_UnlitSprites; }
        void IsolateLayer(std::optional<uint32_t> layer)
        {
            m_IsolatedLayer = layer;
            m_Refresh.Valid = false;
        }
        std::optional<uint32_t> IsolatedLayer() const { return m_IsolatedLayer; }
        void                    OrderSelection(Gizmo::OrderChange change);
        std::vector<UUID>       PickStack(glm::vec2 pixel);
        EditorCamera& GetCamera() { return m_Camera; }
        // The toolbar's and its menus' settings, saved per project (EditorViewStateStore). The
        // grid, outline, stencil and debug-normal switches are the bound scene's RenderWorld
        // settings; applied without a scene they wait for the next SetContext.
        void            SetTakeTime(std::string time) { m_TakeTime = std::move(time); }
        ViewportOptions GetViewOptions() const;
        void            ApplyViewOptions(const ViewportOptions& options);
        // The editor camera with its axis view's name, saved per scene.
        EditorViewCamera GetCameraState() const;
        void             SetCameraState(const EditorViewCamera& camera);
        // The view cube: its cells as last drawn, hover and press.
        const Gizmo::ViewCube& GetViewCube() const { return m_ViewCube; }
        void          FocusSelection();
        // Cloth painting (ClothPaintTool): the editor starts it from the Cloth card and routes
        // Ctrl+S / Ctrl+Z / Ctrl+Y to it while it runs.
        ClothPaintTool& GetClothPaint() { return m_ClothPaint; }
        bool            IsPaintingCloth() const { return m_ClothPaint.IsActive(); }

    private:
        enum class Navigation
        {
            None,
            Look,
            Orbit,
            Pan
        };

        void Resize(ImVec2 size);
        // The camera the scene is shown through (the primary camera while playing).
        bool      UsesSceneCamera() const;
        glm::mat4 ViewProjection() const;
        // Draws of every model entity, with IDs indexing `entities` (ID - 1).
        void                     PickAt(ImVec2 mouse);
        void                     Select2D(bool over);
        std::optional<glm::vec2> m_Press2D;
        bool                     m_ControlPress = false;
        std::vector<UUID>        m_LastHits, m_MenuHits;
        glm::vec2                m_LastPoint {};
        size_t                   m_Cycle = 0;
        // The entity a click at `mouse` would select (icons first, then meshes).
        Entity EntityAt(ImVec2 mouse);
        MeshEditTool::View EditView();
        void Render();
        // Icons for lights and cameras, camera frustums and light directions.
        void DrawSceneOverlays();
        // The view cube: click a face, edge or corner to look from it, drag to orbit.
        void      DrawViewCube();
        glm::vec2 ViewCubeCentre() const;
        void DrawStatsOverlay();
        // Projects a world point to the screen; false when behind the camera.
        bool ToScreen(const glm::vec3& point, ImVec2& screen) const;
        void HandleNavigation();
        void HandleShortcuts();
        void DrawToolbar();
        // One command of a toolbar dropdown (EditorMenus::Viewport), and the popup drawing it.
        void DrawMenuEntry(const EditorMenus::Entry& entry);
        void DrawMenuPopup(EditorMenus::ViewportMenu menu, const char* id);
        bool DrawPhysicsEntry(const EditorMenus::Entry& entry);
        bool DrawAudioEntry(const EditorMenus::Entry& entry);
        bool m_TileDrag = false;
        void DrawTiles(Entity selected);
        void DrawGizmo();
        Gizmo::Settings GizmoSettings() const;
        Gizmo::View     GizmoView() const;
        void            DrawGizmoReadout(const std::string& text, glm::vec2 at);
        // Modal G/R/S: starts one from the keys over the view, or runs the one in progress
        // (adding its guide lines to `draws`); true while one runs this frame.
        bool UpdateModal(std::vector<GizmoDraw>& draws);
        bool StartModal(Gizmo::Operation op, bool extrude);
        void DrawModalStatus();
        // The handle frame: input for this frame's handles, before any panel declares them.
        void BeginHandles();
        // Physics (ViewportPhysics.cpp): the selection's collider, controller and joint gizmos,
        // the Show menu's debug toggles, and the collider and hinge-limit handles.
        void DrawPhysicsOverlay();
        void PhysicsHandles(Entity selected);
        // Audio (ViewportAudio.cpp): source shapes, attenuation ranges and cones, reverb zones with
        // their fade bands, and the handles resizing shapes and fade distances.
        void DrawAudioOverlay();
        void AudioHandles(Entity selected);
        void UpdateOcclusionRays();
        void DrawOcclusionRays(ImDrawList* draw);
        // The selected particle entity's VFX handles (declared with the others), and their update
        // and draws once the hover is resolved.
        void VfxHandles(Entity selected);
        void EndVfxHandles(std::vector<GizmoDraw>& draws);
        // A world segment on the overlay, clipped at the near plane.
        void OverlaySegment(ImDrawList* draw, glm::vec3 a, glm::vec3 b, ImU32 color, float thickness) const;
        void AcceptDrop();
        // The surface under `mouse` (screen position), with its entity and material slot.
        ScenePickHit SurfaceAt(ImVec2 mouse, bool materialDrop = false);
        // A dragged material: lights up the part slot under the cursor, assigns it on drop.
        void DragMaterial(const std::filesystem::path& file, bool delivered);
        // Where a model dragged to `mouse` lands (resting on the surface under it).
        std::optional<glm::vec3> m_DropOrigin;
        glm::vec3                DropPosition(ImVec2 mouse, AssetID model, AssetID sprite = {});

        HierarchyPanel&    m_Hierarchy;
        HighlightSource    m_HighlightSource;
        MaterialDrop       m_MaterialDrop;
        // The part slot a dragged material would go to, lit up in the next frame.
        std::optional<std::pair<UUID, uint32_t>> m_DropSlot;
        // Vertex/edge/face editing of editable meshes.
        MeshEditTool       m_MeshTool;
        Ref<Scene>         m_Scene;
        ViewportClient*    m_Client = nullptr;
        FileDrop           m_FileDrop;
        AssetResolver      m_ResolveModel, m_ResolveSprite;
        // Resolve published products once per drag.
        std::filesystem::path m_DragFile;
        AssetID               m_DragModel, m_DragSprite;
        EditorCamera       m_Camera;
        std::optional<EditorCamera> m_ReturnCamera;
        const char*                 m_ReturnView   = "Perspective";
        bool                        m_UnlitSprites = false;
        std::optional<uint32_t>     m_IsolatedLayer;
        glm::vec2                   ImagePixel(ImVec2 point) const;
        Gizmo::Snap2D               m_SnapPlane;
        Gizmo::SnapIndex            m_SnapIndex;
        Gizmo::Frame2D              m_StartFrame;
        glm::bvec2                  m_MoveAxes {true, true};
        Gizmo::Plane                Plane() const;
        float                       SnapStep() const;
        float                       GuideTolerance() const;
        void                        StartSnap(const std::vector<Entity>& targets);
        void                        DrawGuides();
        void                        DrawRectangle(bool allowed);
        Gizmo::RectDrag             m_Rect;
        bool                        m_RectOwnsPointer = false;
        std::vector<UUID>           m_RectSelection;
        std::optional<glm::vec2>    m_RectPivot;
        void                        ApplyTransform(Gizmo::Delta delta);

        ImVec2     m_Min {}, m_Max {};
        glm::uvec2 m_Size {0, 0};
        bool       m_Hovered = false, m_Focused = false, m_ImageHovered = false;
        const ViewportInput* m_GameInput = nullptr;
        ImGuiWindow* m_GameWindow = nullptr;
        bool m_GameClick = false;
        Navigation m_Navigation = Navigation::None;
        bool       m_Playing = false, m_UseEditorCameraInPlay = false, m_PreviewSceneCamera = false;
        DockedViewportRefresh m_Refresh;
        bool m_PlayVisible = false;
        bool       m_GameInOwnWindow = false, m_GameView = false;
        ViewportImageRect m_Image;
        std::function<void()>                     m_OpenPreferences;
        std::optional<EditorMenus::ViewportMenu> m_RequestedMenu;

        bool          m_AmbientOcclusionDebug = false, m_BentNormalsDebug = false;
        int           m_ReflectionDebug       = 0;
        SceneViewMode m_ViewMode  = SceneViewMode::Lit;
        GridSettings  m_Grid;
        std::string   m_TakeTime;
        bool          m_ShowTake = true;
        bool          m_ShowVolumes = true, m_ShowVolumeSamples = false, m_ShowCameraProbes = false, m_ShowProbes = true, m_ShowIcons = true, m_ShowStats = false;
        // Scene render switches applied before a scene was bound (ApplyViewOptions).
        std::optional<ViewportOptions> m_PendingSceneOptions;
        // Clickable overlay icons of this frame, and the view cube's area.
        std::vector<std::pair<ImVec2, UUID>> m_Icons;
        ImVec2                               m_CubeMin {}, m_CubeMax {};
        // The view cube in the top right corner, ViewCubeHalf pixels (at scale 1) to a face.
        static constexpr float ViewCubeHalf = 27.0f;
        Gizmo::ViewCube        m_ViewCube;

        // Transform tool, orientation, pivot and snapping (the toolbar's settings).
        Tool                  m_Tool        = Tool::Move;
        Gizmo::Orientation    m_Orientation = Gizmo::Orientation::Local;
        Gizmo::PivotMode      m_PivotMode   = Gizmo::PivotMode::Median;
        bool                  m_GizmoSnap   = false;
        float                 m_GizmoSize   = 85.0f; // Axis length in pixels at scale 1.
        Gizmo::TransformGizmo m_Gizmo;
        Gizmo::GizmoTargets   m_GizmoTargets;
        // A right click that cancelled a drag; it does not start looking around too.
        bool                  m_SwallowRightClick = false;
        // Last chosen orthographic view, for the camera button's label.
        const char* m_ViewName = "Perspective";
        // The right-hand toolbar's measured width, to right-align it.
        // The right-hand group's width, full and tight (labels make them differ), from the last frame drawn so.
        float m_RightToolbarWidths[2] = {300.0f, 200.0f};
        float m_SnapMove   = 0.5f;
        float m_SnapRotate = 15.0f;
        float m_SnapScale  = 0.1f;
        // Physics debug drawing this viewport adds (an editor preference saved with the view options,
        // never in the scene). Outside play, colliders and joints are drawn from their components.
        PhysicsDebugFlags m_PhysicsView = PhysicsDebugFlags::None;
        // Handles of this viewport (physics shapes, wheels, fields, joint limits) and the hover
        // resolution they share with the transform gizmo.
        Gizmo::HandleContext       m_Handles;
        Gizmo::Input               m_HandleInput;
        VfxGizmos::SceneHandles*   m_VfxHandles = nullptr;
        AssetManager*              m_Assets       = nullptr;
        bool                                      m_ShowAllAudio = false, m_ShowOcclusionRays = false;
        AudioSpatialEditing::OcclusionRayRecorder m_OcclusionRays;
        bool                       m_VfxDeclared = false;
        // Modal G/R/S and what it transforms; whether one ran this frame (its keys and clicks
        // then do nothing else).
        enum class ModalTarget : uint8_t
        {
            None,
            Entities,
            Mesh
        };
        Gizmo::ModalTransform      m_Modal;
        ModalTarget                m_ModalTarget = ModalTarget::None;
        bool                       m_ModalThisFrame = false, m_RPicksScaleTool = false, m_HandlesWereDragging = false;
        // The toolbar's widths at each collapse level when last drawn there (0: not yet).
        float                      m_ToolbarWidths[3] = {0.0f, 0.0f, 0.0f};
        ToolbarLayout              m_ToolbarLayout;
        std::function<int(Entity)> m_SelectedWheel;
        ClothPaintTool             m_ClothPaint;
    };
} // namespace Kans
