#pragma once
#include <imgui.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "KansEditorCore/EditorAssetChoice.h"
#include "Kans3D/Renderer/UIPreviewRenderer.h"
#include "Kans3D/UI/UIInstance.h"
#include "UI/AssetEditorWindow.h"

namespace Kans
{
    class EditorAssetImportService;
    class Scene;

    // One UI asset (.kui) open in the UI Designer (UIDesignerWindow), a document with its own edits, undo history,
    // selection and view. Its parts fill the designer's inner panels: the palette of widget types, the widget tree
    // (Hierarchy), the canvas at a chosen resolution (Designer: select, move and resize widgets with snapping and
    // guides to the parent's edges and centre) and the selected widget's Details. The toolbar row holds its
    // resolution, snapping, background and preview state. The canvas shows the asset drawn as the game draws screen UI
    // (UIPreviewRenderer), over the open scene seen from its main camera, a grid or a colour; the editing overlays sit
    // on top.
    class UIDesignerPanel : public AssetEditorDocument
    {
    public:
        static constexpr const char* AnimationsPanel = "UIDesigner.Animations";
        static constexpr const char* PalettePanel    = "UIDesigner.Palette";
        static constexpr const char* WidgetTreePanel = "UIDesigner.Hierarchy";
        static constexpr const char* DesignerPanel   = "UIDesigner.Designer";
        static constexpr const char* DetailsPanel    = "UIDesigner.Details";

        enum class Backdrop
        {
            Scene,
            Grid,
            Color
        };
        // The open scene seen from its main camera without UI, at `size` pixels.
        struct SceneImage
        {
            RenderHardware::Handle<RenderHardware::Texture> Texture;
            // Nothing left to wait for: everything loaded, or what is missing has failed.
            bool Complete = false;
        };
        using SceneSource   = std::function<Ref<Scene>()>;
        using SceneRenderer = std::function<SceneImage(const Ref<Scene>&, glm::uvec2 size)>;
        // A number that changes with each edit of the open scene (its undo history version); changes
        // that history has not recorded yet (a drag) are seen through the scene's render world.
        using SceneVersion = std::function<uint64_t()>;
        // The Scene background: one image for every document sharing it (the designer's documents), rendered again
        // for another scene, size or a reopen at once, and (throttled) for edits and until the scene's assets have
        // loaded. Only a document drawing its canvas renders it.
        struct SceneBackdrop
        {
            SceneSource          Source;
            SceneRenderer        Render;
            SceneVersion         Version;
            uint64_t             VersionShown = 0, ChangesShown = 0;
            double               RenderedAt   = 0;
            SceneImage           Image;
            std::weak_ptr<Scene> Shown;
            glm::uvec2           Size {0, 0};
            uint64_t             Revision = 0; // Renders so far.
        };
        UIDesignerPanel();
        ~UIDesignerPanel() override;
        // Where the canvas image comes from (none: an empty canvas). Pass nothing before the cache goes.
        void SetRenderer(std::shared_ptr<Renderer>, std::shared_ptr<RenderAssetCache>);
        // The Scene background is rendered again for another scene or size at once, and after an edit (a new
        // version, or the main camera moved) at most a few times a second; never while the canvas's OS window is
        // minimized.
        void SetScene(SceneSource scene, SceneRenderer render, SceneVersion version = {});
        // Renders the Scene background with the documents sharing `backdrop` (it replaces this one's own).
        void ShareSceneBackdrop(std::shared_ptr<SceneBackdrop> backdrop) { m_Scene = std::move(backdrop); }
        // Drops the Scene background's image (and the preview's reference to it), e.g. when the open
        // scene is replaced; the next frame renders the new one.
        void ClearSceneBackdrop();
        // The project's UI and font assets, for nested UI instances and text laid out as the game does.
        void SetResolvers(UIAssetResolver ui, UIInstance::FontResolver fonts, UIStyleResolver styles = {});

        // Reads the file; when it cannot be read the document still names it and shows why in its panels and status
        // line (Revert tries again).
        bool Open(const std::filesystem::path& file);
        bool IsLoaded() const { return m_Loaded; }
        // Why Open failed.
        const std::string& Status() const { return m_Status; }
        void SetAssetChoices(std::vector<EditorAssetChoice> choices) { m_Choices = std::move(choices); }
        void Bind(EditorAssetImportService* service) { m_Service = service; }

        // AssetEditorDocument: the file; Save writes it and rebuilds it (false when it could not); Revert reads the
        // file again and clears the history. Every edit of the asset is an undo step once the interaction that
        // made it ends (one drag, one slider edit); the view (resolution, background, preview state, zoom) is not.
        const std::filesystem::path& GetFile() const override { return m_File; }
        void SetFile(const std::filesystem::path& file) override { m_File = file; }
        bool                         IsDirty() const override { return m_Dirty; }
        bool                         Save() override;
        void                         Revert() override;
        bool                         CanUndo() const override;
        bool                         CanRedo() const override { return !m_RedoStack.empty(); }
        void                         Undo() override;
        void                         Redo() override;
        void                         DrawPanel(const std::string& panel) override;
        void                         Update() override { TrackEdits(); }
        void                         DrawToolbarExtras() override;

        // For tests.
        UIData&                      Data() { return m_Data; }
        const std::filesystem::path& File() const { return m_File; }
        // Adds a widget of `type` under the selection (or at the root) and selects it.
        uint64_t AddWidget(UIWidgetType type);
        void     Select(uint64_t id) { m_Selected = id; }
        void     PreviewDropdown(bool show) { m_ShowPopup = show; }
        void     PreviewTooltip(bool show) { m_ShowTip = show; }
        uint64_t Selected() const { return m_Selected; }
        bool     DeleteSelected();
        bool     SelectAnimation(const std::string& name);
        bool     RenameAnimation(const std::string& name);
        void     SeekAnimation(double seconds);
        void     SetRecording(bool record) { m_Recording = record; }
        void     KeyProperty(const std::string&, glm::vec4 value);
        // A widget with everything below it. The copy goes next to the selected widget (to the root without one), gets
        // a free name there and is selected. What was copied can be pasted into every open document.
        bool     CopySelected() const;
        uint64_t Paste();
        uint64_t DuplicateSelected();
        void     CreateStyleFromWidget();
        void     SetControlProperty(const char* key, const YAML::Node& value, const char* state = nullptr);
        // Moves the selected widget by `delta` canvas pixels (or resizes its bottom-right corner).
        void MoveSelected(glm::vec2 delta, bool resize = false);
        // Anchors the selected widget to (anchorMin, anchorMax) of its parent without moving it on the canvas.
        void SetAnchors(glm::vec2 anchorMin, glm::vec2 anchorMax);
        // Moves widget `id` into `parent` as its last child (0: the root), as a drop in the Hierarchy does; false for
        // a widget that is gone or a parent inside it.
        bool Reparent(uint64_t id, uint64_t parent);
        // The laid-out canvas at the preview resolution.
        const UIInstance& Layout();
        glm::vec2         Resolution() const { return m_Resolution; }
        void              SetResolution(glm::vec2 resolution) { m_Resolution = resolution, m_LayoutDirty = true; }
        // The background chosen in the toolbar, and the one shown: Scene falls back to Grid
        // without a main camera (BackgroundNote says why).
        Backdrop           ChosenBackground() const { return m_Background; }
        void               SetBackground(Backdrop background) { m_Background = background; }
        Backdrop           Background();
        const std::string& BackgroundNote() const { return m_BackgroundNote; }
        // Why the widget tree could not be built (a nested UI asset missing, ...); empty when it was.
        const std::string& LayoutError() const { return m_LayoutError; }
        // The look the canvas shows the selected widget in (never saved; Normal: none).
        UIVisualState PreviewState() const { return m_PreviewState; }
        void          SetPreviewState(UIVisualState state) { m_PreviewState = state; }
        // Whether the selected widget has Normal / Hover / Pressed / Disabled looks.
        bool SelectionHasStates();
        // The canvas as last drawn: its top-left corner on screen, its scale and the area it fits in.
        struct CanvasView
        {
            ImVec2 Origin {0, 0};
            float  Zoom = 1;
            ImVec2 Area {0, 0};
        };
        const CanvasView& Canvas() const { return m_Canvas; }
        // A widget's rectangle on screen (x0, y0, x1, y1) as the overlays draw it.
        std::optional<glm::vec4>  ScreenRect(uint64_t id);
        // The canvas image's renderer, made when the canvas first draws (none before, or without a renderer), and
        // its last image.
        const UIPreviewRenderer*                               Preview() const { return m_Preview.get(); }
        const RenderHardware::Handle<RenderHardware::Texture>& PreviewImage() const { return m_PreviewImage; }
        glm::uvec2                                             PreviewSize() const { return m_PreviewSize; }
        uint64_t                                               SceneRenders() const { return m_Scene->Revision; }
        // Undo steps behind and ahead of the current edit.
        size_t UndoDepth() const { return m_UndoStack.size(); }
        size_t RedoDepth() const { return m_RedoStack.size(); }

    private:
        uint64_t Insert(UIWidget widget, bool copyTracks);
        // Ctrl+C, X, V and D of the canvas and of the widget tree.
        void HandleClipboardKeys();
        UIWidget* Find(uint64_t id, std::vector<UIWidget>** siblings = nullptr, UIWidget** parent = nullptr);
        const UIRuntimeWidget* RuntimeOf(uint64_t id);
        glm::vec4              ParentBounds(uint64_t id);
        void                   Changed();
        // Reads the file (false when it cannot be read or parsed).
        bool                   Load(const std::filesystem::path& file);
        // An edit becomes an undo step once the control that made it (a canvas drag, a slider, a text field) lets go
        // or another control takes over; `finish` ends it now. The dirty flag follows the saved text.
        void                   TrackEdits(bool finish = false);
        // What holds the edit in progress: the canvas drag, or ImGui's active item (0: nothing).
        uint32_t               EditHolder() const;
        // Undo / Redo while a control holds an edit: the edit ends first (it is the step they take back or keep).
        void                   EndInteraction();
        void                   ResetHistory();
        // After the data changed under the view (undo, redo, revert): a selection that is gone is dropped.
        void                   Restored();
        void                   DrawWidgetTree();
        void                   DrawPalette();
        void                   DrawTree(std::vector<UIWidget>& widgets);
        void                   DrawCanvas();
        void                   DrawBackgroundChoice();
        void                   DrawStateChoice();
        // Renders the canvas image for the canvas's zoom (cached while nothing it shows changes).
        void                   UpdatePreview(float zoom);
        ImVec2                 ToScreen(glm::vec2 canvas) const;
        void                   DrawDetails();
        void                   DrawAnimations();
        bool                   AnimationChoice(const char* label, std::string& name);
        UIAnimation*           SelectedAnimation();
        void                   RemoveAnimation();
        void                   ReplaceTrigger(const std::string& name);
        void                   KeyButton(const char* property, glm::vec4 value);
        std::string            m_Animation, m_Rename;
        ImVec2                 m_BoxStart {};
        bool                   m_SelectingKeys = false;
        std::optional<double> m_DragKeyTime;
        void                   DrawAnimationKeys(UIAnimation&, ImVec2, float, float, float);
        double                 m_AnimationTime = 0;
        size_t                 m_TrackIndex = 0, m_KeyIndex = 0;
        bool                   m_Recording = false, m_Playing = false, m_Sampling = false, m_ShowCurve = false;
        std::vector<std::pair<size_t, size_t>>      m_KeySelection;
        std::vector<std::pair<size_t, TimelineKey>> m_CopiedKeys;
        void                   DrawAnchorPresets();
        void                   DrawProperties(UIWidget& w);
        bool                   AssetCombo(const char* label, AssetType type, std::string& value, bool reset = false);

        std::vector<EditorAssetChoice> m_Choices;
        EditorAssetImportService*      m_Service = nullptr;
        std::filesystem::path          m_File;
        UIData                         m_Data;
        bool                           m_Loaded = false, m_Dirty = false;
        std::string                    m_Status;
        // Undo history: the data as each step left it (the committed edit, and its text to compare with), and the
        // text last saved.
        UIData                         m_Committed;
        std::string                    m_CommittedText, m_SavedText;
        std::vector<UIData>            m_UndoStack, m_RedoStack;
        uint32_t                       m_EditHolder = 0; // The control the uncommitted edit belongs to.
        static constexpr size_t        MaxHistory = 100;

        std::shared_ptr<UIInstance> m_Layout;
        bool                        m_LayoutDirty = true;
        glm::vec2                   m_Resolution {1920, 1080};
        uint64_t                    m_Selected = 0, m_Hovered = 0;
        bool                        m_Snap = true;
        // Canvas drag: moving or resizing the selection, with the mouse's last canvas position.
        enum class Drag
        {
            None,
            Move,
            Resize
        } m_Drag = Drag::None;
        glm::vec2              m_DragLast {0}, m_DragRest {0};
        std::vector<glm::vec4> m_Guides; // Lines drawn while dragging (x0, y0, x1, y1 in canvas pixels).
        // A Hierarchy drop (the widget, its new parent or 0 for the root), applied once the tree is drawn.
        std::optional<std::pair<uint64_t, uint64_t>> m_Drop;

        CanvasView                                      m_Canvas;
        std::shared_ptr<Renderer>                       m_Renderer;
        std::shared_ptr<RenderAssetCache>               m_PreviewAssets;
        UIStyleResolver m_StyleResolver;
        bool                                             m_ShowPopup = false, m_ShowTip = false;
        uint64_t                                         m_PreviewSelection = 0;
        std::weak_ptr<const StringTableAsset>            m_KeyTable;
        std::string                                      m_KeyFilter, m_KeyLocale;
        std::vector<std::pair<std::string, std::string>> m_KeyRows;
        uint64_t                                         m_TextWidget = 0;
        size_t                                           m_TextStart = 0, m_TextEnd = 0;
        std::string m_PreviewLocale, m_IconName;
        UIAssetResolver                                 m_UIResolver;
        UIInstance::FontResolver                        m_FontResolver;
        std::string                                     m_LayoutError;
        std::unique_ptr<UIPreviewRenderer>              m_Preview;
        RenderHardware::Handle<RenderHardware::Texture> m_PreviewImage;
        glm::uvec2                                      m_PreviewSize {0, 0};
        bool                                            m_PreviewComplete = false;
        Backdrop                                        m_Background      = Backdrop::Scene;
        std::string                                     m_BackgroundNote;
        glm::vec4                                       m_BackgroundColor {.2f, .2f, .22f, 1};
        UIVisualState                                   m_PreviewState = UIVisualState::Normal;
        bool                                            m_GamepadPreview = false;
        bool                                            m_SafePreview    = false;
        glm::vec4                                       m_SafeInsets {0};
        std::shared_ptr<SceneBackdrop>                  m_Scene;
    };
} // namespace Kans
