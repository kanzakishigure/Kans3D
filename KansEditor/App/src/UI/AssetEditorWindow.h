#pragma once
#include <array>
#include "KansEditorCore/Autosave.h"
#include <imgui.h>
#include "KansEditorCore/Panels/ContentBrowser/BrowserModel.h"
#include <imgui_internal.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "KansEditorCore/EditorPreferences.h"
#include "KansEditorCore/UnsavedChanges.h"
#include "PanelManager.h"
#include "Titlebar.h"

namespace Kans
{
    // One asset open in an asset editor window: a document tab with its own state (edits, undo, view).
    class AssetEditorDocument
    {
    public:
        virtual ~AssetEditorDocument() = default;
        virtual bool IsStartPage() const { return false; }

    private:
        friend class AssetEditorWindow;
        uint64_t m_LastUse = 0;

    public:
        virtual const std::filesystem::path& GetFile() const = 0;
        // Its file has another path now (renamed or moved in the Content Browser); edits and history stay.
        virtual void SetFile(const std::filesystem::path& file) = 0;
        // The tab's name: the file's name without its extension.
        virtual std::string GetName() const { return GetFile().stem().u8string(); }
        virtual bool        IsDirty() const = 0;
        virtual AutosaveSource CaptureAutosave() = 0;
        // Writes the asset; false when it could not (the document stays unsaved).
        virtual bool Save()   = 0;
        virtual void Revert() = 0;
        // Whether Revert has a file to read again (the toolbar's Revert is disabled otherwise).
        virtual bool CanRevert() const { return true; }
        virtual bool CanUndo() const = 0;
        virtual bool CanRedo() const = 0;
        virtual void Undo() = 0;
        virtual void Redo() = 0;
        // The contents of one of the window's inner panels (by its id) for this document.
        virtual void DrawPanel(const std::string& panel) = 0;
        // Once a frame while the document is the window's active tab, after its panels (edit tracking).
        virtual void Update() {}
        // The document's own controls on the toolbar's row, after the editor's buttons.
        virtual void DrawToolbarExtras() {}
        // Its tab has closed: what it plays or holds stops now (the document is freed at the next frame boundary).
        virtual void Closed() {}
    };

    // Tabs in a titlebar band, drawn the same way everywhere: an asset editor window's document tabs and the main window's
    // major tabs (MajorTabs). Each has an icon, its name and, when it can close, a close button.
    struct BandTab
    {
        const char* Icon = "";
        std::string Name;
        std::string Tooltip;
        bool        Closable = true;
        // Names the tab across frames (its document); a tab with a key and Movable can be dragged: along the row it
        // reorders, off the row (DockTabDetachThreshold) it leaves it.
        const void* Key     = nullptr;
        bool        Movable = false;
    };
    enum class BandTabsFit
    {
        Clip,             // Tabs that do not fit are left out.
        ShrinkThenScroll, // Tabs shrink to a narrowest width, then the row scrolls; the active tab is always shown.
    };
    struct BandTabsState
    {
        std::vector<std::pair<ImRect, ImRect>> Rects; // Each drawn tab and its close button (visible parts).
        float                                  Scroll = 0.0f;
        ImRect                                 Area;  // The row the tabs are drawn in (left to right, top to bottom).
        // The tab held by the left button since it was pressed on it, and whether it is off the row now.
        const void* Held     = nullptr;
        bool        Detached = false;
        ImVec2      Grab {}; // The mouse inside the held tab when it was pressed.
        // The held tab, off its row (its ghost follows the mouse).
        const void* DetachedKey() const { return Held && Detached ? Held : nullptr; }
    };
    struct BandTabsResult
    {
        std::optional<size_t> Activated, Closed;
        float                 Right = 0.0f; // The right edge of the last tab drawn.
        // A held tab dragged along the row to another place (indices into the tabs), and one released off the row
        // (where the mouse was).
        std::optional<std::pair<size_t, size_t>> Reordered;
        std::optional<size_t>                    Dropped;
        ImVec2                                   DropAt {};
        // A right click on the tab: its context menu is to open.
        std::optional<size_t> ContextMenu;
    };
    // Where a tab dropped at `x` goes among the tabs drawn in `state` (not before the first movable one, `first`),
    // `held` being the dragged tab's index in the row (none: it comes from another row).
    size_t BandTabsInsertIndex(const BandTabsState& state, std::optional<size_t> held, float x, size_t first);
    // The window under the mouse (its root, a panel's dock host): a dropped tab goes to the row of the window it is
    // over, not to a row another window covers there. The preview and the drop both ask it.
    ImGuiWindow* BandTabsHoveredWindow();
    // The drop target over a row a dragged tab from another row would join at `index`: the overlay's tab bar frame
    // and a line where it lands.
    void DrawBandTabsDropTarget(const BandTabsState& state, size_t index);
    // An asset tab's context menu, in a popup: Move to the other host (when `MoveLabel` is set), Close, Close Others and
    // Close All (Close Others only for a tab that cannot close). Returns the item chosen; `items` keeps each item's
    // label and place (for tests).
    enum class BandTabCommand
    {
        None,
        Move,
        Close,
        CloseOthers,
        CloseAll,
    };
    struct BandTabMenu
    {
        const char* MoveIcon  = "";
        const char* MoveLabel = nullptr;
        bool        Closable  = true;
        bool        Enabled   = true; // Not while an unsaved prompt waits.
    };
    using BandTabMenuItems = std::vector<std::pair<std::string, ImRect>>;
    BandTabCommand DrawBandTabMenu(const BandTabMenu& menu, BandTabMenuItems& items);
    ImRect         BandTabMenuItem(const BandTabMenuItems& items, const std::string& label);

    // Draws `tabs` between `left` and `right` from `top` to `bottom` of the current window's band; each drawn tab is a
    // client region of `titlebar`. A press on a tab activates it; its close button (and, with `middleClickCloses`, a
    // middle click on the tab) closes it; a right click asks for its context menu. With `canDrag`, a movable tab is
    // dragged (a drag in progress ends without effect once it is false: an unsaved prompt opened).
    BandTabsResult DrawBandTabs(const std::vector<BandTab>& tabs, size_t active, float top, float bottom, float left,
                                float right, Titlebar& titlebar, BandTabsState& state, BandTabsFit fit,
                                bool middleClickCloses = false, bool canDrag = false);

    // An asset editor window, as Unreal's: an OS window of its own with the Kans3D titlebar (the native frame on
    // Windows), which never docks into the main window and takes none of its panels. Its title row holds the Kans3D
    // icon, the window's menus (File, Edit, Asset, Window), a tab per open document and the window buttons; below it
    // the active document's toolbar, the window's own dock layout of inner panels (they dock, collapse and go to a
    // sidebar as the main window's panels, but only inside this window), and a status bar with the main window's
    // drawers. The inner layout belongs to the window, not to a document, and is saved in imgui.ini.
    // A kind of asset editor gives the inner panels and fills them per document (AssetEditorDocument).
    //
    // The kind's documents live in one of two hosts: this OS window, or the main window, where each is a major tab
    // (MajorTabs) showing the same toolbar, menus, inner layout and status bar under the main window's band. The inner
    // layout is the kind's, one for both hosts: it is drawn in one host at a time (LayoutHost), the other host showing
    // its toolbar and a note with a button that brings the panels to it.
    class AssetEditorWindow
    {
    public:
        struct InnerPanel
        {
            std::string      ID; // Unique in the editor: the window's kind, a dot and the panel's name.
            std::string      Title;
            const char*      Icon     = "";
            PanelDock        Dock     = PanelDock::Center;
            bool             Closable = true;
            ImGuiWindowFlags Flags    = 0;
            // In the default layout: under this panel (by its ID), taking `UnderShare` of its area's height.
            std::string Under;
            float       UnderShare = 0.5f;
        };
        struct Config
        {
            std::string             Kind;  // Names the window, its imgui.ini sections and its panels' dock class.
            std::string             Title; // The OS window's title.
            const char*             DocumentIcon = "";
            std::vector<InnerPanel> Panels;
            // The default inner layout's shares (see PanelManager::SetDefaultShares).
            float LeftShare = 0.3f, RightShare = 0.25f, BottomShare = 0.25f;
        };
        // The toolbar's buttons, left to right.
        enum class Action
        {
            Save,
            Revert,
            Undo,
            Redo,
            FindInContentBrowser,
        };
        static const char* ActionName(Action action);

        explicit AssetEditorWindow(Config config);
        ~AssetEditorWindow();
        AssetEditorWindow(const AssetEditorWindow&)            = delete;
        AssetEditorWindow& operator=(const AssetEditorWindow&) = delete;

        // A drawer on the status bar, opening a main-window panel (Content Browser, Console) over this window's
        // layout; it never docks here. Call before InstallSettingsHandler.
        void AddDrawer(const PanelSpec& spec, std::function<void()> draw, ImGuiKeyChord shortcut = 0);
        // Find in Content Browser shows the document's file in the main window's Content Browser.
        void SetFindInContentBrowser(std::function<void(const std::filesystem::path&)> find) { m_Find = std::move(find); }
        // The inner layout in imgui.ini; install before the first frame, uninstall before the window is destroyed.
        void InstallSettingsHandler();
        void UninstallSettingsHandler() { m_RecentSettings.Detach(); m_Panels.UninstallSettingsHandler(); }

        using Path = std::filesystem::path;
        struct StartActions
        {
            std::function<void()> Create;
            std::function<std::vector<Path>()> Browse;
            std::function<void(const Path&)> Open;
            // Ragdolls are generated from an imported model.
            std::function<std::vector<Path>()> Models;
            std::function<void(const Path&)> CreateFromModel;
            std::function<ImU32(const Browser::Entry&, ImVec2, ImVec2)> DrawPreview;
        };
        void SetStartActions(StartActions actions) { m_Start = std::move(actions); }
        void ShowEditor();
        ImRect StartItem(size_t index) const { return index < m_StartItems.size() ? m_StartItems[index] : ImRect{}; }
        ImRect StartSearch() const { return m_StartSearchRect; }
        ImRect StartBack() const { return m_StartBack; }
        size_t StartFilterRuns() const { return m_StartFilterRuns; }
        // Only file documents are instances of the kind's concrete panel class.
        template<class T> std::vector<T*> FileDocuments() const
        {
            std::vector<T*> result;
            for (const auto* list : {&m_Documents, &m_MainDocuments})
                for (const auto& doc : *list)
                    if (!doc->IsStartPage())
                        result.push_back(static_cast<T*>(doc.get()));
            return result;
        }

        // Where Open puts a new document: from the user's Editor Preferences (Asset editor open location, and where this
        // kind was last) once they are bound, else this window. Opening a document in a host remembers it as the
        // kind's last host (RememberHost, also for a tab moved between hosts).
        void            SetPreferences(EditorPreferencesStore* store) { m_Preferences = store; }
        AssetEditorHost ChooseHost() const;
        void            RememberHost(AssetEditorHost host);

        // Adds the document as a tab in the host ChooseHost gives: of the window (opening it, and bringing it to the
        // front), or of the main window. A document whose file is open already (in either host) only focuses its tab.
        // Returns the document shown.
        AssetEditorDocument& Open(std::unique_ptr<AssetEditorDocument> document);
        AssetEditorDocument& Open(std::unique_ptr<AssetEditorDocument> document, AssetEditorHost host);
        // Adds the document as a tab in the host ChooseHost gives without making it the active tab there or bringing
        // the host to the front (a document a tool needs while the user stays where they are; the window opens when
        // it had no tab). A document whose file is open already stays as it is. Returns the document.
        AssetEditorDocument& OpenInBackground(std::unique_ptr<AssetEditorDocument> document);
        // Focuses the tab of the open file in its host (and brings the host to the front); false when it is not open.
        bool                           Focus(const std::filesystem::path& file);
        std::optional<AssetEditorHost> HostOf(const std::filesystem::path& file) const;
        // In either host.
        AssetEditorDocument* Find(const std::filesystem::path& file) const;
        // A file or folder was renamed or moved: the documents of the files go on with the new paths.
        void                 FileMoved(const std::filesystem::path& from, const std::filesystem::path& to);
        bool                 IsOpen() const { return !m_Documents.empty(); }
        size_t               DocumentCount() const { return m_Documents.size(); }
        AssetEditorDocument& GetDocument(size_t index) const { return *m_Documents[index]; }
        AssetEditorDocument* Active() const;
        size_t               ActiveIndex() const { return m_Active; }

        // Closes the tab; a document with unsaved changes asks first (Save, Don't Save, Cancel). The last tab closes
        // the window.
        void CloseDocument(size_t index);
        void CloseDocument(AssetEditorHost host, size_t index);
        // Closes every tab of both hosts, asking about each unsaved one in turn; `then` runs once all are closed (not
        // when one was cancelled). The window's close button and the main editor's closing use it.
        void CloseAll(std::function<void()> then = {});
        // The same for one host's tabs only (the window's close button closes the window's).
        void CloseAll(AssetEditorHost host, std::function<void()> then = {});
        // The same for one host's tabs but `keep` (a tab's Close Others).
        void CloseOthers(AssetEditorHost host, const AssetEditorDocument* keep, std::function<void()> then = {});
        // Frees every document of both hosts now, unsaved or not, without asking (the editor shutting down once its
        // close request was answered); a prompt or a close in progress is dropped.
        void DiscardAll();
        // In either host.
        bool HasUnsavedChanges() const;
        // Waiting for the user's answer about unsaved changes.
        bool IsAsking() const { return m_PromptRequested || m_Unsaved.Asking(); }

        // Runs an action on the active document of the window, or of `host` (the toolbar's buttons and the menus).
        void Run(Action action);
        void Run(AssetEditorHost host, Action action);
        // The host whose document the running action is for (Find in Content Browser shows the browser there).
        AssetEditorHost ActionHost() const { return m_ActionHost; }
        // Saves the unsaved documents of both hosts.
        void SaveAll();

        // Draws the window and its panels (nothing while no document is open).
        void Draw();
        // The window or one of its panels has the keyboard: Ctrl+S, Ctrl+Z and Ctrl+Y act on the active document,
        // Ctrl+Space toggles the Content Browser drawer here.
        // Resolved when asked, from the window that has the keyboard now.
        bool HasFocus() const { return KeyboardHere(); }
        void HandleShortcuts();

        // At the frame boundary, before either host draws: the documents closed during the last frame are freed (a
        // closed document stays valid until then, for whoever still holds it this frame) and the host the inner layout
        // is drawn in is fixed for the frame. MajorTabs calls it once it is driving the editor (SetFrameDriven); else
        // Draw does.
        void BeginFrame();
        void SetFrameDriven(bool driven) { m_FrameDriven = driven; }

        // ---- Moving a document between the hosts (a tab dragged across, or its context menu) ----
        // Moves the document into `to`'s tabs (at `index`, else the end) at the next frame boundary, as the same
        // object: its unsaved edits, undo history, selection and view go with it. It becomes the active tab there and
        // brings the inner layout along; the kind's last host is now `to` (RememberHost). Moving into this window
        // while it is closed opens it (at `openAt`, the cursor, when given); the window's last tab leaving closes it.
        // Within one host it only reorders. A document an unsaved prompt asks about stays.
        void Move(const AssetEditorDocument* document, AssetEditorHost to, std::optional<size_t> index = std::nullopt,
                  std::optional<ImVec2> openAt = std::nullopt);
        // The moves asked for since the last frame boundary (BeginFrame applies them too).
        void ApplyMoves();
        // A tab of this window released off its row in the last frame, and where (the main window's major tabs take
        // it when it is over their strip; nothing happens elsewhere).
        struct TabDrop
        {
            const AssetEditorDocument* Document = nullptr;
            ImVec2                     At {};
            const ImGuiWindow*         Over = nullptr; // BandTabsHoveredWindow on the release.
        };
        std::optional<TabDrop> TakeTabDrop() { return std::exchange(m_TabDrop, std::nullopt); }
        // The document whose tab is dragged off this window's row now (its ghost follows the mouse).
        const AssetEditorDocument* DetachedTab() const;
        // Where a tab dropped at `point` joins this window's row (none when the window or its row is not there, or another
        // window covers it).
        std::optional<size_t> WindowTabDropIndex(ImVec2 point) const;
        // This frame, a main-window tab of this kind is dragged off its strip: the window's row is a drop target.
        void SetIncomingTab(bool incoming) { m_Incoming = incoming; }
        // A tab of this window is held by the mouse (for tests).
        bool HoldsTab() const { return m_Tabs.Held != nullptr; }

        // ---- The main window's host (MajorTabs) ----
        size_t               MainDocumentCount() const { return m_MainDocuments.size(); }
        AssetEditorDocument& GetMainDocument(size_t index) const { return *m_MainDocuments[index]; }
        AssetEditorDocument* MainActive() const;
        size_t               MainActiveIndex() const { return m_MainActive; }
        void                 SetMainActive(size_t index);
        // A document was opened or focused in the main window, or one there asks before closing, since the last call:
        // its major tab is to become the active one.
        bool TakeMainActivation() { return std::exchange(m_MainActivation, false); }
        // Once a frame before either host draws: whether a main-window tab of this kind is the active major tab. A
        // tab that becomes active takes the inner layout.
        void ShowInMain(bool shown);
        bool IsShownInMain() const { return m_MainShown; }
        // The host the inner layout (and its drawers) is drawn in this frame (fixed by BeginFrame), and moving it there
        // (from the next frame).
        AssetEditorHost LayoutHost() const;
        void            ShowLayoutIn(AssetEditorHost host) { m_PreferredLayout = host; }
        // In the main window while a tab of this kind is the active major tab: the menus in its band, then (under the
        // band, in the host window) the toolbar, the inner layout and the status bar, and the inner panels after the
        // host window ends.
        void DrawMainMenus();
        void DrawMainContent();
        void DrawMainPanels();
        // Ctrl+S, Ctrl+Z and Ctrl+Y on the main window's active document of this kind, Ctrl+Space on its drawer; not
        // while this window has the keyboard (it handles its own).
        void HandleMainShortcuts();

        // Whether the viewport is the OS window of an asset editor window.
        static bool OwnsViewport(const ImGuiViewport* viewport);
        const std::string& WindowName() const { return m_WindowName; }
        ImGuiViewport*     GetViewport() const { return m_Viewport; }
        ImGuiWindow*       HostWindow() const;
        const Titlebar&    GetTitlebar() const { return m_Titlebar; }
        PanelManager&      Panels() { return m_Panels; }
        const Config&      GetConfig() const { return m_Config; }
        ImGuiID            DockSpace() const { return m_DockSpace; }
        ImGuiID            DockClass() const { return m_Class; }
        // For tests: the toolbar's buttons and the document tabs as the last frame drew them (screen pixels).
        struct Button
        {
            Action Kind;
            ImRect Rect;
            bool   Enabled = true;
        };
        const std::vector<Button>& ToolbarButtons() const { return m_Buttons; }
        // The main host's toolbar buttons and the menus its band drew last frame.
        const std::vector<Button>&      MainToolbarButtons() const { return m_MainButtons; }
        const std::vector<std::string>& MainMenuNames() const { return m_MainMenus; }
        ImRect                     TabRect(size_t index) const;
        ImRect                     TabCloseRect(size_t index) const;
        ImRect                     MenuBarRect() const { return m_Band; }
        // The unsaved-changes prompt's Save, Don't Save and Cancel buttons while it is open (empty otherwise).
        ImRect PromptButton(UnsavedChanges::Choice choice) const { return m_PromptButtons[int(choice)]; }
        bool   IsPromptOpen() const { return m_PromptOpen; }
        // The window's tab context menu item with `label` while it is open (empty otherwise).
        ImRect TabMenuItem(const std::string& label) const { return BandTabMenuItem(m_MenuItems, label); }
        // The hosts the inner layout was drawn in during frame `LayoutFrame` (the last frame that drew it).
        const std::vector<AssetEditorHost>& LayoutDrawnIn() const { return m_LayoutDrawnIn; }
        int                                 LayoutFrame() const { return m_LayoutFrame; }

    private:
        using DocumentList = std::vector<std::unique_ptr<AssetEditorDocument>>;
        DocumentList&        Documents(AssetEditorHost host) { return host == AssetEditorHost::MainWindow ? m_MainDocuments : m_Documents; }
        size_t&              ActiveSlot(AssetEditorHost host) { return host == AssetEditorHost::MainWindow ? m_MainActive : m_Active; }
        AssetEditorDocument* ActiveIn(AssetEditorHost host) const;
        size_t               TotalDocuments() const { return m_Documents.size() + m_MainDocuments.size(); }
        void                 DrawTitleRow(bool owned, bool native, bool maximized);
        void                 DrawMenus(AssetEditorHost host);
        void                 DrawTabs(float left, float right);
        void                 DrawToolbar(AssetEditorHost host);
        // The inner layout's area in a host that does not show it: a note and a button bringing the panels here.
        void                 DrawLayoutElsewhere(AssetEditorHost host);
        // The inner panels, drawers and sidebar of the host showing the layout, then its document's Update.
        void                 DrawLayoutPanels();
        void                 DrawPrompt(ImGuiViewport* viewport, ImVec2 centre);
        // The prompt about a main-window document: over the main window whichever major tab is active.
        void                 DrawMainPrompt();
        void                 RemoveDocument(AssetEditorHost host, size_t index);
        void                 RemoveDocument(const AssetEditorDocument* document);
        bool                 Holds(const AssetEditorDocument* document) const;
        AssetEditorHost      ComputeLayoutHost() const;
        bool                 KeyboardHere() const;
        // The window, shown this frame or the last (before its Begin this frame).
        ImGuiWindow*         HostWindowAnyFrame() const;
        // Once a frame at most: Ctrl+S, Ctrl+Z and Ctrl+Y reach one host's document only.
        bool                 TakeShortcutFrame();
        void ContinueClosingAll();
        // The inner layout's dock space and status bar, in the host drawing them.
        void DrawLayout(AssetEditorHost host);
        void DrawTabMenu();
        void PlaceOnMonitor();

        void Touch(AssetEditorDocument* document);
        void RefreshStartFiles();
        void FilterStartFiles();
        void DrawStartPage();
        void ActivateDocument(AssetEditorHost host, size_t index);
        StartActions m_Start;
        uint64_t m_UseCounter = 0;
        std::vector<Path> m_Recent, m_Choices;
        std::array<char, 256> m_StartSearch {};
        ImRect m_StartSearchRect, m_StartBack;
        std::vector<Browser::Entry> m_StartMatches;
        size_t m_StartFilterRuns = 0;
        bool m_StartFilesDirty = true;
        IniSection m_RecentSettings;
        std::vector<ImRect> m_StartItems;
        bool m_Browsing = false, m_PickingModel = false;
        friend class MajorTabs;
        AssetEditorDocument* m_ReplacedPage = nullptr;
        AssetEditorDocument* m_Replacement = nullptr;

        Config                                            m_Config;
        std::string                                       m_WindowName;
        ImGuiID                                           m_DockSpace = 0, m_Class = 0;
        PanelManager                                      m_Panels;
        DocumentList                                      m_Documents;     // This window's tabs.
        DocumentList                                      m_MainDocuments; // The main window's major tabs.
        size_t                                            m_Active = 0, m_MainActive = 0;
        EditorPreferencesStore*                           m_Preferences = nullptr;
        bool                                              m_MainShown = false, m_MainActivation = false;
        AssetEditorHost                                   m_PreferredLayout = AssetEditorHost::NewWindow;
        AssetEditorHost                                   m_PromptHost      = AssetEditorHost::NewWindow;
        AssetEditorHost                                   m_ActionHost      = AssetEditorHost::NewWindow;
        std::vector<Button>                               m_MainButtons;
        std::vector<std::string>                          m_MainMenus;
        ImGuiWindow*                                      m_MainHost = nullptr; // The main window's host window.
        std::function<void(const std::filesystem::path&)> m_Find;
        ImGuiViewport*                                    m_Viewport = nullptr;
        Titlebar                                          m_Titlebar;
        bool   m_Appearing = false, m_Focus = false, m_Focused = false, m_Moving = false, m_SelectTab = false;
        bool   m_Background = false; // Opened behind the window the user is in (OpenInBackground): takes no focus.
        ImVec2 m_Grab {};
        ImRect m_Band;
        std::vector<Button>                     m_Buttons;
        BandTabsState                           m_Tabs; // Each tab and its close button.
        UnsavedChanges                          m_Unsaved;
        bool                                    m_PromptRequested = false, m_PromptOpen = false;
        ImRect                                  m_PromptButtons[3];
        std::string                             m_PromptFile;
        bool                                    m_ClosingAll = false;
        std::optional<AssetEditorHost>          m_ClosingScope; // CloseAll of one host; none: both.
        AssetEditorDocument*                    m_PromptDocument = nullptr; // The document the prompt asks about.
        DocumentList                            m_Closed;                   // Closed this frame; freed by BeginFrame.
        std::optional<AssetEditorHost>          m_FrameLayout;
        bool                                    m_FrameDriven   = false;
        int                                     m_ShortcutFrame = -1;
        std::function<void()>                   m_AfterClosingAll;
        const AssetEditorDocument*              m_ClosingKeep = nullptr; // Close Others: the tab that stays.
        struct PendingMove
        {
            const AssetEditorDocument* Document = nullptr;
            AssetEditorHost            To       = AssetEditorHost::NewWindow;
            std::optional<size_t>      Index;
            std::optional<ImVec2>      OpenAt;
        };
        std::vector<PendingMove>                m_Moves;
        std::optional<ImVec2>                   m_OpenAt; // The window opens there (a tab dropped while it was closed).
        std::optional<TabDrop>                  m_TabDrop;
        bool                                    m_Incoming = false;
        const AssetEditorDocument*              m_MenuDocument = nullptr; // The tab whose context menu is open.
        BandTabMenuItems                        m_MenuItems;
        std::vector<AssetEditorHost>            m_LayoutDrawnIn;
        int                                     m_KeysFrame = -1; // The frame a document moved into this window.
        // Ends a drag of the document's tab (it left this window, or closed).
        void ReleaseTab(const AssetEditorDocument* document);
        int                                     m_LayoutFrame = -1;
    };
} // namespace Kans
