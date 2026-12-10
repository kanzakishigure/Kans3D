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

namespace Kans
{
    class EditorAssetImportService;
    class Scene;

    // Edits a UI asset (.kui): a palette of widget types and the widget tree on the left, the
    // canvas at a chosen resolution in the middle (select, move and resize widgets with snapping
    // and guides to the parent's edges and centre), and the selected widget's details on the right.
    // The canvas shows the asset drawn as the game draws screen UI (UIPreviewRenderer), over the
    // open scene seen from its main camera, a grid or a colour; the editing overlays sit on top.
    class UIDesignerPanel
    {
    public:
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
        // Where the canvas image comes from (none: an empty canvas). Pass nothing before the cache goes.
        void SetRenderer(std::shared_ptr<Renderer>, std::shared_ptr<RenderAssetCache>);
        // The Scene background is rendered again for another scene, size or a reopen at once, and
        // after an edit (a new version, or the main camera moved) at most a few times a second.
        void SetScene(SceneSource scene, SceneRenderer render, SceneVersion version = {});
        // Drops the Scene background's image (and the preview's reference to it), e.g. when the open
        // scene is replaced; the next frame renders the new one.
        void ClearSceneBackdrop();
        // The project's UI and font assets, for nested UI instances and text laid out as the game does.
        void SetResolvers(UIAssetResolver ui, UIInstance::FontResolver fonts);

        void Draw();
        bool Open(const std::filesystem::path& file);
        void SetAssetChoices(std::vector<EditorAssetChoice> choices) { m_Choices = std::move(choices); }
        void Bind(EditorAssetImportService* service) { m_Service = service; }
        // Writes the file and rebuilds it.
        void Save();

        // For tests.
        UIData&                      Data() { return m_Data; }
        bool                         IsDirty() const { return m_Dirty; }
        const std::filesystem::path& File() const { return m_File; }
        // Adds a widget of `type` under the selection (or at the root) and selects it.
        uint64_t AddWidget(UIWidgetType type);
        void     Select(uint64_t id) { m_Selected = id; }
        uint64_t Selected() const { return m_Selected; }
        bool     DeleteSelected();
        // Moves the selected widget by `delta` canvas pixels (or resizes its bottom-right corner).
        void MoveSelected(glm::vec2 delta, bool resize = false);
        // Anchors the selected widget to (min, max) of its parent without moving it on the canvas.
        void SetAnchors(glm::vec2 min, glm::vec2 max);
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
        const UIPreviewRenderer*  Preview() const { return m_Preview.get(); }
        glm::uvec2                PreviewSize() const { return m_PreviewSize; }
        uint64_t                  SceneRenders() const { return m_SceneRevision; }

    private:
        UIWidget* Find(uint64_t id, std::vector<UIWidget>** siblings = nullptr, UIWidget** parent = nullptr);
        const UIRuntimeWidget* RuntimeOf(uint64_t id);
        glm::vec4              ParentBounds(uint64_t id);
        void                   Changed();
        void                   DrawToolbar();
        void                   DrawPalette();
        void                   DrawTree(std::vector<UIWidget>& widgets);
        void                   DrawCanvas();
        void                   DrawBackgroundChoice();
        void                   DrawStateChoice();
        // Renders the canvas image for the canvas's zoom (cached while nothing it shows changes).
        void                   UpdatePreview(float zoom);
        ImVec2                 ToScreen(glm::vec2 canvas) const;
        void                   DrawDetails();
        void                   DrawAnchorPresets();
        void                   DrawProperties(UIWidget& w);
        bool                   AssetCombo(const char* label, AssetType type, std::string& value);

        std::vector<EditorAssetChoice> m_Choices;
        EditorAssetImportService*      m_Service = nullptr;
        std::filesystem::path          m_File;
        UIData                         m_Data;
        bool                           m_Loaded = false, m_Dirty = false;
        std::string                    m_Status;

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

        CanvasView                                      m_Canvas;
        std::shared_ptr<Renderer>                       m_Renderer;
        std::shared_ptr<RenderAssetCache>               m_PreviewAssets;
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
        // The Scene background: rendered again for another scene, another size or a reopen, and
        // (throttled) for edits and until the scene's assets have loaded.
        SceneSource                                     m_SceneSource;
        SceneRenderer                                   m_SceneRenderer;
        SceneVersion                                    m_SceneVersion;
        uint64_t                                        m_SceneVersionShown = 0, m_SceneChangesShown = 0;
        double                                          m_SceneRenderedAt = 0;
        SceneImage                                      m_SceneImage;
        std::weak_ptr<Scene>                            m_SceneShown;
        glm::uvec2                                      m_SceneSize {0, 0};
        uint64_t                                        m_SceneRevision = 0;
    };
} // namespace Kans
