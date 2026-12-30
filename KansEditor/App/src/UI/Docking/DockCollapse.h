#pragma once
#include <imgui.h>
#include <imgui_internal.h>
#include <optional>
#include <set>
#include <vector>
#include "IniSection.h"

namespace Kans
{
    // Puts `window` just above the layout whose root window is `root`: above its panels, below the windows in front of it.
    void PlaceWindowAbove(ImGuiWindow* window, ImGuiWindow* root);

    // The rules, in screen pixels. `side` is a split node's child: 0 the left one, 1 the right one.

    // The grey line of a hidden child: along the split node's edge on that child's side.
    ImRect DockHiddenLineRect(const ImRect& split, int side, float thickness);
    // How wide the child on `side` is dragged: from the split node's edge on that side to the mouse, less
    // `grab` (where the drag was taken, relative to that edge).
    float DockEdgeDragWidth(const ImRect& split, int side, float mouse, float grab);
    // The widths both children of a left/right split take with the splitter's gap starting at `gap`, before
    // any minimum.
    void DockSplitterDraggedWidths(const ImRect& split, float gap, float spacing, float widths[2]);
    // A side-by-side panel dragged narrower than its minimum hides.
    inline bool DockPanelHides(float width, float minimum) { return width < minimum; }
    // A docked window is never shorter than its tab bar, its menu bar and the rounding of its corners (as
    // ImGui sizes it); a node shorter than that shows only its tab bar.
    float       DockWindowMinimumHeight(float tabBar, float menuBar, float windowRounding);
    inline bool DockContentCollapsed(float nodeHeight, float windowMinimum) { return nodeHeight < windowMinimum; }

    // Docked panels shrink as in Unreal. A panel beside another (left/right) dragged past its minimum width
    // hides: its windows stay open but are not submitted, so its dock node is empty and ImGui gives the
    // neighbour the whole space; a thin grey line along that edge brings it back when dragged out. A panel
    // above or below another stops at its tab bar, and at that height only the tab bar shows.
    class DockCollapse
    {
    public:
        struct Line
        {
            ImGuiID Node = 0;
            int     Side = 0; // The hidden child's side in its parent node.
            ImRect  Rect;
            bool    Hovered = false;
        };

        // The line's thickness at scale 1 (scaled by EditorTheme::Px).
        static constexpr float LinePixels = 4.0f;

        // Saves the hidden nodes in imgui.ini.
        void InstallSettingsHandler(const char* section = "KansDockHidden");
        // Only the layouts (and floating windows) of this dock class: a second layout keeps its own.
        void SetDockClass(ImGuiID dockClass) { m_Class = dockClass; }
        void UninstallSettingsHandler() { m_Settings.Detach(); }
        // Forgets every hidden node (the layout was rebuilt).
        void Reset();

        // Stacked panels stop at their tab bar: ImGui's minimum height for this frame's layouts. Call before
        // ImGui::DockSpace.
        static void ApplyMinimumHeight();
        // Call after ImGui::DockSpace and before any docked window begins: hides a panel dragged past its
        // minimum, follows a drag of a line, draws the lines and collapses panels shrunk to their tab bar.
        void Update(ImGuiID hiddenLayout = 0);

        // Whether the window sits in a hidden node and must not be submitted this frame.
        bool IsWindowHidden(const char* name) const;
        // Shows the hidden node (and hidden parents) holding the window, at the minimum width. Returns whether
        // it was hidden.
        bool Reveal(const char* name);
        bool IsWindowHidden(const ImGuiWindow* window) const;
        // Whether the dock node or one of its parents is hidden.
        bool                     IsHidden(ImGuiID node) const;
        const std::set<ImGuiID>& HiddenNodes() const { return m_Hidden; }
        const std::vector<Line>& Lines() const { return m_Lines; }
        bool                     Dragging() const { return m_Drag.has_value(); }
        // The window a hidden node's line is drawn in (nullptr when none).
        static ImGuiWindow* LineWindow(ImGuiID node);

    private:
        struct Drag
        {
            ImGuiID Node = 0;
            int     Side = 0;
            float   Grab = 0.0f;
        };

        bool           Handles(ImGuiDockNode* node) const;
        void           HideFromSplitter();
        void           FollowDrag();
        void           DrawLines();
        void           CollapseStacked() const;
        void           Hide(ImGuiID node);
        void           Show(ImGuiDockNode* node, float width);
        static ImGuiID SplitterID(const ImGuiDockNode* node);

        std::set<ImGuiID>   m_Hidden;
        ImGuiID             m_Class = 0;
        ImGuiID             m_HiddenLayout = 0;
        std::vector<Line>   m_Lines;
        std::optional<Drag> m_Drag;
        IniSection          m_Settings;
    };
} // namespace Kans
