#pragma once
#include <imgui.h>
#include <imgui_internal.h>
#include <optional>
#include <string>
#include <vector>

namespace Kans
{
    // Where a dragged panel goes when it is released.
    enum class DockDropSide
    {
        None,
        Tab, // Joins the node as a tab.
        Left,
        Right,
        Up,
        Down,
    };

    struct DockDropZone
    {
        DockDropSide Side       = DockDropSide::None;
        bool         LayoutEdge = false; // A new area along the whole edge of the layout, not a split of one node.
        ImRect       Result;             // The area the panel will occupy after the drop.
        ImRect       Zones;              // The node's area below its tab bar, which the five zones divide.
    };

    // The hovered dock node and its layout, in screen pixels.
    struct DockDropGeometry
    {
        ImRect Node;   // The leaf node under the mouse (empty when none).
        ImRect TabBar; // Its tab bar (empty when hidden).
        ImRect Layout; // The whole layout: the dock space, or a floating window's root node.
        ImVec2 Mouse;
        float  Band = 0.0f; // Width of the layout-edge band.
    };

    // A split takes this share of the node it splits; a layout-edge area this share of the layout.
    inline constexpr float DockDropSplitShare  = 0.5f;
    inline constexpr float DockDropLayoutShare = 0.3f;
    // The layout-edge band at scale 1 (scaled by EditorTheme::Px).
    inline constexpr float DockDropBandPixels = 32.0f;
    // The opacity of what is dragged while it follows the mouse (a panel, a titlebar tab).
    inline constexpr float DockDropGhostAlpha = 0.6f;

    // How far past a tab row a dragged tab must go to leave it: ImGui's threshold for pulling a docked panel's tab out
    // of its tab bar (TabItemEx), the one the floating panels undock with. x: beyond the row's ends; y: above or below
    // it (it grows with the drag's horizontal travel, as ImGui's).
    ImVec2 DockTabDetachThreshold();
    // A tab bar that takes the dragged item as a tab: framed as the overlay frames a hovered tab bar, `fade` its opacity.
    void DrawDockDropTabBarTarget(ImDrawList* draw, const ImRect& bar, float fade = 1.0f);

    // Five zones per node, over its area below the tab bar: the centred inner rectangle (half that area's width
    // and height) docks as a tab, the four trapezoids between it and the edges (cut by the diagonals) split that
    // side of the node. The tab bar docks as a tab. A band along the layout's outer edges wins over the zones
    // below it.
    DockDropZone FindDockDropZone(const DockDropGeometry& geometry);

    // The four corners of a rounded rectangle (top left, top right, bottom right, bottom left): where the diagonal
    // toward the inner rectangle's corner meets the rounded outline, the curve's centre, and that point's angle
    // (top corners between pi and 2 pi, bottom corners between 0 and pi).
    struct DockDropCorners
    {
        ImVec2 Point[4], Centre[4];
        float  Angle[4];
    };
    DockDropCorners RoundedDockDropCorners(const ImRect& outer, const ImRect& inner, float radius);

    // Docking drop zones drawn by the editor in place of ImGui's target squares. ImGui docks only while Shift
    // is held (its own path, unchanged); a normal drag of a tab is detected here, its zones are drawn over the
    // hovered node, and the release docks it through the DockBuilder API. A window dragged by its title bar's
    // blank area only moves (translucent, as a dragged tab).
    class DockDropOverlay
    {
    public:
        // ImGui's own docking preview only with Shift held (the payload translucent on that path too), and a tab
        // bar on every floating panel.
        static void Configure(ImGuiIO& io);

        // Follows the drag, draws the zones and the ghost, and keeps the previewed dock on release.
        // Call once a frame after every window was submitted.
        void Update();
        // Performs the dock released in an earlier frame. Call before the dock space is submitted.
        void ApplyPending();

        // The zone under the mouse while a panel is dragged (Side None otherwise), for tests.
        const DockDropZone& Hovered() const { return m_Target.Zone; }
        // The result frame as drawn this frame (it moves between zones), for tests.
        const ImRect& ShownResult() const { return m_Shown; }
        bool          HasPending() const { return m_Pending.has_value(); }
        // The window the zones are drawn in, just below the dragged panel (nullptr while none is shown).
        static ImGuiWindow* OverlayWindow();

    private:
        struct Target
        {
            DockDropZone Zone;
            ImGuiID      Node   = 0; // The leaf node (0 for a plain floating window).
            ImGuiID      Root   = 0; // The layout's root node (0 for a plain floating window).
            ImGuiID      Window = 0; // A plain floating window without a dock node.
            ImRect       NodeRect;
            ImRect       TabBar;
            ImRect       Layout;
            ImGuiViewport* Viewport = nullptr;
        };
        struct Pending
        {
            Target                   Into;
            std::vector<std::string> Windows;
        };

        static ImGuiWindow* DraggedWindow();
        static bool         PressedOnTab(ImVec2 point);
        static const char*  WindowName() { return "##DockDropOverlay"; }
        static Target       FindTarget(ImGuiWindow* dragged);
        void                Draw(const Target& target, ImGuiWindow* dragged) const;
        void                DrawZones(ImDrawList* draw, const Target& target) const;

        Target                   m_Target;
        std::vector<std::string> m_Payload;
        bool                     m_Dragging = false;
        bool                     m_TabDrag  = false; // The drag started on a tab (else on a title bar's blank area).
        float                    m_Fade     = 0.0f;
        float                    m_Move     = 1.0f;
        ImRect                   m_From, m_Shown;
        std::optional<Pending>   m_Pending;
    };
} // namespace Kans
