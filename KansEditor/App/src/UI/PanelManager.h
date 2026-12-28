#pragma once
#include <imgui.h>
#include <imgui_internal.h>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>
#include "Kans3D/Core/Debug/ErrorBoundary.h"
#include "DockCollapse.h"
#include "DockDropOverlay.h"
#include "FloatingWindows.h"
#include "IniSection.h"

struct ImGuiWindow;

namespace Kans
{
    class EditorPreferencesStore;

    // Where a panel goes in the default dock layout.
    enum class PanelDock
    {
        Left,
        Right,
        Bottom,
        Center,
        Floating, // Not docked: opens as its own window (and can leave the main window).
    };

    // Groups panels in the Window menu.
    enum class PanelCategory
    {
        Scene,
        Assets,
        Debug,
    };

    struct PanelSpec
    {
        // Stable identity: persists the open state and the docking position, so the
        // title can change freely.
        std::string      ID;
        std::string      Title;
        const char*      Icon     = "";
        PanelCategory    Category = PanelCategory::Scene;
        PanelDock        Dock     = PanelDock::Right;
        bool             DefaultOpen = true;
        bool             Closable    = true;
        bool             NoPadding   = false;
        ImGuiWindowFlags Flags       = 0;
        const char*      Shortcut    = nullptr; // Shown in the Window menu only.
        // Another window's panel shown in this layout only as its status-bar drawer: never docked here, not in the
        // Window menu, and its drawer has no Dock in Layout.
        bool DrawerOnly = false;
        // In the default layout: under this panel (its dock area is split), taking `UnderShare` of its height.
        std::string Under;
        float       UnderShare = 0.5f;
        // Add a new tab to an existing layout only on its first load.
        std::string DockBeside;
        std::function<bool()> Available;
    };

    // Owns the editor's dockable windows. Each panel registers a function that
    // draws its contents; the manager opens the window around it, keeps the
    // open state (saved in imgui.ini), builds the default dock layout and lists
    // panels in the Window menu.
    class PanelManager
    {
        friend struct CaptureRunner;
    public:
        void Register(PanelSpec spec, std::function<void()> draw);
        // A second layout (an asset editor window's): its panels' dock class (they dock only into this layout and
        // floating windows of their own, and no other window docks into it), the prefix of its imgui.ini sections
        // and slide-out windows, and the default layout's shares of the left, right and bottom areas (an area
        // without panels, or with a share of 0, is left out). Call before InstallSettingsHandler.
        void SetWindowClass(ImGuiID dockClass) { m_Class = dockClass; m_Collapse.SetDockClass(dockClass); }
        void SetNamePrefix(std::string prefix) { m_Prefix = std::move(prefix); }
        void SetDefaultShares(float left, float right, float bottom)
        {
            m_LeftShare   = left;
            m_RightShare  = right;
            m_BottomShare = bottom;
        }
        // Off: the default layout's first panels take no focus (it shows in a window opened behind the one the user is in).
        void SetFocusOnAppearing(bool focus) { m_FocusOnAppearing = focus; }
        // Whether the open panel is hidden beside another (its grey line) instead of shown.
        bool IsHidden(const std::string& id) const;
        // Adds a button for a registered panel to the status bar, which opens the panel as a drawer:
        // a second window over the layout showing the same panel. Buttons follow the order of these calls.
        // `shortcut` (a key chord, optional) toggles the drawer as its button does (see HandleDrawerShortcuts).
        void RegisterDrawer(const std::string& id, ImGuiKeyChord shortcut = 0);
        // Drawer heights the user drags are written here (per user, not the project).
        void SetPreferences(EditorPreferencesStore* store) { m_Preferences = store; }

        // Opens the panel where it was docked last (its dock node in the layout, or the floating window it was in);
        // a panel never docked opens as a floating window of its own, centred over the main window.
        void Open(const std::string& id, bool focus = true);
        using CloseHandler = std::function<void(const std::string&, std::function<void()>)>;
        void SetCloseHandler(CloseHandler handler) { m_ConfirmClose = std::move(handler); }
        void Close(const std::string& id);
        void Toggle(const std::string& id);
        bool IsOpen(const std::string& id) const;
        void Retry(const std::string& id);

        // The editor's layout: the dock space in the host window's remaining area above the status bar, inset by
        // LayoutGap() on every side (the window's background shows in the gap; nothing touches the window's
        // edges), beside the sidebar strips (each with the same gap). Call inside the dock host window instead of
        // PrepareDockSpace and ImGui::DockSpace.
        void DrawDockSpace(ImGuiID dockspace);
        static float LayoutGap();
        // The dock space DrawDockSpace drew last, in screen pixels (empty before).
        const ImRect& LayoutRect() const { return m_LayoutRect; }

        // Sidebars (Unreal's Dock to Sidebar): a panel taken out of the main window's layout becomes a vertical tab in
        // a strip along the window's left or right edge (only there while it holds an open panel; the layout
        // shrinks by it). The tab slides the panel out over the layout (the layout does not move); a click outside
        // slides it back unless it is pinned. Saved in imgui.ini with the layout; Reset Layout clears them.
        enum class SidebarSide
        {
            Left,
            Right,
        };
        static float SidebarStripWidth();
        // Whether the panel's tab offers Dock to Sidebar: docked in the main window's layout (a drawer panel while it
        // is docked, not while it shows as its drawer).
        bool CanDockToSidebar(const std::string& id) const;
        // Takes the panel out of the layout into the sidebar on the side of the window its node is on (its centre
        // left of the layout's centre: the left one).
        void DockToSidebar(const std::string& id);
        // Back into the layout: its previous dock node when the layout still has it, else a new split on that side.
        void RestoreFromSidebar(const std::string& id);
        // A sidebar tab's right-click menu also has Close (the slid-out panel has no close button of its own).
        bool IsInSidebar(const std::string& id) const;
        // The open panels in that sidebar, top to bottom.
        std::vector<std::string> SidebarTabs(SidebarSide side) const;
        SidebarSide              SidebarSideOf(const std::string& id) const;
        // A sidebar tab's click: slides the panel out, or back when it is out (a pinned panel stays). While another
        // panel is pinned, the pin moves to the clicked one.
        void ToggleSidebarPanel(const std::string& id);
        // The panel slid out (pinned or not), empty when none.
        std::string ShownSidebarPanel() const;
        // A pinned panel stays out over the layout and outside clicks leave it; one at a time.
        void  SetSidebarPinned(const std::string& id, bool pinned);
        bool  IsSidebarPinned(const std::string& id) const;
        float SidebarWidth(const std::string& id) const;
        // The slid-out panel's window (nullptr while none) and a tab's rectangle in its strip (empty when none),
        // for tests.
        ImGuiWindow* SidebarWindow() const;
        ImRect       SidebarTabRect(const std::string& id) const;
        // Draws the slid-out sidebar panel over the layout; call after Draw(), beside DrawDrawer().
        void DrawSidebar();

        // Call inside the dock host window before ImGui::DockSpace. Builds the
        // default layout on first use or after ResetLayout().
        // Also docks the panels DockInLayout asked for, and the panel released on a drop zone.
        void PrepareDockSpace(ImGuiID dockspace, ImVec2 size);
        void ResetLayout() { m_ResetLayout = true; }

        // The band below the dock space: give the dock space this much less height, then draw the bar
        // in the space left below it (inside the dock host window).
        static float StatusBarHeight();
        void         DrawStatusBar(bool* toolsStopped = nullptr, const char* worker = "");
        std::string ScriptStatus, ScriptConsole;
        bool Autosaved = false;
        // Opens the panel's drawer (one at a time: another drawer closes), or closes it when it is open.
        void               ToggleDrawer(const std::string& id);
        void               CloseDrawer();
        // Opens the panel's drawer and leaves it open when it already is.
        void ShowDrawer(const std::string& id);
        // Toggles the drawers whose shortcut was pressed this frame; call where editor shortcuts are handled.
        void HandleDrawerShortcuts();
        const std::string& OpenDrawer() const { return m_Drawer; }
        // Draws the open drawer above the panels; call after Draw().
        void DrawDrawer();
        // Opens the panel docked in the layout: in its previous dock node when the layout still has it,
        // otherwise in the bottom area. Closes its drawer.
        void DockInLayout(const std::string& id);
        // The drawer's height in pixels: the one dragged, else the one in the preferences, else the default.
        float DrawerHeight(const std::string& id) const;
        // The drawer window (nullptr while none is open), for tests.
        ImGuiWindow* DrawerWindow() const;

        // `hiddenLayout` (a dock space kept alive with ImGuiDockNodeFlags_KeepAliveOnly while another major tab shows):
        // the panels docked in it are not submitted, so they do no work and keep their place; the others still draw.
        void Draw(ImGuiID hiddenLayout = 0, const std::vector<std::string>& hiddenPanels = {});
        // The docking drop zones while a panel or tab is dragged; call after every window of the frame.
        void                   DrawDockDropOverlay() { m_DockDrop.Update(); }
        void                   ApplyPendingDockDrop() { m_DockDrop.ApplyPending(); }
        const DockDropOverlay& DockDrop() const { return m_DockDrop; }
        // The titlebars of the floating windows; call after every panel and asset editor, before the drop overlay.
        void                   DrawFloatingTitlebars() { m_Floating.Update(); }
        const FloatingWindows& Floating() const { return m_Floating; }
        // Panels hidden beside another (their grey lines) and panels collapsed to their tab bar.
        const DockCollapse& Collapse() const { return m_Collapse; }
        // Asset editors own their window/close lifecycle, but share the same recovery boundary.
        void DrawStandalone(const std::string& id, const std::string& title, const std::function<void()>& draw);
        void DrawWindowMenu();
        // The panels the Window menu lists, in its order: not those a main-menu command opens
        // (Edit > Configuration), so no panel appears in two menus.
        std::vector<std::string> WindowMenuPanels() const;
        bool OwnsPanel(const ImGuiWindow* root) const;
        ImGuiWindow* VisiblePanel(const std::string& name) const;

        // Saves which panels are open in imgui.ini. Install before the first
        // frame; detach before the panels are destroyed.
        void InstallSettingsHandler();
        void UninstallSettingsHandler()
        {
            m_Settings.Detach();
            m_SidebarSettings.Detach();
            m_Collapse.UninstallSettingsHandler();
        }

    private:
        struct Panel
        {
            PanelSpec             Spec;
            std::function<void()> Draw;
            bool                  Open         = true;
            bool                  FocusRequest = false;
            bool                  Reopened     = false; // Opened since the last frame: placed by Draw.
            ErrorBoundary         Error;
        };
        Panel*       Find(const std::string& id);
        const Panel* Find(const std::string& id) const;
        std::string  WindowName(const Panel& panel) const;
        // Whether the window has a dock node to return to (in the layout or a floating window).
        static bool HasDockLocation(const std::string& name);
        // Whether the window is docked in the layout `dockspace` (by its window, else its imgui.ini settings).
        static bool IsDockedIn(const std::string& name, ImGuiID dockspace);
        void         DrawContents(Panel& panel);
        void         DockPending();
        void         RestorePending();

        // A window sliding out of an edge of the layout over it (a drawer from the bottom, a sidebar panel from the
        // left or right): its reveal, focus, resizable inner edge and outside-click rule.
        enum class SlideEdge
        {
            Bottom,
            Left,
            Right,
        };
        struct SlideState
        {
            float Reveal  = 0.0f; // 0 to 1.
            bool  Focus   = false;
            bool  Dragged = false; // A drag started inside it.
            float Grab    = 0.0f;  // Mouse beyond the inner edge when grabbed.
        };
        struct SlideResult
        {
            bool  Close       = false; // A click outside, or an item dragged out of it.
            bool  Resized     = false; // The inner edge was dragged to `Size`.
            bool  ResizeEnded = false;
            float Size        = 0.0f;
        };
        // `area`: the layout it lies over; `size`: its depth (height or width). `exempt`: a click there (the button
        // that toggles it) does not close it. `header` draws the top row (the window is current) and returns
        // whether it asks for an action.
        SlideResult DrawSlideOut(const std::string& name, SlideEdge edge, const ImRect& area, float size, float lowest,
                                 SlideState& state, Panel& panel, bool exempt, const std::function<void(ImGuiWindow*)>& header);

        struct SidebarEntry
        {
            std::string ID;
            SidebarSide Side   = SidebarSide::Left;
            bool        Pinned = false;
            float       Width  = 0.0f; // At scale 1; 0 until dragged.
            ImGuiID     Node   = 0;    // The dock node it left.
        };
        SidebarEntry*       FindSidebar(const std::string& id);
        const SidebarEntry* FindSidebar(const std::string& id) const;
        void                DrawSidebarStrip(const std::vector<std::string>& tabs, const ImRect& strip);
        ImGuiID      BottomArea();
        std::string  DrawerWindowName(const std::string& id) const { return "##Drawer." + m_Prefix + id; }
        std::string  SidebarWindowName(const std::string& id) const { return "##Sidebar." + m_Prefix + id; }
        const ImGuiViewport* HostViewport() const;
        // Sets the next panel window's dock class (a second layout's).
        void         SetNextPanelClass() const;

        std::string                           m_LastOpened;
        std::vector<Panel>                    m_Panels;
        CloseHandler                          m_ConfirmClose;
        std::unordered_map<std::string, bool> m_SavedOpen; // From imgui.ini, applied on registration.
        bool                                  m_ResetLayout = false;
        // Set when the default layout was just built: the first registered panel of each area is selected once.
        bool                                  m_SelectDefaultTabs = false;
        bool                                  m_FocusOnAppearing  = true;
        IniSection                            m_Settings;
        std::unordered_map<std::string, ErrorBoundary> m_StandaloneErrors;
        // The docked windows each standalone window drew last time: skipped while all sit in hidden nodes.
        std::unordered_map<std::string, std::vector<ImGuiID>> m_StandaloneWindows;

        ImGuiID                                m_DockSpace  = 0;
        ImGuiID                                m_Class      = 0;
        ImGuiID                                m_HostViewport = 0; // The viewport the layout was drawn in last.
        std::string                            m_Prefix;
        float                                  m_LeftShare = 0.18f, m_RightShare = 0.26f, m_BottomShare = 0.40f;
        ImGuiID                                m_BottomNode = 0; // The default layout's bottom area.
        std::vector<std::string>               m_PendingDocks;
        std::vector<std::string>               m_Drawers; // Status-bar buttons, in order.
        std::unordered_map<std::string, ImGuiKeyChord> m_DrawerShortcuts;
        std::string                            m_Drawer;  // The open drawer's panel; empty when none.
        std::string                            m_StatusBarHovered; // The drawer button under the mouse.
        float                                  m_StatusBarTop = 0.0f, m_LayoutTop = 0.0f;
        ImRect                                 m_LayoutRect;
        std::unordered_map<std::string, float> m_DrawerHeights; // Dragged this session, pixels.
        EditorPreferencesStore*                m_Preferences = nullptr;
        SlideState                             m_DrawerSlide;
        std::vector<SidebarEntry>              m_Sidebar;          // In tab order.
        std::string                            m_SidebarOpen;      // Slid out without its pin; empty when none.
        std::string                            m_SidebarShown;     // The panel slid out last frame.
        SlideState                             m_SidebarSlide;
        std::string                            m_SidebarHovered;   // The sidebar tab under the mouse.
        std::unordered_map<std::string, ImRect> m_SidebarTabRects; // This frame's tabs.
        struct PendingRestore
        {
            std::string ID;
            SidebarSide Side = SidebarSide::Left;
            ImGuiID     Node = 0;
        };
        std::vector<PendingRestore>            m_PendingRestores;
        IniSection                             m_SidebarSettings;
        DockDropOverlay                        m_DockDrop;
        DockCollapse                           m_Collapse;
        FloatingWindows                        m_Floating;
    };
} // namespace Kans
