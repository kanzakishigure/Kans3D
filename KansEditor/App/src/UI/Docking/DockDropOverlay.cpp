#include "DockDropOverlay.h"
#include <algorithm>
#include <cmath>
#include "Kans3D/ImGui/EditorTheme.h"
#include "FloatingWindows.h"

namespace Kans
{
    namespace
    {
        constexpr float FadeSeconds = 0.1f;  // The overlay fades in when a target is first hovered.
        constexpr float MoveSeconds = 0.08f; // The result frame moves between zones.
        constexpr float GhostAlpha  = DockDropGhostAlpha; // The dragged panel while it follows the mouse.
        constexpr float FaintFrameAlpha = 0.5f;  // The layout's frame during a tab drag, away from its edges.

        bool Inside(const ImRect& rect, ImVec2 point)
        {
            return point.x >= rect.Min.x && point.x <= rect.Max.x && point.y >= rect.Min.y && point.y <= rect.Max.y;
        }
        bool HasArea(const ImRect& rect) { return rect.Max.x > rect.Min.x && rect.Max.y > rect.Min.y; }
        bool Same(const ImRect& a, const ImRect& b)
        {
            return a.Min.x == b.Min.x && a.Min.y == b.Min.y && a.Max.x == b.Max.x && a.Max.y == b.Max.y;
        }

        // The centred rectangle half the node's width and height.
        ImRect InnerRect(const ImRect& node)
        {
            const ImVec2 quarter {node.GetWidth() * 0.25f, node.GetHeight() * 0.25f};
            return {node.Min.x + quarter.x, node.Min.y + quarter.y, node.Max.x - quarter.x, node.Max.y - quarter.y};
        }

        // The `share` of `rect` along its `side`.
        ImRect SidePart(const ImRect& rect, DockDropSide side, float share)
        {
            const float w = rect.GetWidth() * share, h = rect.GetHeight() * share;
            switch (side)
            {
            case DockDropSide::Left: return {rect.Min.x, rect.Min.y, rect.Min.x + w, rect.Max.y};
            case DockDropSide::Right: return {rect.Max.x - w, rect.Min.y, rect.Max.x, rect.Max.y};
            case DockDropSide::Up: return {rect.Min.x, rect.Min.y, rect.Max.x, rect.Min.y + h};
            case DockDropSide::Down: return {rect.Min.x, rect.Max.y - h, rect.Max.x, rect.Max.y};
            default: return rect;
            }
        }

        ImGuiDir Direction(DockDropSide side)
        {
            switch (side)
            {
            case DockDropSide::Left: return ImGuiDir_Left;
            case DockDropSide::Right: return ImGuiDir_Right;
            case DockDropSide::Up: return ImGuiDir_Up;
            case DockDropSide::Down: return ImGuiDir_Down;
            default: return ImGuiDir_None;
            }
        }

        float Distance(const ImRect& rect, ImVec2 point)
        {
            const float dx = std::max({rect.Min.x - point.x, 0.0f, point.x - rect.Max.x});
            const float dy = std::max({rect.Min.y - point.y, 0.0f, point.y - rect.Max.y});
            return std::sqrt(dx * dx + dy * dy);
        }

        // The visible leaf node under `point`; over the gap between two nodes, the nearer one.
        ImGuiDockNode* LeafAt(ImGuiDockNode* node, ImVec2 point)
        {
            while (node && node->IsSplitNode())
            {
                ImGuiDockNode* next = nullptr;
                float          best = 0.0f;
                for (ImGuiDockNode* child : node->ChildNodes)
                {
                    if (!child || !child->IsVisible)
                        continue;
                    const float distance = Distance(child->Rect(), point);
                    if (!next || distance < best)
                    {
                        next = child;
                        best = distance;
                    }
                }
                node = next;
            }
            return node && node->IsVisible ? node : nullptr;
        }

        // The windows of a dragged floating dock node, in tab order.
        void CollectWindows(ImGuiDockNode* node, std::vector<std::string>& names)
        {
            if (!node)
                return;
            if (node->IsSplitNode())
            {
                CollectWindows(node->ChildNodes[0], names);
                CollectWindows(node->ChildNodes[1], names);
                return;
            }
            if (node->TabBar)
            {
                for (const ImGuiTabItem& tab : node->TabBar->Tabs)
                    if (tab.Window)
                        names.emplace_back(tab.Window->Name);
                return;
            }
            for (ImGuiWindow* window : node->Windows)
                names.emplace_back(window->Name);
        }

        ImRect Inset(const ImRect& rect, float by) { return {rect.Min.x + by, rect.Min.y + by, rect.Max.x - by, rect.Max.y - by}; }

        // A tab of `node`'s tab bar under `point`.
        bool OnTab(const ImGuiDockNode* node, ImVec2 point)
        {
            if (!node || !node->TabBar || node->IsHiddenTabBar() || node->IsNoTabBar())
                return false;
            const ImGuiTabBar& bar = *node->TabBar;
            for (const ImGuiTabItem& tab : bar.Tabs)
            {
                const float x = bar.BarRect.Min.x + tab.Offset;
                if (Inside({x, bar.BarRect.Min.y, x + tab.Width, bar.BarRect.Max.y}, point))
                    return true;
            }
            return false;
        }

        ImU32 Colour(ImVec4 colour, float alpha)
        {
            colour.w = alpha;
            return ImGui::ColorConvertFloat4ToU32(colour);
        }
    } // namespace

    DockDropZone FindDockDropZone(const DockDropGeometry& geometry)
    {
        const ImVec2 mouse = geometry.Mouse;
        DockDropZone zone;
        const ImRect& node = geometry.Node;
        // The zones divide the node below its tab bar; the tab bar itself docks as a tab.
        ImRect area = node;
        if (HasArea(geometry.TabBar))
            area.Min.y = std::min(std::max(node.Min.y, geometry.TabBar.Max.y), node.Max.y);
        const bool inNode = HasArea(node) && Inside(node, mouse);
        // A tab bar always docks as a tab, also along the layout's top edge.
        if (inNode && HasArea(geometry.TabBar) && Inside(geometry.TabBar, mouse))
        {
            zone.Side   = DockDropSide::Tab;
            zone.Result = node;
            zone.Zones  = area;
            return zone;
        }
        // The layout-edge band wins over the panel zones below it.
        if (HasArea(geometry.Layout) && Inside(geometry.Layout, mouse))
        {
            const ImRect& layout   = geometry.Layout;
            const float   edges[4] = {mouse.x - layout.Min.x, layout.Max.x - mouse.x, mouse.y - layout.Min.y, layout.Max.y - mouse.y};
            const DockDropSide sides[4] = {DockDropSide::Left, DockDropSide::Right, DockDropSide::Up, DockDropSide::Down};
            int nearest = 0;
            for (int i = 1; i < 4; ++i)
                if (edges[i] < edges[nearest])
                    nearest = i;
            if (edges[nearest] < geometry.Band)
            {
                zone.Side       = sides[nearest];
                zone.LayoutEdge = true;
                zone.Result     = SidePart(layout, zone.Side, DockDropLayoutShare);
                return zone;
            }
        }
        if (!inNode)
            return zone;
        zone.Zones = area;
        if (HasArea(area) && Inside(InnerRect(area), mouse))
        {
            zone.Side   = DockDropSide::Tab;
            zone.Result = node;
            return zone;
        }
        if (!HasArea(area) || mouse.y < area.Min.y)
        {
            zone.Zones = {};
            return zone;
        }
        // The diagonals from the area's corners through the inner rectangle's corners: |dx| = |dy| once each
        // is measured in halves of the area's size.
        const ImVec2 centre = area.GetCenter();
        const float  dx     = (mouse.x - centre.x) / (area.GetWidth() * 0.5f);
        const float  dy     = (mouse.y - centre.y) / (area.GetHeight() * 0.5f);
        if (std::fabs(dx) >= std::fabs(dy))
            zone.Side = dx < 0.0f ? DockDropSide::Left : DockDropSide::Right;
        else
            zone.Side = dy < 0.0f ? DockDropSide::Up : DockDropSide::Down;
        zone.Result = SidePart(node, zone.Side, DockDropSplitShare);
        return zone;
    }

    DockDropCorners RoundedDockDropCorners(const ImRect& outer, const ImRect& inner, float radius)
    {
        const ImVec2 sharp[4]  = {outer.Min, {outer.Max.x, outer.Min.y}, outer.Max, {outer.Min.x, outer.Max.y}};
        const ImVec2 target[4] = {inner.Min, {inner.Max.x, inner.Min.y}, inner.Max, {inner.Min.x, inner.Max.y}};
        const float  sx[4] = {1.0f, -1.0f, -1.0f, 1.0f}, sy[4] = {1.0f, 1.0f, -1.0f, -1.0f}; // Inward.
        DockDropCorners corners;
        for (int i = 0; i < 4; ++i)
        {
            // In the corner's own frame (inward is +x, +y) the curve's centre is (r, r); the diagonal leaves
            // the sharp corner along unit (dx, dy) and meets the circle at t = r (a - sqrt(a^2 - 1)), a = dx + dy.
            float       dx = (target[i].x - sharp[i].x) * sx[i], dy = (target[i].y - sharp[i].y) * sy[i];
            const float length = std::sqrt(dx * dx + dy * dy);
            dx                 = length > 0.0f ? dx / length : 0.7071f;
            dy                 = length > 0.0f ? dy / length : 0.7071f;
            const float a      = std::max(dx + dy, 1.0f);
            const float t      = radius * (a - std::sqrt(a * a - 1.0f));
            corners.Point[i]   = {sharp[i].x + sx[i] * dx * t, sharp[i].y + sy[i] * dy * t};
            corners.Centre[i]  = {sharp[i].x + sx[i] * radius, sharp[i].y + sy[i] * radius};
            float angle = std::atan2(corners.Point[i].y - corners.Centre[i].y, corners.Point[i].x - corners.Centre[i].x);
            if (radius <= 0.0f)
                angle = (i == 0) ? 1.25f * IM_PI : (i == 1) ? 1.75f * IM_PI : (i == 2) ? 0.25f * IM_PI : 0.75f * IM_PI;
            if (angle < 0.0f) // Top corners run from pi to 2 pi, the bottom ones from 0 to pi.
                angle += 2.0f * IM_PI;
            corners.Angle[i] = angle;
        }
        return corners;
    }

    void DockDropOverlay::Configure(ImGuiIO& io)
    {
        io.ConfigDockingWithShift          = true;
        // Every floating panel shows its tab, as docked ones do: its tab docks, the bar's blank area moves it.
        io.ConfigDockingAlwaysTabBar = true;
        io.ConfigDockingTransparentPayload = true;
    }

    ImGuiWindow* DockDropOverlay::DraggedWindow()
    {
        ImGuiContext& g  = *GImGui;
        const ImGuiIO& io = g.IO;
        ImGuiWindow*  moving = g.MovingWindow;
        if (!(io.ConfigFlags & ImGuiConfigFlags_DockingEnable) || !moving || g.ActiveId != moving->MoveId ||
            !io.MouseDown[ImGuiMouseButton_Left] || io.KeyShift)
            return nullptr;
        ImGuiWindow* root = moving->RootWindowDockTree;
        if (!root || (root->Flags & ImGuiWindowFlags_NoDocking))
            return nullptr;
        // As ImGui's own docking: only a drag that started on the title bar or tab bar docks (a floating window's
        // tab bar is as tall as its titlebar band).
        const float bar = FloatingWindows::TabBarHeight(root->DockNodeAsHost);
        if (!ImRect(0.0f, 0.0f, root->SizeFull.x, bar).Contains(g.ActiveIdClickOffset))
            return nullptr;
        if (!ImGui::IsMouseDragging(ImGuiMouseButton_Left))
            return nullptr;
        return root;
    }

    DockDropOverlay::Target DockDropOverlay::FindTarget(ImGuiWindow* dragged)
    {
        ImGuiContext& g     = *GImGui;
        const ImVec2  mouse = g.IO.MousePos;
        Target        target;
        // The viewport under the mouse (the dragged window's own viewport takes no inputs while it moves).
        ImGuiViewportP* viewport = (g.IO.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) && g.MouseLastHoveredViewport ?
                                       g.MouseLastHoveredViewport :
                                       g.Viewports[0];
        ImGuiWindow* hit = nullptr;
        for (int i = g.Windows.Size - 1; i >= 0 && !hit; --i)
        {
            ImGuiWindow* window = g.Windows[i];
            // ImGui's implicit "Debug" window is active until the frame ends, but never shown when empty.
            if (!window->Active || window->Hidden || (window->IsFallbackWindow && !window->WriteAccessed) ||
                window->Viewport != viewport ||
                (window->Flags & (ImGuiWindowFlags_NoMouseInputs | ImGuiWindowFlags_Tooltip)) ||
                window->RootWindowDockTree == dragged)
                continue;
            if (window->OuterRectClipped.Contains(mouse))
                hit = window;
        }
        // Up to the dock tree it belongs to, or to a plain floating window.
        ImGuiDockNode* root  = nullptr;
        ImGuiWindow*   plain = nullptr;
        for (ImGuiWindow* window = hit; window;)
        {
            if (window->DockIsActive && window->DockNode)
            {
                root = ImGui::DockNodeGetRootNode(window->DockNode);
                break;
            }
            if (window->DockNodeAsHost)
            {
                root = ImGui::DockNodeGetRootNode(window->DockNodeAsHost);
                break;
            }
            if (window->Flags & ImGuiWindowFlags_ChildWindow)
            {
                window = window->ParentWindow;
                continue;
            }
            if (!(window->Flags & (ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_Popup | ImGuiWindowFlags_Modal)))
                plain = window;
            break;
        }

        // A panel docks only where its dock class does: an asset editor window's panels stay in that window, and no
        // other panel docks there.
        const ImGuiID payload = dragged->DockNodeAsHost ? dragged->DockNodeAsHost->WindowClass.ClassId : dragged->WindowClass.ClassId;
        if ((root && root->WindowClass.ClassId != payload) || (plain && plain->WindowClass.ClassId != payload))
            return target;
        DockDropGeometry geometry;
        geometry.Mouse = mouse;
        geometry.Band  = EditorTheme::Px(DockDropBandPixels);
        if (root)
        {
            ImGuiDockNode* leaf = LeafAt(root, mouse);
            geometry.Layout     = root->Rect();
            if (leaf)
            {
                geometry.Node = leaf->Rect();
                if (leaf->TabBar && !leaf->IsHiddenTabBar() && !leaf->IsNoTabBar())
                    geometry.TabBar = leaf->TabBar->BarRect;
                target.Node = leaf->ID;
            }
            target.Root     = root->ID;
            target.Viewport = root->HostWindow ? root->HostWindow->Viewport : hit->Viewport;
        }
        else if (plain)
        {
            geometry.Layout = geometry.Node = plain->Rect();
            geometry.TabBar = plain->TitleBarRect();
            target.Window   = plain->ID;
            target.Viewport = plain->Viewport;
        }
        else
        {
            // Over no layout: the faint frame goes around the dock space of the viewport under the mouse.
            for (int n = 0; n < g.DockContext.Nodes.Data.Size; ++n)
                if (auto* node = static_cast<ImGuiDockNode*>(g.DockContext.Nodes.Data[n].val_p))
                    if (node->IsRootNode() && node->IsDockSpace() && node->HostWindow && node->HostWindow->Active &&
                        node->HostWindow->Viewport == viewport)
                    {
                        target.Layout   = node->Rect();
                        target.Viewport = viewport;
                        break;
                    }
            return target;
        }
        target.Zone     = FindDockDropZone(geometry);
        target.NodeRect = geometry.Node;
        if (!target.Viewport)
            target.Viewport = viewport;
        target.TabBar   = geometry.TabBar;
        target.Layout   = geometry.Layout;
        if (!target.Zone.LayoutEdge && root && !target.Node)
            target.Zone = {};
        return target;
    }

    bool DockDropOverlay::PressedOnTab(ImVec2 point)
    {
        ImGuiContext& g = *GImGui;
        for (ImGuiWindow* window = g.HoveredWindow; window;)
        {
            if (window->DockIsActive && window->DockNode)
                return OnTab(window->DockNode, point);
            if (window->DockNodeAsHost)
                return OnTab(LeafAt(window->DockNodeAsHost, point), point);
            if (window->Flags & ImGuiWindowFlags_ChildWindow)
            {
                window = window->ParentWindow;
                continue;
            }
            return false; // A title bar without a tab (floating panels have a tab bar: see Configure).
        }
        return false;
    }

    void DockDropOverlay::Update()
    {
        ImGuiContext& g = *GImGui;
        // A tab dragged docks; a window moved by its title bar's blank area only moves.
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            m_TabDrag = PressedOnTab(g.IO.MouseClickedPos[ImGuiMouseButton_Left]);
        ImGuiWindow* dragged = DraggedWindow();
        if (!dragged)
        {
            // The release: the dock previewed in the last frame of the drag.
            if (m_Dragging && ImGui::IsMouseReleased(ImGuiMouseButton_Left) && m_Target.Zone.Side != DockDropSide::None &&
                !m_Payload.empty())
                m_Pending = Pending {m_Target, m_Payload};
            m_Dragging = false;
            m_Target   = {};
            m_Fade     = 0.0f;
            m_Payload.clear();
            return;
        }
        m_Dragging = true;
        m_Payload.clear();
        if (dragged->DockNodeAsHost)
            CollectWindows(dragged->DockNodeAsHost, m_Payload);
        else
            m_Payload.emplace_back(dragged->Name);
        // ImGui's "hold Shift to dock" hint would contradict the zones: it waits for a still mouse.
        g.MouseStationaryTimer = 0.0f;

        // The ghost: the dragged panel follows the mouse translucent.
        if (dragged->ViewportOwned && dragged->Viewport)
            dragged->Viewport->Alpha = std::min(dragged->Viewport->Alpha, GhostAlpha);
        else
            for (ImGuiWindow* window : g.Windows)
                if (window->Active && window->RootWindowDockTree == dragged && window->DrawList)
                    for (ImDrawVert& vertex : window->DrawList->VtxBuffer)
                    {
                        const ImU32 alpha = (vertex.col >> IM_COL32_A_SHIFT) & 0xFF;
                        vertex.col        = (vertex.col & ~IM_COL32_A_MASK) | (ImU32(float(alpha) * GhostAlpha) << IM_COL32_A_SHIFT);
                    }

        if (!m_TabDrag)
        {
            m_Target = {};
            m_Fade   = 0.0f;
            return;
        }
        Target target = FindTarget(dragged);
        if (target.Zone.Side == DockDropSide::None)
        {
            // No zone: only the faint frame around the layout under the mouse.
            m_Target = target;
            m_Fade   = 0.0f;
            Draw(m_Target, dragged);
            return;
        }
        const float dt = g.IO.DeltaTime;
        if (m_Target.Zone.Side == DockDropSide::None)
        {
            m_Fade = 0.0f;
            m_From = m_Shown = target.Zone.Result;
            m_Move = 1.0f;
        }
        else if (!Same(target.Zone.Result, m_Target.Zone.Result))
        {
            m_From = m_Shown;
            m_Move = 0.0f;
        }
        m_Fade             = std::min(1.0f, m_Fade + dt / FadeSeconds);
        m_Move             = std::min(1.0f, m_Move + dt / MoveSeconds);
        const float eased  = 1.0f - (1.0f - m_Move) * (1.0f - m_Move) * (1.0f - m_Move);
        const ImRect& goal = target.Zone.Result;
        m_Shown = {ImLerp(m_From.Min, goal.Min, eased), ImLerp(m_From.Max, goal.Max, eased)};
        m_Target = target;
        Draw(m_Target, dragged);
    }

    ImGuiWindow* DockDropOverlay::OverlayWindow()
    {
        ImGuiWindow* window = ImGui::FindWindowByName(WindowName());
        return window && window->Active ? window : nullptr;
    }

    void DockDropOverlay::Draw(const Target& target, ImGuiWindow* dragged) const
    {
        using EditorTheme::Px;
        // A window of its own, ordered just below the dragged panel: the ghost stays above the zones.
        ImGuiViewport* viewport = target.Viewport ? target.Viewport : ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->Pos);
        ImGui::SetNextWindowSize(viewport->Size);
        ImGui::SetNextWindowViewport(viewport->ID);
        ImGui::Begin(WindowName(),
                     nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBackground |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoFocusOnAppearing |
                         ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav);
        ImGuiWindow* window = ImGui::GetCurrentWindow();
        ImDrawList*  draw   = window->DrawList;
        draw->PushClipRectFullScreen();
        DrawZones(draw, target);
        draw->PopClipRect();
        ImGui::End();
        // The dragged panel is usually an OS window of its own; the zones then go over every window of theirs, or
        // a panel raised after the overlay was created covers them.
        if (dragged && dragged->Viewport == window->Viewport)
            ImGui::BringWindowToDisplayBehind(window, dragged);
        else
            ImGui::BringWindowToDisplayFront(window);
    }

    void DockDropOverlay::DrawZones(ImDrawList* draw, const Target& target) const
    {
        using EditorTheme::Px;
        const auto& theme = EditorTheme::Colors();
        const float thin = Px(1.0f), bold = Px(2.0f), frameInset = Px(3.0f);
        if (target.Zone.LayoutEdge)
        {
            // A new area along the whole edge of the layout: amber, told apart from a split of one panel.
            const float  rounding = ImGui::GetStyle().WindowRounding;
            const ImRect layout   = Inset(target.Layout, thin);
            const ImRect shown    = Inset(m_Shown, frameInset);
            draw->AddRect(layout.Min, layout.Max, Colour(theme.Warning, m_Fade), rounding, 0, bold);
            draw->AddRectFilled(shown.Min, shown.Max, Colour(theme.Warning, 0.2f * m_Fade), rounding);
            draw->AddRect(shown.Min, shown.Max, Colour(theme.Warning, m_Fade), rounding, 0, bold);
            return;
        }
        // While a tab is dragged, a faint frame around the whole layout says its edges take a new area.
        if (HasArea(target.Layout))
        {
            const ImRect layout = Inset(target.Layout, thin * 0.5f);
            draw->AddRect(layout.Min, layout.Max, Colour(theme.Warning, FaintFrameAlpha), ImGui::GetStyle().WindowRounding, 0, thin);
        }
        if (target.Zone.Side == DockDropSide::None)
            return;
        // Everything below the tab bar, on one inset area: the outline, the diagonals and the fills meet there.
        const ImRect zones = Inset(target.Zone.Zones, thin);
        if (!HasArea(zones))
            return;
        const float  rounding = std::min(ImGui::GetStyle().WindowRounding, 0.5f * std::min(zones.GetWidth(), zones.GetHeight()));
        const ImRect inner    = InnerRect(zones);
        const ImU32  line     = Colour(theme.Accent, 0.6f * m_Fade);
        const ImU32  fill     = Colour(theme.Accent, 0.25f * m_Fade);
        const DockDropCorners corners = RoundedDockDropCorners(zones, inner, rounding);
        const ImVec2  innerTR {inner.Max.x, inner.Min.y}, innerBL {inner.Min.x, inner.Max.y};
        const float   pi = IM_PI;
        // The hovered zone, filled up to the rounded outline.
        switch (target.Zone.Side)
        {
        case DockDropSide::Tab: draw->AddRectFilled(inner.Min, inner.Max, fill, rounding); break;
        case DockDropSide::Left:
            draw->PathLineTo(corners.Point[0]);
            draw->PathLineTo(inner.Min);
            draw->PathLineTo(innerBL);
            draw->PathLineTo(corners.Point[3]);
            draw->PathArcTo(corners.Centre[3], rounding, corners.Angle[3], pi);
            draw->PathArcTo(corners.Centre[0], rounding, pi, corners.Angle[0]);
            draw->PathFillConvex(fill);
            break;
        case DockDropSide::Right:
            draw->PathLineTo(corners.Point[1]);
            draw->PathArcTo(corners.Centre[1], rounding, corners.Angle[1], 2.0f * pi);
            draw->PathArcTo(corners.Centre[2], rounding, 0.0f, corners.Angle[2]);
            draw->PathLineTo(inner.Max);
            draw->PathLineTo(innerTR);
            draw->PathFillConvex(fill);
            break;
        case DockDropSide::Up:
            draw->PathLineTo(corners.Point[0]);
            draw->PathArcTo(corners.Centre[0], rounding, corners.Angle[0], 1.5f * pi);
            draw->PathArcTo(corners.Centre[1], rounding, 1.5f * pi, corners.Angle[1]);
            draw->PathLineTo(innerTR);
            draw->PathLineTo(inner.Min);
            draw->PathFillConvex(fill);
            break;
        case DockDropSide::Down:
            draw->PathLineTo(corners.Point[3]);
            draw->PathLineTo(innerBL);
            draw->PathLineTo(inner.Max);
            draw->PathLineTo(corners.Point[2]);
            draw->PathArcTo(corners.Centre[2], rounding, corners.Angle[2], 0.5f * pi);
            draw->PathArcTo(corners.Centre[3], rounding, 0.5f * pi, corners.Angle[3]);
            draw->PathFillConvex(fill);
            break;
        default: break;
        }
        // The diagonals start on the rounded outline, so they meet its curve instead of the sharp corner.
        draw->AddLine(corners.Point[0], inner.Min, line, thin);
        draw->AddLine(corners.Point[1], innerTR, line, thin);
        draw->AddLine(corners.Point[2], inner.Max, line, thin);
        draw->AddLine(corners.Point[3], innerBL, line, thin);
        draw->AddRect(inner.Min, inner.Max, line, rounding, 0, thin);
        draw->AddRect(zones.Min, zones.Max, line, rounding, 0, thin);
        // The tab bar, when it is the target: framed around it, not drawn over its titles.
        if (target.Zone.Side == DockDropSide::Tab && HasArea(target.TabBar) && Inside(target.TabBar, ImGui::GetIO().MousePos))
            DrawDockDropTabBarTarget(draw, target.TabBar, m_Fade);
        // Where the panel goes, over the area below the tab bar.
        ImRect shown = m_Shown;
        shown.Min.y  = std::max(shown.Min.y, target.Zone.Zones.Min.y);
        shown        = Inset(shown, frameInset);
        if (HasArea(shown))
            draw->AddRect(shown.Min, shown.Max, Colour(theme.Accent, m_Fade), rounding, 0, bold);
    }

    ImVec2 DockTabDetachThreshold()
    {
        // As TabItemEx (imgui_widgets.cpp) undocks a dragged tab.
        const ImGuiContext& g    = *GImGui;
        const float         base = g.FontSize;
        return {base * 2.2f, base * 1.5f + ImClamp((ImFabs(g.IO.MouseDragMaxDistanceAbs[0].x) - base * 2.0f) * 0.20f, 0.0f, base * 4.0f)};
    }

    void DrawDockDropTabBarTarget(ImDrawList* draw, const ImRect& bar, float fade)
    {
        using EditorTheme::Px;
        const ImRect frame    = Inset(bar, Px(1.0f));
        const float  rounding = std::min(ImGui::GetStyle().WindowRounding, 0.5f * std::min(frame.GetWidth(), frame.GetHeight()));
        draw->AddRect(frame.Min, frame.Max, Colour(EditorTheme::Colors().Accent, fade), rounding, 0, Px(2.0f));
    }

    void DockDropOverlay::ApplyPending()
    {
        if (!m_Pending)
            return;
        const Pending pending = std::move(*m_Pending);
        m_Pending.reset();
        const Target& into = pending.Into;
        ImGuiID       leaf = into.Node, root = into.Root;
        if (into.Window)
        {
            // A plain floating window: a dock node in its place, holding it, to split or join.
            ImGuiWindow* window = ImGui::FindWindowByID(into.Window);
            if (!window)
                return;
            leaf = root = ImGui::DockBuilderAddNode(0, ImGuiDockNodeFlags_None);
            ImGui::DockBuilderSetNodePos(leaf, window->Pos);
            ImGui::DockBuilderSetNodeSize(leaf, window->Size);
            ImGui::DockBuilderDockWindow(window->Name, leaf);
        }
        const ImGuiID split = into.Zone.LayoutEdge ? root : leaf;
        if (!split || !ImGui::DockBuilderGetNode(split) || !ImGui::DockBuilderGetNode(root))
            return;
        ImGuiID target = split;
        if (into.Zone.Side != DockDropSide::Tab)
            ImGui::DockBuilderSplitNode(split, Direction(into.Zone.Side),
                                        into.Zone.LayoutEdge ? DockDropLayoutShare : DockDropSplitShare, &target, nullptr);
        for (const auto& name : pending.Windows)
            ImGui::DockBuilderDockWindow(name.c_str(), target);
        ImGui::DockBuilderFinish(root);
    }
} // namespace Kans
