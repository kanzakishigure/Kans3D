#pragma once
#include <filesystem>
#include <functional>
#include <future>
#include <optional>
#include <set>
#include <string>
#include <vector>
#include <memory>
#include <imgui.h>
#include "KansEditorCore/Assets/EditorAssetChoice.h"
#include "KansEditorCore/Viewport/EditorCamera.h"
#include "KansEditorCore/Gizmo/Handles.h"
#include "Panels/VFX/VfxGizmos.h"
#include "KansEditorCore/Panels/VfxPreview.h"
#include "Panels/VFX/VfxSystemEditing.h"
#include "UI/Widgets/NodeCanvas.h"

namespace Kans
{
    struct ProductChangeSet;
    class EditorAssetImportService;
    class EditorPreferencesStore;

    // Edits one .vfxsystem (or one .vfxemitter as a system with that emitter), in the manner of
    // Niagara's system editor: the system overview (an emitter node graph) top-left, the preview
    // viewport with its playback bar, time scrub and statistics top-right, the selected emitter's
    // stack (Emitter Spawn/Update, Particle Spawn/Update, Event Handlers, Simulation Stages, Render)
    // below the overview, the parameters panel (with preview values, solo, mute and emit) below the
    // preview, and the compile output or the attribute spreadsheet at the bottom. The preview runs
    // the latest successful compile; a failed compile keeps it and marks it outdated.
    // Each edit is an undo step; the system compiles in the background shortly after edits and its
    // errors badge the overview node and the stack row they point to. Ctrl+S writes canonical YAML
    // and rebuilds it. Built-in templates open read-only with "Duplicate to project".
    // Its parts fill the VFX System editor's inner panels (VfxSystemEditorWindow), one per panel ID.
    class VfxSystemEditorPanel : public NodeCanvas::Host
    {
    public:
        static constexpr const char* OverviewPanel    = "VfxSystem.Overview";
        static constexpr const char* StackPanel       = "VfxSystem.Stack";
        static constexpr const char* PreviewPanel     = "VfxSystem.Preview";
        static constexpr const char* ParametersPanel  = "VfxSystem.Parameters";
        static constexpr const char* SpreadsheetPanel = "VfxSystem.Spreadsheet";
        static constexpr const char* OutputPanel      = "VfxSystem.Output";
        using Result     = VfxSystemEditing::Result;
        using StackRef   = VfxSystemEditing::StackRef;
        using InputPath  = VfxSystemEditing::InputPath;
        using AssetList  = std::function<std::vector<std::pair<AssetID, std::filesystem::path>>()>;
        // How the preview viewport looks besides its scene.
        struct PreviewLook
        {
            bool                   Grid = true;
            std::vector<GizmoDraw> Gizmo; // This frame's handles and wireframes (the TransformGizmo feature).
        };
        // A rendered preview frame: the image to show (0: none) and the GPU time of its VFX passes
        // when the device has timestamps.
        struct PreviewFrame
        {
            uintptr_t             Image = 0;
            std::optional<double> VfxGpuMilliseconds;
        };
        using PreviewRenderer =
            std::function<PreviewFrame(const Ref<Scene>&, const EditorCamera&, glm::uvec2, const PreviewLook&)>;
        static constexpr double CompileDelay = 0.3; // Seconds after the last edit.

        void Bind(EditorAssetImportService* service) { m_Service = service; }
        void SetPreferences(EditorPreferencesStore* store) { m_Preferences = store; }
        // Project modules and emitters (product ID and source file), for the library and pickers.
        void SetProjectModules(AssetList list) { m_ProjectModules = std::move(list); }
        void SetProjectEmitters(AssetList list) { m_ProjectEmitters = std::move(list); }
        void SetEmitterResolver(Vfx::EmitterResolver resolve) { m_Context.Emitters = std::move(resolve); }
        void SetMeshResolvers(Vfx::MeshResolver meshes, Vfx::SkeletonResolver skeletons)
        {
            m_Context.Meshes    = std::move(meshes);
            m_Context.Skeletons = std::move(skeletons);
        }
        void SetModuleFallback(Vfx::ModuleResolver resolve) { m_Library.SetFallback(std::move(resolve)); }
        // Where "Duplicate to project" writes; what opens a copy and what opens a module file.
        void SetProjectDirectory(std::filesystem::path directory) { m_ProjectDirectory = std::move(directory); }
        void SetOpenCallback(std::function<void(const std::filesystem::path&)> open) { m_Open = std::move(open); }
        void SetOpenModuleCallback(std::function<void(const std::filesystem::path&)> open) { m_OpenModule = std::move(open); }
        // Brings one of the editor's inner panels to the front (by its ID): the Spreadsheet after a capture.
        void SetShowPanel(std::function<void(const std::string&)> show) { m_ShowPanel = std::move(show); }
        // Renders the preview scene (without one the preview draws its overlay on a backdrop).
        void SetPreviewRenderer(PreviewRenderer render) { m_Render = std::move(render); }
        // The project's published assets, for the stack's asset pickers (vector fields, meshes,
        // materials, textures and curve modules).
        using AssetChoices = std::function<const std::vector<EditorAssetChoice>&()>;
        void SetAssetChoices(AssetChoices choices) { m_AssetChoices = std::move(choices); }
        // The scene viewport toolbar's snapping (the preview's handles use it; Ctrl inverts).
        void SetSnapSettings(std::function<Gizmo::Settings()> settings) { m_SnapSettings = std::move(settings); }

        // Recompile with the current project assets, preserving document edits and history.
        void                                RefreshAssets(const ProductChangeSet* changes = nullptr);

        bool                                Open(const std::filesystem::path& file);
        bool                                IsOpen() const { return m_IsOpen; }
        const std::filesystem::path&        GetFile() const { return m_Document.File(); }
        const std::string&                  Status() const { return m_Status; }
        VfxSystemEditing::SystemDocument&   Document() { return m_Document; }
        const VfxSystemEditing::Context&    GetContext() const { return m_Context; }
        VfxSystemEditing::ModuleLibrary&    Library() { return m_Library; }
        NodeCanvas::Controller&             Overview() { return m_Overview; }
        NodeCanvas::Graph                   BuildOverview() const;

        // The emitter whose stack shows (a handle GUID, or SystemNode for the system's own settings).
        const std::string& Selected() const { return m_Selected; }
        void               Select(const std::string& emitter);

        // Applies an edit as one undo step (or, `continuous`, as part of the step that ends when no
        // widget is active any more); its refusal becomes the status line.
        Result Apply(const std::function<Result(Vfx::System&, const VfxSystemEditing::Context&)>& edit, bool continuous = false);
        // Ends a continuous edit now (one undo step).
        void   FinishEdit();
        // A continuous edit not yet a step (the document counts as unsaved while one is in progress).
        bool   EditInProgress() const { return m_ValueEdit; }
        // A continuous edit in progress becomes its step first.
        bool   Save();
        bool   Undo();
        bool   Redo();
        // Reads the file again and clears the history (the file stays open when it cannot be read).
        bool   Revert();
        std::optional<std::filesystem::path> DuplicateToProject(const std::filesystem::path& directory);

        // "+ Add module" search for a stack, inserting at `index`.
        void                                        OpenModuleSearch(const StackRef& stack, size_t index = SIZE_MAX);
        // The dynamic input picker for an input of a use.
        void                                        OpenDynamicInputSearch(const std::string& use, const InputPath& path);
        bool                                        IsSearching() const { return m_Search.Open; }
        void                                        SetSearchQuery(std::string query) { m_Search.Query = std::move(query); }
        std::vector<VfxSystemEditing::ModuleEntry>  SearchResults() const;
        Result                                      ChooseSearch(const VfxSystemEditing::ModuleEntry& entry);

        // Curve and gradient inputs open their editor in a popup.
        void OpenCurveEditor(const std::string& use, const InputPath& path);
        void OpenGradientEditor(const std::string& use, const InputPath& path);
        bool IsEditingCurve() const { return m_CurveEdit.Open && !m_CurveEdit.IsGradient; }
        bool IsEditingGradient() const { return m_CurveEdit.Open && m_CurveEdit.IsGradient; }
        // Writes the edited gradient back to its input (continuous while a stop is dragged).
        Result SetEditedGradient(const VfxSystemEditing::Gradient& gradient, bool continuous);
        Result SetEditedCurve(const TimelineCurve& curve, bool continuous);

        // Opens the module file a use of the shown stack runs (its "Open module" link) through the module callback;
        // false when the use has no module file.
        bool OpenModule(const std::string& use);
        // Rows shown expanded (a module use GUID), and the row a diagnostic highlights.
        void Expand(const std::string& use) { m_ExpandPending.insert(use); }

        // ---- Viewport handles (VfxGizmos) ----
        // The module use whose spatial inputs get handles in the preview (a click on its band, or
        // expanding it, selects it), and a Grid3D data interface picked in the parameters panel.
        void               SelectUse(const std::string& use) { m_GizmoUse = use; }
        const std::string& SelectedUse() const { return m_GizmoUse; }
        void               SelectGrid(const std::string& grid) { m_GizmoGrid = grid; }
        VfxGizmos::Selection GizmoSelection() const;
        // One preview handle frame over the view at `min` with `size` (DrawPreview calls it each
        // frame); returns the handle and wireframe draws for the preview render.
        std::vector<GizmoDraw>       UpdatePreviewHandles(const Gizmo::Input& input, glm::vec2 min, glm::vec2 size);
        const VfxGizmos::Gizmos&     Gizmos() const { return m_Gizmos; }
        const Gizmo::HandleContext&  Handles() const { return m_Handles; }
        const Gizmo::View&           PreviewView() const { return m_PreviewView; } // As of the last handle frame.
        bool&                        ShowHandles() { return m_ShowHandles; }
        bool&                        LockBoundsCenter() { return m_LockBounds; }

        // ---- Preview ----
        VfxPreview::Session&       Preview() { return *m_Preview; }
        EditorCamera&              PreviewCamera() { return m_PreviewCamera; }
        VfxPreview::DebugOptions&  Debug() { return m_Debug; }
        PreviewLook&               Look() { return m_Look; }
        // Fits the camera to the effect's bounds (or a unit box around the origin).
        void FramePreview();
        // Mutes or solos an emitter in the preview (recompiles the preview, not the asset).
        void SetMuted(const std::string& handle, bool muted);
        void SetSolo(const std::string& handle);
        // The bottom area: the compile output or the attribute spreadsheet (its inner panel comes to the front).
        void ShowSpreadsheet(bool shown);
        bool IsShowingSpreadsheet() const { return m_ShowSpreadsheet; }
        // Spreadsheet view state: sorted column and component, and a range filter on a column.
        struct SheetState
        {
            int   SortColumn = -1, SortComponent = 0, FilterColumn = -1, FilterComponent = 0;
            bool  Ascending  = true;
            float FilterMin = -1, FilterMax = 1;
        };
        SheetState& Sheet() { return m_Sheet; }
        // The rows the spreadsheet shows, in order (sorted and filtered).
        std::vector<size_t> SheetRows() const;

        // Validation: call each frame with the time in seconds.
        void Tick(double now);
        bool IsCompiling() const { return m_Compile.valid() || m_PreviewCompile.valid(); }
        // The document revision the diagnostics and the product are of (size_t(-1): none since the file was read).
        size_t CompiledRevision() const { return m_CompiledRevision; }
        // Runs on the compile worker before each compile of the asset (tests hold one in flight).
        void SetCompileGate(std::function<void()> gate) { m_CompileGate = std::move(gate); }
        void WaitForCompile();
        const std::vector<VfxSystemEditing::StackDiagnostic>& Diagnostics() const { return m_Diagnostics; }
        // Selects the diagnostic's emitter, expands and scrolls to its row and highlights it.
        void ActivateDiagnostic(size_t index);
        const std::string& HighlightedUse() const { return m_Highlight.Use; }
        const std::string& HighlightedInput() const { return m_Highlight.Input; }

        // One inner panel's contents (by its ID) in the current window. The Preview renders only while it is drawn,
        // never while its OS window is minimized.
        void DrawPanel(const std::string& panel);
        // On the editor's toolbar row, after its Save, Revert, Undo, Redo and Find: the mode, Duplicate to project
        // for a read-only built-in, + Emitter, the compile state and the status line. The system compiles while its
        // toolbar shows (Tick).
        void DrawToolbarExtras();
        // Once a frame after the panels: the popups (search, curve and gradient editors, menus) and the end of a
        // continuous edit.
        void Update();
        // Every part in the current window in the default arrangement (no editor window around it).
        void DrawContents();

        // NodeCanvas::Host: emitter links create event handlers; the rest only moves nodes.
        bool ReadOnly() const override { return m_Document.ReadOnly(); }
        bool CanConnect(const NodeCanvas::PinRef& output, const NodeCanvas::PinRef& input, std::string* reason) override;
        void Connect(const NodeCanvas::PinRef& output, const NodeCanvas::PinRef& input) override;
        void Disconnect(const NodeCanvas::PinRef&) override;
        void DisconnectLink(size_t) override;
        void MoveLinks(const NodeCanvas::PinRef&, const NodeCanvas::PinRef&) override {}
        void InsertReroute(size_t, glm::vec2) override {}
        void Translate(const std::vector<std::string>& nodes, const std::vector<std::string>& comments, glm::vec2 delta) override;
        void ResizeComment(const std::string&, glm::vec2, glm::vec2) override {}
        void RequestSearch(const std::optional<NodeCanvas::PinRef>& from, glm::vec2 position) override;
        void ContextMenu(const NodeCanvas::Hit& hit, glm::vec2 position) override;

    private:
        void Edited();
        void EndValueEdit(); // FinishEdit, and the control holding the edit lets go.
        void TrackEdit();    // Ends the edit when its control lets go or another takes over.
        void Refresh(); // Reloads the module library.
        void DrawOverview(float width, float height);
        void DrawPreview(float height);
        void DrawPreviewToolbar();
        void DrawPreviewTimeline();
        void DrawPreviewStats();
        void DrawPreviewOverlay(ImVec2 min, ImVec2 size);
        Gizmo::Input PreviewHandleInput(ImVec2 min, ImVec2 size) const;
        void DrawPreviewControls();
        void DrawSpreadsheet();
        void UpdatePreviewProduct();
        void DrawStack();
        void DrawSystemProperties();
        void DrawEmitterProperties(const Vfx::EmitterHandle& handle, const Vfx::Emitter& effective);
        void DrawStackSection(const Vfx::EmitterHandle& handle, const Vfx::Emitter& effective, const StackRef& ref,
                              const char* title);
        void DrawModuleRow(const Vfx::EmitterHandle& handle, const Vfx::Emitter& effective, const StackRef& ref,
                           const Vfx::ModuleUse& use, size_t index);
        void DrawInputs(const Vfx::EmitterHandle& handle, const Vfx::Emitter& effective, const StackRef& ref,
                        const Vfx::ModuleUse& use, const Vfx::Module& module, const InputPath& prefix, int depth);
        void DrawHandlers(const Vfx::EmitterHandle& handle, const Vfx::Emitter& effective);
        void DrawSimulationStages(const Vfx::EmitterHandle& handle, const Vfx::Emitter& effective);
        void DrawRenderers(const Vfx::EmitterHandle& handle, const Vfx::Emitter& effective);
        void DrawParameters();
        void DrawOutput();
        void DrawSearch();
        void DrawCurvePopup();
        void DrawMenus();
        bool ValueEditor(const char* id, Vfx::Value& value, Vfx::Type kind, const Vfx::Parameter* spec);
        // An asset combo of `type` (choices filtered by type) taking a source dropped from the Content
        // Browser; a dropped asset of another type is refused in the status line. True when changed.
        bool AssetCombo(const char* id, AssetType type, AssetID& asset, float width);
        bool AssetRow(const char* label, AssetType type, AssetID& asset);
        // The asset a Content Browser drop names (a source path), when it is one of `type`; else the
        // status line says why.
        std::optional<AssetID> DroppedAsset(const ImGuiPayload& payload, AssetType type);
        std::string Handle() const; // The emitter of the stack shown ("" for the system).

        EditorAssetImportService*                          m_Service = nullptr;
        AssetList                                          m_ProjectModules, m_ProjectEmitters;
        std::filesystem::path                              m_ProjectDirectory;
        std::function<void(const std::filesystem::path&)> m_Open, m_OpenModule;
        std::function<void(const std::string&)>           m_ShowPanel;

        VfxSystemEditing::SystemDocument m_Document;
        VfxSystemEditing::ModuleLibrary  m_Library;
        VfxSystemEditing::Context        m_Context;
        NodeCanvas::Controller           m_Overview;
        std::map<std::string, glm::vec2> m_Positions;
        std::string                      m_Selected;
        bool        m_IsOpen = false, m_ValueEdit = false;
        size_t      m_ShownEmitters = 0; // What the overview drew last.
        ImGuiID     m_EditHolder = 0; // The control holding the continuous edit.
        std::string m_Status;

        struct SearchState
        {
            bool        Open = false, Focus = false, Dynamic = false;
            StackRef    Stack;
            size_t      Index = SIZE_MAX;
            std::string Use;
            InputPath   Path;
            Vfx::Type   Kind = Vfx::Type::Float;
            std::string Query;
            int         Highlight = 0;
        } m_Search;
        struct CurveState
        {
            bool                       Open = false, Requested = false, IsGradient = false;
            std::string                Use;
            InputPath                  Path;
            VfxSystemEditing::Gradient Gradient;
            TimelineCurve              Curve;
        } m_CurveEdit;
        struct Highlight
        {
            std::string Use, Input;
            double      Until  = 0;
            bool        Scroll = false;
        } m_Highlight;
        std::set<std::string> m_ExpandPending;
        // Context menus requested while drawing.
        std::string m_MenuEmitter, m_MenuUse;
        bool        m_EmitterMenuRequested = false, m_UseMenuRequested = false, m_AddEmitterRequested = false;
        std::string m_RenameEmitter, m_RenameParameter;
        char        m_RenameBuffer[128] {};
        // Drag-and-drop of module rows.
        std::string m_DragUse;

        // Compile: debounced after edits, run in the background; the product feeds the preview.
        size_t                                       m_SeenRevision = size_t(-1), m_CompiledRevision = size_t(-1);
        size_t                                       m_PendingRevision = 0;
        double                                       m_EditTime = 0, m_Now = 0;
        struct Compilation
        {
            Vfx::CompileResult Result;
            std::set<AssetID>  Inputs;
            bool               Missing = false;
        };
        std::future<Compilation> m_Compile;
        std::set<AssetID>        m_Inputs, m_ChangedDuringCompile;
        bool                     m_MissingAsset = false;
        // Compiles started before the file was read again: their results are dropped.
        bool                                         m_DiscardCompile = false, m_DiscardPreviewCompile = false;
        std::function<void()>                        m_CompileGate;
        Vfx::System                                  m_PendingSystem, m_CompiledSystem;
        std::optional<Vfx::CompiledSystem>           m_Product; // The last compile's product when it succeeded.
        std::string                                  m_CompileFailure;
        // The preview's own compile of the masked system (solo and mute), and what it is for.
        std::future<Vfx::CompileResult>              m_PreviewCompile;
        std::pair<size_t, uint64_t>                  m_PreviewKey {size_t(-1), 0}, m_PreviewCompileKey {size_t(-1), 0};

        // Preview viewport.
        PreviewRenderer                          m_Render;
        std::unique_ptr<VfxPreview::Session>     m_Preview = std::make_unique<VfxPreview::Session>();
        EditorCamera                             m_PreviewCamera;
        VfxPreview::DebugOptions                 m_Debug;
        PreviewLook                              m_Look;
        bool                                     m_PreviewFramed = false, m_ShowSpreadsheet = false, m_SliceInset = true;
        void                                     ApplyBackground();
        EditorPreferencesStore*                  m_Preferences     = nullptr;
        bool                                     m_SolidBackground = true;
        glm::vec3                                m_Background {};
        float                                    m_SunYaw = 40, m_SunPitch = -50;
        bool                                     m_Sun = true;
        int                                      m_EmitCount = 10;
        SheetState                               m_Sheet;
        int                                      m_SheetFrame = -10;
        // Viewport handles over the preview: the selected use, the shared hover resolution, and
        // whether a right click cancelled a drag (it does not orbit then).
        VfxGizmos::Gizmos                        m_Gizmos;
        Gizmo::HandleContext                     m_Handles;
        Gizmo::View                              m_PreviewView;
        std::string                              m_GizmoUse, m_GizmoGrid;
        bool                                     m_ShowHandles = true, m_LockBounds = false, m_SwallowRight = false;
        std::function<Gizmo::Settings()>         m_SnapSettings;
        AssetChoices                             m_AssetChoices;
        std::vector<VfxSystemEditing::StackDiagnostic> m_Diagnostics;
    };

    // The "New VFX System" and "New VFX Emitter" dialogs.
    class VfxSystemCreateDialog
    {
    public:
        using AssetList = VfxSystemEditorPanel::AssetList;
        void OpenSystem(const std::filesystem::path& directory);
        void OpenEmitter(const std::filesystem::path& directory, AssetList parents = {});
        // The created file once the dialog creates it.
        std::optional<std::filesystem::path> Draw();

    private:
        std::filesystem::path                                  m_Directory;
        bool                                                   m_Requested = false, m_Emitter = false;
        char                                                   m_Name[96]  = "NewSystem";
        int                                                    m_Choice    = 0; // 0: empty; then templates or parents.
        std::vector<VfxSystemEditing::Template>                m_Templates;
        std::vector<std::pair<AssetID, std::filesystem::path>> m_Parents;
        std::string                                            m_Error;
    };
} // namespace Kans
