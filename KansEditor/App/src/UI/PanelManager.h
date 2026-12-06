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
    };

    // Owns the editor's dockable windows. Each panel registers a function that
    // draws its contents; the manager opens the window around it, keeps the
    // open state (saved in imgui.ini), builds the default dock layout and lists
    // panels in the Window menu.
    class PanelManager
    {
    public:
        void Register(PanelSpec spec, std::function<void()> draw);
        // Adds a button for a registered panel to the status bar, which opens the panel as a drawer:
        // a second window over the layout showing the same panel. Buttons follow the order of these calls.
        // `shortcut` (a key chord, optional) toggles the drawer as its button does (see HandleDrawerShortcuts).
        void RegisterDrawer(const std::string& id, ImGuiKeyChord shortcut = 0);
        // Drawer heights the user drags are written here (per user, not the project).
        void SetPreferences(EditorPreferencesStore* store) { m_Preferences = store; }

        // Opens the panel where it was docked last (its dock node in the layout, or the floating window it was in);
        // a panel never docked opens as a floating window of its own, centred over the main window.
        void Open(const std::string& id, bool focus = true);
        void Close(const std::string& id);
        void Toggle(const std::string& id);
        bool IsOpen(const std::string& id) const;
        void Retry(const std::string& id);

        // The editor's layout: the dock space in the host window's remaining area above the status bar, inset by
        // LayoutGap() on every side (the window's background shows in the gap; nothing touches the window's
        // edges). Call inside the dock host window instead of PrepareDockSpace and ImGui::DockSpace.
        void DrawDockSpace(ImGuiID dockspace);
        static float LayoutGap();
        // The dock space DrawDockSpace drew last, in screen pixels (empty before).
        const ImRect& LayoutRect() const { return m_LayoutRect; }

        // Call inside the dock host window before ImGui::DockSpace. Builds the
        // default layout on first use or after ResetLayout().
        // Also docks the panels DockInLayout asked for, and the panel released on a drop zone.
        void PrepareDockSpace(ImGuiID dockspace, ImVec2 size);
        void ResetLayout() { m_ResetLayout = true; }

        // The band below the dock space: give the dock space this much less height, then draw the bar
        // in the space left below it (inside the dock host window).
        static float StatusBarHeight();
        void         DrawStatusBar();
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

        void Draw();
        // The docking drop zones while a panel or tab is dragged; call after every window of the frame.
        void                   DrawDockDropOverlay() { m_DockDrop.Update(); }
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

        // Saves which panels are open in imgui.ini. Install before the first
        // frame; detach before the panels are destroyed.
        void InstallSettingsHandler();
        void UninstallSettingsHandler()
        {
            m_Settings.Detach();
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
        void         DrawContents(Panel& panel);
        void         DockPending();
        ImGuiID      BottomArea();

        std::vector<Panel>                    m_Panels;
        std::unordered_map<std::string, bool> m_SavedOpen; // From imgui.ini, applied on registration.
        bool                                  m_ResetLayout = false;
        IniSection                            m_Settings;
        std::unordered_map<std::string, ErrorBoundary> m_StandaloneErrors;
        // The docked windows each standalone window drew last time: skipped while all sit in hidden nodes.
        std::unordered_map<std::string, std::vector<ImGuiID>> m_StandaloneWindows;

        ImGuiID                                m_DockSpace  = 0;
        ImGuiID                                m_BottomNode = 0; // The default layout's bottom area.
        std::vector<std::string>               m_PendingDocks;
        std::vector<std::string>               m_Drawers; // Status-bar buttons, in order.
        std::unordered_map<std::string, ImGuiKeyChord> m_DrawerShortcuts;
        std::string                            m_Drawer;  // The open drawer's panel; empty when none.
        float                                  m_DrawerReveal = 0.0f; // The slide-up, 0 to 1.
        bool                                   m_DrawerFocus  = false;
        bool                                   m_DrawerDragged = false; // A drag started inside the drawer.
        float                                  m_DrawerGrab    = 0.0f;  // Mouse below the top edge when grabbed.
        std::string                            m_StatusBarHovered; // The drawer button under the mouse.
        float                                  m_StatusBarTop = 0.0f, m_LayoutTop = 0.0f;
        ImRect                                 m_LayoutRect;
        std::unordered_map<std::string, float> m_DrawerHeights; // Dragged this session, pixels.
        EditorPreferencesStore*                m_Preferences = nullptr;
        DockDropOverlay                        m_DockDrop;
        DockCollapse                           m_Collapse;
        FloatingWindows                        m_Floating;
    };
} // namespace Kans
