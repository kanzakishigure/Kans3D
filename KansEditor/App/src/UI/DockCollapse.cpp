#include "DockCollapse.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "Kans3D/ImGui/EditorTheme.h"
#include "FloatingWindows.h"

namespace Kans
{
    namespace
    {
        std::string LineWindowName(ImGuiID node)
        {
            char name[32];
            std::snprintf(name, sizeof(name), "##DockLine.%08X", node);
            return name;
        }

        // Every dock node of the context (the main layout's and the floating windows').
        template <typename Visit>
        void ForEachNode(Visit visit)
        {
            ImGuiContext& g = *GImGui;
            for (int n = 0; n < g.DockContext.Nodes.Data.Size; ++n)
                if (auto* node = static_cast<ImGuiDockNode*>(g.DockContext.Nodes.Data[n].val_p))
                    visit(node);
        }
    } // namespace

    // Just above the layout's host window: above its panels, below the windows in front of it.
    void PlaceWindowAbove(ImGuiWindow* window, ImGuiWindow* root)
    {
        ImGuiContext& g  = *GImGui;
        const int     at = ImGui::FindWindowDisplayIndex(root);
        if (at < 0)
            return;
        for (int i = at + 1; i < g.Windows.Size; ++i)
        {
            ImGuiWindow* other = g.Windows[i];
            if (other == window || (other->Flags & ImGuiWindowFlags_ChildWindow) || other->RootWindowDockTree == root)
                continue;
            ImGui::BringWindowToDisplayBehind(window, other);
            return;
        }
        ImGui::BringWindowToDisplayFront(window);
    }

    ImRect DockHiddenLineRect(const ImRect& split, int side, float thickness)
    {
        if (side == 0)
            return {split.Min.x, split.Min.y, split.Min.x + thickness, split.Max.y};
        return {split.Max.x - thickness, split.Min.y, split.Max.x, split.Max.y};
    }

    float DockEdgeDragWidth(const ImRect& split, int side, float mouse, float grab)
    {
        const float at = mouse - grab;
        return side == 0 ? at - split.Min.x : split.Max.x - at;
    }

    void DockSplitterDraggedWidths(const ImRect& split, float gap, float spacing, float widths[2])
    {
        widths[0] = gap - split.Min.x;
        widths[1] = split.Max.x - (gap + spacing);
    }

    float DockWindowMinimumHeight(float tabBar, float menuBar, float windowRounding)
    {
        return std::max(IMGUI_WINDOW_HARD_MIN_SIZE, tabBar + menuBar + std::max(0.0f, windowRounding - 1.0f));
    }

    void DockCollapse::InstallSettingsHandler(const char* section)
    {
        m_Settings.Install(
            section,
            [this](const char* key, const char* value) {
                if (std::strcmp(value, "1") == 0)
                    if (const auto id = ImGuiID(std::strtoul(key, nullptr, 16)))
                        m_Hidden.insert(id);
            },
            [this](ImGuiTextBuffer& buffer) {
                for (const ImGuiID id : m_Hidden)
                    buffer.appendf("0x%08X=1\n", id);
            });
    }

    void DockCollapse::Reset()
    {
        m_Hidden.clear();
        m_Lines.clear();
        m_Drag.reset();
    }

    void DockCollapse::ApplyMinimumHeight()
    {
        // The splitters and the layout keep every node at least this tall: exactly its tab bar.
        ImGui::GetStyle().WindowMinSize.y = ImGui::GetFrameHeight();
    }

    bool DockCollapse::Handles(ImGuiDockNode* node) const
    {
        const auto* root = ImGui::DockNodeGetRootNode(node);
        return root->WindowClass.ClassId == m_Class && root->ID != m_HiddenLayout;
    }

    void DockCollapse::Update(ImGuiID hiddenLayout)
    {
        m_HiddenLayout = hiddenLayout;
        // Nodes gone from the layout (rebuilt, merged) are forgotten.
        for (auto it = m_Hidden.begin(); it != m_Hidden.end();)
        {
            const ImGuiDockNode* node = ImGui::DockBuilderGetNode(*it);
            it                        = node && node->ParentNode ? std::next(it) : m_Hidden.erase(it);
        }
        if (m_Drag)
            FollowDrag();
        else
            HideFromSplitter();
        DrawLines();
        CollapseStacked();
    }

    ImGuiID DockCollapse::SplitterID(const ImGuiDockNode* node)
    {
        // As DockNodeTreeUpdateSplitter: PushID(node->ID) inside the host window, then "##Splitter".
        return ImGui::GetIDWithSeed("##Splitter", nullptr, ImGui::GetIDWithSeed(int(node->ID), node->HostWindow->ID));
    }

    void DockCollapse::Hide(ImGuiID node)
    {
        if (m_Hidden.insert(node).second)
            ImGui::MarkIniSettingsDirty();
    }

    void DockCollapse::Show(ImGuiDockNode* node, float width)
    {
        ImGuiContext&  g       = *GImGui;
        ImGuiDockNode* parent  = node->ParentNode;
        ImGuiDockNode* sibling = parent->ChildNodes[parent->ChildNodes[0] == node ? 1 : 0];
        const float    minimum = g.Style.WindowMinSize.x;
        const float    avail   = parent->Size.x - g.Style.DockingSeparatorSize;
        // At the dragged width, at least the minimum, and leaving the neighbour its minimum.
        width = ImTrunc(std::max(minimum, std::min(width, avail - minimum)));
        if (m_Hidden.erase(node->ID) || node->SizeRef.x != width)
        {
            node->SizeRef.x = width;
            if (sibling)
                sibling->SizeRef.x = avail - width;
            ImGui::MarkIniSettingsDirty();
        }
    }

    void DockCollapse::HideFromSplitter()
    {
        ImGuiContext& g = *GImGui;
        if (!g.ActiveId || !g.IO.MouseDown[ImGuiMouseButton_Left])
            return;
        ImGuiDockNode* split = nullptr;
        ForEachNode([&](ImGuiDockNode* node) {
            if (!Handles(node))
                return;
            if (!split && node->IsSplitNode() && node->SplitAxis == ImGuiAxis_X && node->HostWindow &&
                node->ChildNodes[0]->IsVisible && node->ChildNodes[1]->IsVisible && SplitterID(node) == g.ActiveId)
                split = node;
        });
        if (!split)
            return;
        // Where the drag puts the splitter's gap (ImGui stops it at the minimum; the mouse goes on).
        const float mouse = g.IO.MousePos.x;
        const float gap   = mouse - g.ActiveIdClickOffset.x + g.WindowsBorderHoverPadding;
        float       widths[2];
        DockSplitterDraggedWidths(split->Rect(), gap, g.Style.DockingSeparatorSize, widths);
        for (int side = 0; side < 2; ++side)
        {
            ImGuiDockNode* child = split->ChildNodes[side];
            // The layout's centre (ImGui's central node) always stays.
            if (!DockPanelHides(widths[side], g.Style.WindowMinSize.x) || child->HasCentralNodeChild)
                continue;
            Hide(child->ID);
            ImGui::ClearActiveID();
            // The drag goes on along the line: dragged back past the minimum, the panel shows again.
            const float edge = side == 0 ? split->Pos.x : split->Pos.x + split->Size.x;
            m_Drag           = Drag {child->ID, side, mouse - edge - (side == 0 ? widths[side] : -widths[side])};
            return;
        }
    }

    void DockCollapse::FollowDrag()
    {
        ImGuiContext&  g      = *GImGui;
        ImGuiDockNode* node   = ImGui::DockBuilderGetNode(m_Drag->Node);
        ImGuiDockNode* parent = node ? node->ParentNode : nullptr;
        if (!g.IO.MouseDown[ImGuiMouseButton_Left] || !parent || !parent->IsVisible || parent->SplitAxis != ImGuiAxis_X ||
            parent->ChildNodes[m_Drag->Side] != node || !Handles(parent))
        {
            m_Drag.reset();
            return;
        }
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        const float width = DockEdgeDragWidth(parent->Rect(), m_Drag->Side, g.IO.MousePos.x, m_Drag->Grab);
        if (DockPanelHides(width, g.Style.WindowMinSize.x))
            Hide(node->ID);
        else
            Show(node, width);
    }

    void DockCollapse::DrawLines()
    {
        using EditorTheme::Px;
        ImGuiContext& g     = *GImGui;
        const auto&   theme = EditorTheme::Colors();
        m_Lines.clear();
        for (const ImGuiID id : m_Hidden)
        {
            ImGuiDockNode* node   = ImGui::DockBuilderGetNode(id);
            ImGuiDockNode* parent = node ? node->ParentNode : nullptr;
            // Once ImGui has emptied the node (its windows are no longer submitted), along its parent's edge.
            if (!parent || node->IsVisible || !parent->IsVisible || !parent->HostWindow || parent->SplitAxis != ImGuiAxis_X ||
                !Handles(parent))
                continue;
            Line line;
            line.Node = id;
            line.Side = parent->ChildNodes[0] == node ? 0 : 1;
            line.Rect = DockHiddenLineRect(parent->Rect(), line.Side, Px(LinePixels));

            ImGuiWindow* host = parent->HostWindow;
            ImGui::SetNextWindowPos(line.Rect.Min);
            if (host->Viewport)
                ImGui::SetNextWindowViewport(host->Viewport->ID);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0.0f, 0.0f});
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
            // Sized to the line: an auto-resized window may be as narrow as 4 pixels.
            ImGui::Begin(LineWindowName(id).c_str(),
                         nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
                             ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus |
                             ImGuiWindowFlags_NoNav);
            ImGui::PopStyleVar(3);
            ImGuiWindow* window = ImGui::GetCurrentWindow();
            ImGui::SetCursorScreenPos(line.Rect.Min);
            ImGui::InvisibleButton("##Line", line.Rect.GetSize());
            const bool dragged = m_Drag && m_Drag->Node == id;
            line.Hovered       = ImGui::IsItemHovered() || ImGui::IsItemActive() || dragged;
            if (line.Hovered)
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            if (ImGui::IsItemActivated())
            {
                const float edge = line.Side == 0 ? parent->Pos.x : parent->Pos.x + parent->Size.x;
                m_Drag           = Drag {id, line.Side, g.IO.MousePos.x - edge};
            }
            window->DrawList->AddRectFilled(line.Rect.Min, line.Rect.Max,
                                            ImGui::ColorConvertFloat4ToU32(line.Hovered ? theme.Accent : theme.TextDim));
            ImGui::End();
            PlaceWindowAbove(window, host->RootWindowDockTree);
            m_Lines.push_back(line);
        }
    }

    void DockCollapse::CollapseStacked() const
    {
        ImGuiContext& g      = *GImGui;
        ForEachNode([&](ImGuiDockNode* node) {
            if (!Handles(node))
                return;
            if (!node->IsLeafNode() || !node->IsVisible || !node->HostWindow || node->IsHiddenTabBar() || node->IsNoTabBar())
                return;
            const float tabBar = FloatingWindows::TabBarHeight(node);
            for (ImGuiWindow* window : node->Windows)
            {
                // Taller than its node it would overlap the next panel: the content is hidden, the tab bar stays.
                const float minimum = DockWindowMinimumHeight(tabBar, window->MenuBarHeight, g.Style.WindowRounding);
                if (DockContentCollapsed(node->Size.y, minimum) && window->HiddenFramesCanSkipItems < 2)
                    window->HiddenFramesCanSkipItems = 2; // Begin counts one down before it hides the window.
            }
        });
    }

    bool DockCollapse::IsHidden(ImGuiID id) const
    {
        if (m_Hidden.empty() || !id)
            return false;
        const ImGuiDockNode* node = ImGui::DockBuilderGetNode(id);
        if (!node)
            return m_Hidden.count(id) != 0;
        for (; node; node = node->ParentNode)
            if (m_Hidden.count(node->ID))
                return true;
        return false;
    }

    bool DockCollapse::IsWindowHidden(const ImGuiWindow* window) const { return window && IsHidden(window->DockId); }

    bool DockCollapse::IsWindowHidden(const char* name) const
    {
        if (m_Hidden.empty())
            return false;
        if (const ImGuiWindow* window = ImGui::FindWindowByName(name))
            return IsWindowHidden(window);
        // Not created yet this session: where imgui.ini docked it.
        const ImGuiWindowSettings* settings = ImGui::FindWindowSettingsByID(ImHashStr(name));
        return settings && IsHidden(settings->DockId);
    }

    bool DockCollapse::Reveal(const char* name)
    {
        if (!IsWindowHidden(name))
            return false;
        ImGuiID dock = 0;
        if (const ImGuiWindow* window = ImGui::FindWindowByName(name))
            dock = window->DockId;
        else if (const ImGuiWindowSettings* settings = ImGui::FindWindowSettingsByID(ImHashStr(name)))
            dock = settings->DockId;
        // Every hidden node on the way up comes back at its minimum width.
        for (ImGuiDockNode* node = ImGui::DockBuilderGetNode(dock); node; node = node->ParentNode)
            if (m_Hidden.count(node->ID) && node->ParentNode)
                Show(node, GImGui->Style.WindowMinSize.x);
        if (m_Drag && !IsHidden(m_Drag->Node))
            m_Drag.reset();
        return true;
    }

    ImGuiWindow* DockCollapse::LineWindow(ImGuiID node)
    {
        ImGuiWindow* window = ImGui::FindWindowByName(LineWindowName(node).c_str());
        return window && window->Active ? window : nullptr;
    }
} // namespace Kans
