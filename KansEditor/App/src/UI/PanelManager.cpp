#include "PanelManager.h"
#include "EditorMenus.h"
#include <imgui_internal.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/ImGui/ImGuiRecovery.h"
#include "KansEditorCore/EditorPreferences.h"
#include "EditorIcons.h"
#include "Widgets.h"

namespace Kans
{
    namespace
    {
        constexpr float DrawerSlideSeconds = 0.12f;

        // The narrowest a slid-out sidebar panel gets, at scale 1.
        constexpr float SidebarWidthLowest = 160.0f;
        // A restored panel whose node is gone gets this share of the layout on its side.
        constexpr float SidebarRestoreShare = 0.2f;

        // `text` read top to bottom (turned a quarter clockwise), centred on `centre`.
        void AddVerticalText(ImDrawList* draw, ImVec2 centre, ImU32 colour, const char* text)
        {
            const ImVec2 size  = ImGui::CalcTextSize(text);
            const int    first = draw->VtxBuffer.Size;
            // Laid out across, then turned: keep the glyphs that are outside the strip before turning.
            draw->PushClipRect({-1.0e5f, -1.0e5f}, {1.0e5f, 1.0e5f}, false);
            draw->AddText({IM_ROUND(centre.x - size.x * 0.5f), IM_ROUND(centre.y - size.y * 0.5f)}, colour, text);
            draw->PopClipRect();
            for (int i = first; i < draw->VtxBuffer.Size; ++i)
            {
                ImDrawVert& vertex = draw->VtxBuffer[i];
                const float dx = vertex.pos.x - centre.x, dy = vertex.pos.y - centre.y;
                vertex.pos     = {centre.x - dy, centre.y + dx};
            }
        }
    } // namespace

    void
    PanelManager::DrawStandalone(const std::string& id, const std::string& title, const std::function<void()>& draw)
    {
        // Docked in a panel hidden beside another: not submitted, as the registered panels.
        auto& windows = m_StandaloneWindows[id];
        if (!windows.empty() && std::all_of(windows.begin(), windows.end(), [this](ImGuiID window) {
                return m_Collapse.IsWindowHidden(ImGui::FindWindowByID(window));
            }))
            return;
        ImGuiContext& g     = *GImGui;
        const int     first = g.WindowsActiveCount;
        auto& error = m_StandaloneErrors[id];
        if (error.Message().empty())
        {
            const ImGuiRecovery recovery;
            if (!error.Try("Panel " + title, draw))
                recovery.Recover();
        }
        windows.clear();
        for (const ImGuiWindow* window : g.Windows)
            if (window->LastFrameActive == g.FrameCount && window->BeginOrderWithinContext >= first &&
                window->BeginOrderWithinContext < g.WindowsActiveCount && window->DockId != 0)
                windows.push_back(window->ID);
        if (!error.Message().empty())
        {
            FloatingWindows::BeginWindow((title + "###" + id + "Error").c_str(), nullptr);
            ImGui::TextColored(EditorTheme::Colors().Danger, "%s", error.Message().c_str());
            if (ImGui::Button("Retry"))
                error.Recovered("Panel " + title);
            ImGui::End();
        }
    }
    void PanelManager::Retry(const std::string& id)
    {
        if (auto* panel = Find(id))
            panel->Error.Recovered("Panel " + panel->Spec.Title);
    }
    void PanelManager::Register(PanelSpec spec, std::function<void()> draw)
    {
        Panel panel;
        panel.Open = spec.DefaultOpen || !spec.Closable;
        if (const auto saved = m_SavedOpen.find(spec.ID); saved != m_SavedOpen.end() && spec.Closable)
            panel.Open = saved->second;
        panel.Spec = std::move(spec);
        panel.Draw = std::move(draw);
        m_Panels.push_back(std::move(panel));
    }

    PanelManager::Panel* PanelManager::Find(const std::string& id)
    {
        for (auto& panel : m_Panels)
            if (panel.Spec.ID == id)
                return &panel;
        return nullptr;
    }

    const PanelManager::Panel* PanelManager::Find(const std::string& id) const
    {
        return const_cast<PanelManager*>(this)->Find(id);
    }

    void PanelManager::Open(const std::string& id, bool focus)
    {
        m_LastOpened = id;
        if (auto* panel = Find(id); panel && IsInSidebar(id))
        {
            // In the sidebar: back as its tab there, slid out.
            panel->Open = true;
            if (focus && !IsSidebarPinned(id))
                m_SidebarOpen = id;
            else if (focus)
                m_SidebarOpen.clear();
            return;
        }
        if (auto* panel = Find(id))
        {
            panel->Reopened     = panel->Reopened || !panel->Open;
            panel->Open         = true;
            panel->FocusRequest = focus;
        }
    }

    void PanelManager::Close(const std::string& id)
    {
        const auto* panel = Find(id);
        if (!panel || !panel->Open || !panel->Spec.Closable)
            return;
        const auto close = [this, id] {
            if (auto* target = Find(id))
                target->Open = false;
            if (m_SidebarOpen == id)
                m_SidebarOpen.clear();
        };
        if (m_ConfirmClose)
            m_ConfirmClose(id, close);
        else
            close();
    }

    void PanelManager::Toggle(const std::string& id)
    {
        if (IsOpen(id))
            Close(id);
        else
            Open(id);
    }

    bool PanelManager::IsOpen(const std::string& id) const
    {
        const auto* panel = Find(id);
        return panel && panel->Open;
    }

    std::string PanelManager::WindowName(const Panel& panel) const
    {
        // "###id" keeps the window identity (and its dock slot) independent of the title.
        if (panel.Spec.ID == "AIActivity")
            return "AI###AIActivity";
        std::string name = panel.Spec.Icon;
        if (!name.empty())
            name += "  ";
        return name + panel.Spec.Title + "###" + panel.Spec.ID;
    }

    bool PanelManager::HasDockLocation(const std::string& name)
    {
        ImGuiID dock = 0;
        if (const ImGuiWindow* window = ImGui::FindWindowByName(name.c_str()))
            dock = window->DockId;
        else if (const ImGuiWindowSettings* settings = ImGui::FindWindowSettingsByID(ImHashStr(name.c_str())))
            dock = settings->DockId;
        return dock && ImGui::DockBuilderGetNode(dock);
    }

    bool PanelManager::IsDockedIn(const std::string& name, ImGuiID dockspace)
    {
        ImGuiID dock = 0;
        if (const ImGuiWindow* window = ImGui::FindWindowByName(name.c_str()))
            dock = window->DockId;
        else if (const ImGuiWindowSettings* settings = ImGui::FindWindowSettingsByID(ImHashStr(name.c_str())))
            dock = settings->DockId;
        ImGuiDockNode* node = dock ? ImGui::DockBuilderGetNode(dock) : nullptr;
        return node && ImGui::DockNodeGetRootNode(node)->ID == dockspace;
    }

    float PanelManager::LayoutGap() { return EditorTheme::Px(4.0f); }

    const ImGuiViewport* PanelManager::HostViewport() const
    {
        const ImGuiViewport* host = m_HostViewport ? ImGui::FindViewportByID(m_HostViewport) : nullptr;
        return host ? host : ImGui::GetMainViewport();
    }

    void PanelManager::SetNextPanelClass() const
    {
        if (!m_Class)
            return;
        ImGuiWindowClass dockClass;
        dockClass.ClassId               = m_Class;
        dockClass.DockingAllowUnclassed = false;
        ImGui::SetNextWindowClass(&dockClass);
    }

    bool PanelManager::IsHidden(const std::string& id) const
    {
        const Panel* panel = Find(id);
        return panel && m_Collapse.IsWindowHidden(WindowName(*panel).c_str());
    }

    void PanelManager::DrawDockSpace(ImGuiID dockspace)
    {
        const float  gap   = LayoutGap();
        const ImVec2 from  = ImGui::GetCursorScreenPos();
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        // Below the menu band, above the status bar, between the window's edges: a gap on every side.
        m_LayoutRect = {from.x + gap, from.y + gap, from.x + avail.x - gap, from.y + avail.y - StatusBarHeight() - gap};
        // A sidebar holding a panel takes a strip of its own on its edge; the layout shrinks by it and a gap.
        m_SidebarTabRects.clear();
        m_SidebarHovered.clear();
        const float strip = SidebarStripWidth();
        if (const auto tabs = SidebarTabs(SidebarSide::Left); !tabs.empty())
        {
            DrawSidebarStrip(tabs, {m_LayoutRect.Min.x, m_LayoutRect.Min.y, m_LayoutRect.Min.x + strip, m_LayoutRect.Max.y});
            m_LayoutRect.Min.x += strip + gap;
        }
        if (const auto tabs = SidebarTabs(SidebarSide::Right); !tabs.empty())
        {
            DrawSidebarStrip(tabs, {m_LayoutRect.Max.x - strip, m_LayoutRect.Min.y, m_LayoutRect.Max.x, m_LayoutRect.Max.y});
            m_LayoutRect.Max.x -= strip + gap;
        }
        const ImVec2 size {std::max(1.0f, m_LayoutRect.GetWidth()), std::max(1.0f, m_LayoutRect.GetHeight())};
        m_HostViewport = ImGui::GetWindowViewport()->ID;
        PrepareDockSpace(dockspace, size);
        ImGui::SetCursorScreenPos(m_LayoutRect.Min);
        ImGuiWindowClass dockClass;
        dockClass.ClassId               = m_Class;
        dockClass.DockingAllowUnclassed = false;
        ImGui::DockSpace(dockspace, size, 0, m_Class ? &dockClass : nullptr);
    }

    void PanelManager::PrepareDockSpace(ImGuiID dockspace, ImVec2 size)
    {
        const bool firstLayout = !m_DockSpace;
        m_DockSpace = dockspace;
        m_Floating.ApplyPending();
        DockCollapse::ApplyMinimumHeight();
        if (!ImGui::DockBuilderGetNode(dockspace) || m_ResetLayout)
        {
            m_ResetLayout = false;
            m_Collapse.Reset();
            // Every panel back in the default layout: no sidebars.
            m_Sidebar.clear();
            m_SidebarOpen.clear();
            m_PendingRestores.clear();
            ImGui::MarkIniSettingsDirty();
            ImGui::DockBuilderRemoveNode(dockspace);
            ImGui::DockBuilderAddNode(dockspace, ImGuiDockNodeFlags_DockSpace);
            ImGui::DockBuilderSetNodeSize(dockspace, size);
            // The left and right columns take the full height; the bottom area lies under the centre, in its column.
            // An area no panel uses is left out.
            const auto used = [this](PanelDock dock) {
                return std::any_of(m_Panels.begin(), m_Panels.end(),
                                   [dock](const Panel& panel) { return panel.Spec.Dock == dock && !panel.Spec.DrawerOnly; });
            };
            ImGuiID center = dockspace, left = dockspace, right = dockspace, bottom = dockspace;
            if (m_LeftShare > 0.0f && used(PanelDock::Left))
                ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, m_LeftShare, &left, &center);
            if (m_RightShare > 0.0f && used(PanelDock::Right))
                ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, m_RightShare, &right, &center);
            if (m_BottomShare > 0.0f && used(PanelDock::Bottom))
                ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, m_BottomShare, &bottom, &center);
            left   = left == dockspace ? center : left;
            right  = right == dockspace ? center : right;
            bottom = bottom == dockspace ? center : bottom;
            m_BottomNode = bottom;
            // Each panel's node: its area's, or (under another panel) the lower part of that panel's node.
            std::vector<std::pair<const Panel*, ImGuiID>> placed;
            for (const auto& panel : m_Panels)
                if (panel.Spec.Dock != PanelDock::Floating && !panel.Spec.DrawerOnly && panel.Spec.Under.empty())
                    placed.push_back({&panel, panel.Spec.Dock == PanelDock::Left   ? left :
                                              panel.Spec.Dock == PanelDock::Right  ? right :
                                              panel.Spec.Dock == PanelDock::Bottom ? bottom :
                                                                                     center});
            for (const auto& panel : m_Panels)
            {
                if (panel.Spec.Dock == PanelDock::Floating || panel.Spec.DrawerOnly || panel.Spec.Under.empty())
                    continue;
                const auto above = std::find_if(placed.begin(), placed.end(),
                                                [&](const auto& entry) { return entry.first->Spec.ID == panel.Spec.Under; });
                if (above == placed.end())
                    continue;
                const ImGuiID split = above->second;
                ImGuiID       upper = split, lower = split;
                ImGui::DockBuilderSplitNode(split, ImGuiDir_Down, panel.Spec.UnderShare, &lower, &upper);
                for (auto& entry : placed)
                    if (entry.second == split)
                        entry.second = upper;
                placed.push_back({&panel, lower});
            }
            for (const auto& [panel, node] : placed)
                ImGui::DockBuilderDockWindow(WindowName(*panel).c_str(), node);
            ImGui::DockBuilderFinish(dockspace);
            m_SelectDefaultTabs = true;
            // Panels with a drawer are reached from the status bar: the default layout leaves them out
            // (their dock area is kept for Dock in Layout and the Window menu).
            for (const auto& id : m_Drawers)
                if (auto* panel = Find(id); panel && panel->Spec.Closable &&
                                            std::find(m_PendingDocks.begin(), m_PendingDocks.end(), id) == m_PendingDocks.end())
                    panel->Open = false;
        }
        else if (firstLayout)
        {
            // Older layouts have no open-state entry for the new tab. Never re-dock a saved panel.
            for (const auto& panel : m_Panels)
            {
                if (panel.Spec.DockBeside.empty() || m_SavedOpen.count(panel.Spec.ID))
                    continue;
                const auto* beside = Find(panel.Spec.DockBeside);
                if (!beside)
                    continue;
                const auto  name  = WindowName(*beside);
                const auto* saved = ImGui::FindWindowSettingsByID(ImHashStr(name.c_str()));
                if (!saved)
                    continue;
                ImGuiID target = saved->DockId;
                if (!target || !ImGui::DockBuilderGetNode(target))
                {
                    // A standalone floating window needs a tab bar at its existing position.
                    target = ImGui::DockBuilderAddNode();
                    ImGui::DockBuilderSetNodePos(
                        target,
                        {float(saved->Pos.x + saved->ViewportPos.x), float(saved->Pos.y + saved->ViewportPos.y)});
                    ImGui::DockBuilderSetNodeSize(target, {float(saved->Size.x), float(saved->Size.y)});
                    ImGui::DockBuilderDockWindow(name.c_str(), target);
                }
                ImGui::DockBuilderDockWindow(WindowName(panel).c_str(), target);
                ImGui::DockBuilderFinish(target);
            }
        }
        m_DockDrop.ApplyPending();
        DockPending();
        RestorePending();
    }

    ImGuiID PanelManager::BottomArea()
    {
        const auto inLayout = [this](ImGuiID id) {
            ImGuiDockNode* node = id ? ImGui::DockBuilderGetNode(id) : nullptr;
            return node && node->IsLeafNode() && ImGui::DockNodeGetRootNode(node)->ID == m_DockSpace;
        };
        if (inLayout(m_BottomNode))
            return m_BottomNode;
        // The layout came from imgui.ini or was rearranged: a new bottom area under the centre.
        ImGuiDockNode* central = ImGui::DockBuilderGetCentralNode(m_DockSpace);
        if (!central)
            return 0;
        ImGuiID bottom = 0;
        ImGui::DockBuilderSplitNode(central->ID, ImGuiDir_Down, m_BottomShare > 0.0f ? m_BottomShare : 0.4f, &bottom, nullptr);
        m_BottomNode = bottom;
        return bottom;
    }

    void PanelManager::DockPending()
    {
        if (m_PendingDocks.empty() || !m_DockSpace)
            return;
        for (const auto& id : m_PendingDocks)
        {
            const Panel* panel = Find(id);
            if (!panel)
                continue;
            const std::string name     = WindowName(*panel);
            ImGuiID           previous = 0;
            if (const ImGuiWindow* window = ImGui::FindWindowByName(name.c_str()))
                previous = window->DockId;
            else if (const ImGuiWindowSettings* settings = ImGui::FindWindowSettingsByID(ImHashStr(name.c_str())))
                previous = settings->DockId;
            ImGuiDockNode* node   = previous ? ImGui::DockBuilderGetNode(previous) : nullptr;
            const bool     kept   = node && node->IsLeafNode() && ImGui::DockNodeGetRootNode(node)->ID == m_DockSpace;
            const ImGuiID  target = kept ? previous : BottomArea();
            if (target)
                ImGui::DockBuilderDockWindow(name.c_str(), target);
        }
        m_PendingDocks.clear();
        ImGui::DockBuilderFinish(m_DockSpace);
    }

    void PanelManager::DockInLayout(const std::string& id)
    {
        auto* panel = Find(id);
        if (!panel || panel->Spec.DrawerOnly)
            return;
        if (std::find(m_PendingDocks.begin(), m_PendingDocks.end(), id) == m_PendingDocks.end())
            m_PendingDocks.push_back(id);
        panel->Open         = true;
        panel->FocusRequest = true;
        if (m_Drawer == id)
            CloseDrawer();
        // From its sidebar: back where it was in the layout.
        if (IsInSidebar(id))
        {
            m_PendingDocks.erase(std::remove(m_PendingDocks.begin(), m_PendingDocks.end(), id), m_PendingDocks.end());
            RestoreFromSidebar(id);
        }
    }

    void PanelManager::Draw(ImGuiID hiddenLayout, const std::vector<std::string>& hiddenPanels)
    {
        // Before any docked window begins: panels dragged past their minimum hide, the others may show
        // only their tab bar (not while the layout is hidden: its grey lines would show over the other tab).
        if (!hiddenLayout)
            m_Collapse.Update();
        // Tabs follow registration order (the first registered panel of an area is the leftmost tab); right after
        // the default layout is built, the first registered panel of each area is the selected tab.
        const bool selectDefaults = std::exchange(m_SelectDefaultTabs, false);
        std::vector<PanelDock> selectedAreas;
        for (auto& panel : m_Panels)
        {
            if (selectDefaults && panel.Open && !panel.Spec.DrawerOnly && panel.Spec.Dock != PanelDock::Floating &&
                !IsInSidebar(panel.Spec.ID) &&
                std::find(selectedAreas.begin(), selectedAreas.end(), panel.Spec.Dock) == selectedAreas.end())
            {
                selectedAreas.push_back(panel.Spec.Dock);
                panel.FocusRequest = m_FocusOnAppearing;
            }
            // A hidden panel stays open, but its window is not submitted; opening or focusing it (a focus
            // request) brings its node back at the minimum width.
            if (!panel.Open || panel.Spec.DrawerOnly || (panel.Spec.Available && !panel.Spec.Available()))
                continue;
            // In the layout of a major tab that is not shown: left alone until it shows again.
            if (hiddenLayout && IsDockedIn(WindowName(panel), hiddenLayout))
                continue;
            // Kept with that layout wherever it is (floating too).
            if (std::find(hiddenPanels.begin(), hiddenPanels.end(), panel.Spec.ID) != hiddenPanels.end())
                continue;
            // In a sidebar: drawn there (DrawSidebar), its window not submitted, so its node closes.
            if (IsInSidebar(panel.Spec.ID))
            {
                panel.FocusRequest = false;
                panel.Reopened     = false;
                continue;
            }
            if (panel.FocusRequest)
                m_Collapse.Reveal(WindowName(panel).c_str());
            else if (m_Collapse.IsWindowHidden(WindowName(panel).c_str()))
                continue;
            if (panel.FocusRequest)
            {
                ImGui::SetNextWindowFocus();
                panel.FocusRequest = false;
            }
            // A panel never docked opens floating: a window half the main window's size, centred on the main viewport (Floating panels on
            // their first use, any panel opened without a dock node to return to).
            const bool reopened = std::exchange(panel.Reopened, false);
            const bool place    = reopened && !HasDockLocation(WindowName(panel));
            if (panel.Spec.Dock == PanelDock::Floating || place)
            {
                const ImGuiCond      when = place ? ImGuiCond_Always : ImGuiCond_FirstUseEver;
                const ImGuiViewport* main = HostViewport();
                if (place)
                    ImGui::SetNextWindowDockID(0, ImGuiCond_Always);
                ImGui::SetNextWindowSize({main->WorkSize.x * 0.5f, main->WorkSize.y * 0.5f}, when);
                ImGui::SetNextWindowPos({main->WorkPos.x + main->WorkSize.x * 0.5f, main->WorkPos.y + main->WorkSize.y * 0.5f},
                                        when, {0.5f, 0.5f});
            }
            if (panel.Spec.NoPadding)
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            bool       open    = true;
            SetNextPanelClass();
            // A panel takes the focus when asked (a focus request), never by appearing: a layout shown (built, or shown
            // again with its major tab) would give it to the last panel drawn, and a node's tab bar follows the focus.
            const bool visible = FloatingWindows::BeginWindow(WindowName(panel).c_str(), panel.Spec.Closable ? &open : nullptr,
                                                              panel.Spec.Flags | ImGuiWindowFlags_NoFocusOnAppearing);
            if (panel.Spec.NoPadding)
                ImGui::PopStyleVar();
            // Right-click on a panel's tab (the last item after Begin): Dock to Sidebar, enabled in the main window's
            // layout, greyed out in a floating window (it has no sidebars) and while the panel shows as its drawer.
            bool               toSidebar = false;
            const ImGuiWindow* current   = ImGui::GetCurrentWindowRead(); // Not GetCurrentWindow: it hides the tab from IsItemHovered.
            const bool         tabbed    = current->DockIsActive && current->DockNode;
            if (tabbed && ImGui::BeginPopupContextItem("##PanelTabMenu"))
            {
                Widgets::PushMenuStyle();
                toSidebar = Widgets::IconMenuItem(ICON_FA_BARS, "Dock to Sidebar", nullptr, false, CanDockToSidebar(panel.Spec.ID));
                Widgets::PopMenuStyle();
                ImGui::EndPopup();
            }
            if (visible)
                DrawContents(panel);
            ImGui::End();
            if (!open)
                Close(panel.Spec.ID);
            else if (toSidebar)
                DockToSidebar(panel.Spec.ID);
        }
    }

    void PanelManager::DrawContents(Panel& panel)
    {
        if (!panel.Draw)
            return;
        if (panel.Error.Message().empty())
        {
            const ImGuiRecovery recovery;
            if (!panel.Error.Try("Panel " + panel.Spec.Title, panel.Draw))
                recovery.Recover();
        }
        if (!panel.Error.Message().empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().Danger);
            ImGui::TextWrapped("%s", panel.Error.Message().c_str());
            ImGui::PopStyleColor();
            if (ImGui::Button("Retry"))
                Retry(panel.Spec.ID);
        }
    }

    // ------------------------------------------------------------------ drawers

    void PanelManager::RegisterDrawer(const std::string& id, ImGuiKeyChord shortcut)
    {
        if (!Find(id) || std::find(m_Drawers.begin(), m_Drawers.end(), id) != m_Drawers.end())
            return;
        m_Drawers.push_back(id);
        if (shortcut)
            m_DrawerShortcuts[id] = shortcut;
    }

    void PanelManager::ShowDrawer(const std::string& id)
    {
        if (m_Drawer != id)
            ToggleDrawer(id);
    }

    void PanelManager::HandleDrawerShortcuts()
    {
        for (const auto& id : m_Drawers)
            if (const auto shortcut = m_DrawerShortcuts.find(id);
                shortcut != m_DrawerShortcuts.end() && ImGui::IsKeyChordPressed(shortcut->second))
                ToggleDrawer(id);
    }

    float PanelManager::StatusBarHeight() { return EditorTheme::Px(32.0f); }

    void PanelManager::DrawStatusBar(bool* toolsStopped, const char* worker)
    {
        using EditorTheme::Px;
        m_StatusBarHovered.clear();
        ImGuiWindow* host = ImGui::GetCurrentWindow();
        m_LayoutTop       = (host->Flags & ImGuiWindowFlags_MenuBar) ? host->MenuBarRect().Max.y : host->Pos.y;
        m_StatusBarTop    = host->Pos.y + host->Size.y - StatusBarHeight();
        // The dock space already reserves the bar. Its screen-fixed buttons must
        // leave the host's layout cursor and scrollable content bounds unchanged.
        const ImVec2 cursor = host->DC.CursorPos;
        const ImVec2 bounds = host->DC.CursorMaxPos;
        ImGui::SetCursorScreenPos(
            {host->Pos.x + Px(6.0f), m_StatusBarTop + (StatusBarHeight() - Px(26.0f)) * 0.5f});
        for (const auto& id : m_Drawers)
        {
            const Panel* panel = Find(id);
            if (!panel)
                continue;
            ImGui::PushID(id.c_str());
            if (Widgets::TextButton(panel->Spec.Icon, panel->Spec.Title.c_str(), nullptr, m_Drawer == id))
                ToggleDrawer(id);
            if (ImGui::IsItemHovered())
                m_StatusBarHovered = id;
            ImGui::PopID();
            ImGui::SameLine(0.0f, Px(2.0f));
        }
        if (toolsStopped)
        {
            if (Widgets::TextButton("", *toolsStopped ? "AI: stopped" : worker, nullptr, IsOpen("AIActivity")))
                Open("AIActivity");
            ImGui::SameLine(0.0f, Px(2.0f));
            if (Widgets::TextButton(*toolsStopped ? "" : ICON_FA_STOP, *toolsStopped ? "Resume" : "", nullptr, *toolsStopped))
                *toolsStopped = !*toolsStopped;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(*toolsStopped ? "Resume AI tools" : "Stop AI tools");
            ImGui::SameLine(0.0f, Px(2.0f));
        }
        if (!ScriptStatus.empty() && Widgets::TextButton(ICON_FA_GEAR, ScriptStatus.c_str(), nullptr, false))
            ShowDrawer(ScriptConsole);
        if (Autosaved)
        {
            if (!ScriptStatus.empty())
                ImGui::SameLine();
            ImGui::TextDisabled("Autosaved");
        }
        ImGui::NewLine();
        host->DC.CursorPos    = cursor;
        host->DC.CursorMaxPos = bounds;
    }

    void PanelManager::ToggleDrawer(const std::string& id)
    {
        if (m_Drawer == id)
        {
            CloseDrawer();
            return;
        }
        if (!Find(id))
            return;
        m_Drawer            = id; // Replaces the open drawer: one at a time.
        m_DrawerSlide       = {};
        m_DrawerSlide.Focus = true;
    }

    void PanelManager::CloseDrawer()
    {
        m_Drawer.clear();
        m_DrawerSlide = {};
    }

    float PanelManager::DrawerHeight(const std::string& id) const
    {
        if (const auto dragged = m_DrawerHeights.find(id); dragged != m_DrawerHeights.end())
            return dragged->second;
        if (m_Preferences)
        {
            const auto& saved = m_Preferences->Get().DrawerHeights;
            if (const auto height = saved.find(id); height != saved.end())
                return EditorTheme::Px(height->second);
        }
        // A third of the layout until the user drags the edge.
        const float layout = m_LayoutRect.GetHeight() > 0.0f ? m_LayoutRect.GetHeight() : m_StatusBarTop - m_LayoutTop;
        return layout > 0.0f ? layout / 3.0f : EditorTheme::Px(320.0f);
    }

    ImGuiWindow* PanelManager::DrawerWindow() const
    {
        if (m_Drawer.empty())
            return nullptr;
        ImGuiWindow* window = ImGui::FindWindowByName(DrawerWindowName(m_Drawer).c_str());
        return window && window->Active ? window : nullptr;
    }

    PanelManager::SlideResult PanelManager::DrawSlideOut(const std::string& name, SlideEdge edge, const ImRect& area,
                                                         float size, float lowest, SlideState& state, Panel& panel,
                                                         bool exempt, const std::function<void(ImGuiWindow*)>& header)
    {
        using EditorTheme::Px;
        ImGuiContext&        g    = *GImGui;
        const ImGuiIO&       io   = ImGui::GetIO();
        const ImGuiViewport* main = HostViewport(); // Over the layout's own window.
        const bool           side = edge != SlideEdge::Bottom;
        const float          span = side ? area.GetWidth() : area.GetHeight();
        const float margin  = Px(6.0f);
        const float highest = std::max(lowest, span - margin);
        size                = std::clamp(size, std::min(lowest, highest), highest);
        // Slides out of its edge over the layout (the dock nodes below keep their sizes).
        state.Reveal       = std::min(1.0f, state.Reveal + io.DeltaTime / DrawerSlideSeconds);
        const float eased  = 1.0f - (1.0f - state.Reveal) * (1.0f - state.Reveal) * (1.0f - state.Reveal);
        const float shown  = std::max(1.0f, std::floor(size * eased));
        switch (edge)
        {
            case SlideEdge::Bottom:
                ImGui::SetNextWindowPos({area.Min.x, area.Max.y - shown});
                ImGui::SetNextWindowSize({area.GetWidth(), shown});
                break;
            case SlideEdge::Left:
                ImGui::SetNextWindowPos(area.Min);
                ImGui::SetNextWindowSize({shown, area.GetHeight()});
                break;
            case SlideEdge::Right:
                ImGui::SetNextWindowPos({area.Max.x - shown, area.Min.y});
                ImGui::SetNextWindowSize({shown, area.GetHeight()});
                break;
        }
        ImGui::SetNextWindowViewport(main->ID);
        if (state.Focus)
        {
            ImGui::SetNextWindowFocus();
            state.Focus = false;
        }
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0.0f, 0.0f});
        ImGui::PushStyleColor(ImGuiCol_WindowBg, EditorTheme::Colors().Panel);
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                       ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoScrollWithMouse;
        ImGui::Begin(name.c_str(), nullptr, flags);
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        ImGuiWindow* window = ImGui::GetCurrentWindow();
        const float  width  = window->Size.x;
        const float  grip   = Px(6.0f);

        // The inner edge sets the depth.
        SlideResult result;
        result.Size = size;
        ImVec2 gripMin = window->Pos, gripSize {width, grip};
        if (edge == SlideEdge::Left)
            gripMin = {window->Pos.x + width - grip, window->Pos.y};
        if (side)
            gripSize = {grip, window->Size.y};
        ImGui::SetCursorScreenPos(gripMin);
        ImGui::InvisibleButton("##Height", gripSize);
        const float edgeAt = edge == SlideEdge::Bottom ? window->Pos.y : edge == SlideEdge::Left ? window->Pos.x + width : window->Pos.x;
        const float mouse  = side ? io.MousePos.x : io.MousePos.y;
        const bool  resizing = ImGui::IsItemHovered() || ImGui::IsItemActive();
        if (resizing)
            ImGui::SetMouseCursor(side ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);

        // Stay in the slide-out's draw order, behind its children and any popups.
        auto*        draw      = window->DrawList;
        const ImRect box       = window->Rect();
        const ImU32  shadow    = ImGui::GetColorU32(EditorTheme::Colors().DrawerShadow);
        const ImU32  clear     = shadow & ~IM_COL32_A_MASK;
        const ImU32  line      = ImGui::GetColorU32(ImGuiCol_Separator);
        const ImU32  color     = resizing ? ImGui::GetColorU32(EditorTheme::Colors().Accent) : line;
        const float  depth     = std::round(Px(12));
        const float  border    = std::round(Px(1));
        const float  thickness = resizing ? std::round(Px(2)) : border;
        draw->PushClipRect(main->WorkPos, {main->WorkPos.x + main->WorkSize.x, area.Max.y}, false);
        if (!side)
        {
            draw->AddRectFilledMultiColor(
                {box.Min.x, box.Min.y - depth}, {box.Max.x, box.Min.y}, clear, clear, shadow, shadow);
            draw->AddRectFilled(box.Min, {box.Max.x, box.Min.y + thickness}, color);
        }
        const auto vertical = [&](bool left) {
            const float x      = left ? box.Min.x : box.Max.x;
            const float top    = box.Min.y + (side ? 0 : thickness);
            const float weight = side ? thickness : border;
            draw->AddRectFilledMultiColor({left ? x - depth : x, box.Min.y},
                                          {left ? x : x + depth, box.Max.y},
                                          left ? clear : shadow,
                                          left ? shadow : clear,
                                          left ? shadow : clear,
                                          left ? clear : shadow);
            draw->AddRectFilled({left ? x : x - weight, top}, {left ? x + weight : x, box.Max.y}, side ? color : line);
        };
        if (edge != SlideEdge::Left)
            vertical(true);
        if (edge != SlideEdge::Right)
            vertical(false);
        draw->PopClipRect();
        if (ImGui::IsItemActivated())
            state.Grab = mouse - edgeAt;
        if (ImGui::IsItemActive() && state.Reveal >= 1.0f)
        {
            const float at = mouse - state.Grab;
            const float dragged = edge == SlideEdge::Bottom ? area.Max.y - at : edge == SlideEdge::Left ? at - area.Min.x : area.Max.x - at;
            result.Size    = std::clamp(dragged, lowest, highest);
            result.Resized = true;
        }
        result.ResizeEnded = ImGui::IsItemDeactivated();

        // Header: the panel's name and the caller's buttons.
        const float row = Px(26.0f), pad = Px(8.0f);
        ImGui::SetCursorScreenPos({window->Pos.x + pad + Px(4.0f), window->Pos.y + Px(6.0f) + (row - ImGui::GetFontSize()) * 0.5f});
        ImGui::TextUnformatted(panel.Spec.Icon);
        ImGui::SameLine(0.0f, Px(6.0f));
        ImGui::TextUnformatted(panel.Spec.Title.c_str());
        header(window);

        // The panel itself, as in its docked window (clear of a side grip, which stays reachable).
        const float bodyLeft  = window->Pos.x + (side ? (edge == SlideEdge::Right ? grip : 0.0f) : border);
        const float bodyWidth = std::max(1.0f, width - (side ? grip : 2 * border));
        ImGui::SetCursorScreenPos({bodyLeft, window->Pos.y + Px(6.0f) + row + Px(4.0f)});
        const ImGuiWindowFlags bodyFlags = panel.Spec.Flags & (ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        if (ImGui::BeginChild("##Body", {bodyWidth, 0.0f}, panel.Spec.NoPadding ? ImGuiChildFlags_None : ImGuiChildFlags_AlwaysUseWindowPadding, bodyFlags))
            DrawContents(panel);
        ImGui::EndChild();

        // A click anywhere outside it (and the popups it opened) closes it; the button that toggles it does so
        // itself.
        const bool clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
                             ImGui::IsMouseClicked(ImGuiMouseButton_Middle);
        if (clicked && !exempt && !(g.HoveredWindow && ImGui::IsWindowChildOf(g.HoveredWindow, window, true, false)))
            result.Close = true;
        // An item dragged out of it closes it as it leaves, so the drop target shows.
        if (ImGui::IsDragDropActive())
        {
            if (g.DragDropSourceFrameCount == g.FrameCount && g.ActiveIdWindow && g.ActiveIdWindow->RootWindow == window)
                state.Dragged = true;
            if (state.Dragged && !window->Rect().Contains(io.MousePos))
                result.Close = true;
        }
        else
            state.Dragged = false;
        ImGui::End();
        return result;
    }

    void PanelManager::DrawDrawer()
    {
        using EditorTheme::Px;
        Panel* panel = m_Drawer.empty() ? nullptr : Find(m_Drawer);
        if (!panel)
        {
            CloseDrawer();
            return;
        }
        const ImGuiViewport* main = HostViewport();
        // Over the layout, along its whole width (it follows the layout's gap).
        ImRect area = m_LayoutRect;
        if (area.GetWidth() <= 0.0f)
        {
            const float bottom = m_StatusBarTop > 0.0f ? m_StatusBarTop : main->WorkPos.y + main->WorkSize.y - StatusBarHeight();
            const float top    = m_LayoutTop > 0.0f ? m_LayoutTop : main->WorkPos.y;
            area = {main->WorkPos.x + Px(6.0f), top, main->WorkPos.x + main->WorkSize.x - Px(6.0f), bottom};
        }
        bool       dock   = false;
        const auto result = DrawSlideOut(DrawerWindowName(m_Drawer), SlideEdge::Bottom, area, DrawerHeight(m_Drawer),
                                         Px(DrawerHeightLowest), m_DrawerSlide, *panel, !m_StatusBarHovered.empty(),
                                         [&](ImGuiWindow* window) {
                                             if (panel->Spec.DrawerOnly)
                                                 return; // Another window's panel: it does not dock here.
                                             // Dock in Layout on the right.
                                             const float pad       = Px(8.0f);
                                             const char* dockLabel = "Dock in Layout";
                                             const float dockWidth =
                                                 ImGui::CalcTextSize((std::string(ICON_FA_TABLE_COLUMNS) + "  " + dockLabel).c_str()).x + Px(16.0f);
                                             ImGui::SetCursorScreenPos({window->Pos.x + window->Size.x - pad - dockWidth, window->Pos.y + Px(6.0f)});
                                             dock = Widgets::TextButton(ICON_FA_TABLE_COLUMNS, dockLabel, "Dock this panel in the layout and close the drawer");
                                         });
        // The top edge sets the height; written to the user's preferences when the drag ends.
        if (result.Resized)
            m_DrawerHeights[m_Drawer] = result.Size;
        if (result.ResizeEnded && m_Preferences)
        {
            auto preferences                     = m_Preferences->Get();
            preferences.DrawerHeights[m_Drawer] = DrawerHeight(m_Drawer) / EditorTheme::Scale();
            m_Preferences->Set(preferences);
            (void)m_Preferences->Flush(); // A failed write keeps the height for this session.
        }
        if (dock)
            DockInLayout(panel->Spec.ID);
        else if (result.Close)
            CloseDrawer();
    }

    // ------------------------------------------------------------------ sidebars

    float PanelManager::SidebarStripWidth() { return EditorTheme::Px(30.0f); }

    PanelManager::SidebarEntry* PanelManager::FindSidebar(const std::string& id)
    {
        for (auto& entry : m_Sidebar)
            if (entry.ID == id)
                return &entry;
        return nullptr;
    }

    const PanelManager::SidebarEntry* PanelManager::FindSidebar(const std::string& id) const
    {
        return const_cast<PanelManager*>(this)->FindSidebar(id);
    }

    bool PanelManager::IsInSidebar(const std::string& id) const { return FindSidebar(id) && Find(id); }

    bool PanelManager::CanDockToSidebar(const std::string& id) const
    {
        const Panel* panel = Find(id);
        // A drawer panel only while it is docked, not while it shows as its status-bar drawer.
        if (!panel || !panel->Open || panel->Spec.DrawerOnly || IsInSidebar(id) || !m_DockSpace || m_Drawer == id)
            return false;
        const ImGuiWindow* window = ImGui::FindWindowByName(WindowName(*panel).c_str());
        return window && window->DockIsActive && window->DockNode &&
               ImGui::DockNodeGetRootNode(window->DockNode)->ID == m_DockSpace;
    }

    void PanelManager::DockToSidebar(const std::string& id)
    {
        if (!CanDockToSidebar(id))
            return;
        const ImGuiWindow* window = ImGui::FindWindowByName(WindowName(*Find(id)).c_str());
        const ImRect       layout = ImGui::DockNodeGetRootNode(window->DockNode)->Rect();
        SidebarEntry       entry;
        entry.ID   = id;
        entry.Side = window->DockNode->Rect().GetCenter().x < layout.GetCenter().x ? SidebarSide::Left : SidebarSide::Right;
        // Its window keeps the node: not submitted, the node closes and stays to return to.
        entry.Node = window->DockId;
        m_Sidebar.push_back(entry);
        ImGui::MarkIniSettingsDirty();
    }

    void PanelManager::RestoreFromSidebar(const std::string& id)
    {
        const auto found = std::find_if(m_Sidebar.begin(), m_Sidebar.end(), [&](const SidebarEntry& entry) { return entry.ID == id; });
        if (found == m_Sidebar.end())
            return;
        m_PendingRestores.push_back({id, found->Side, found->Node});
        m_Sidebar.erase(found);
        if (m_SidebarOpen == id)
            m_SidebarOpen.clear();
        if (auto* panel = Find(id))
        {
            panel->Open         = true;
            panel->FocusRequest = true;
        }
        ImGui::MarkIniSettingsDirty();
    }

    void PanelManager::RestorePending()
    {
        if (m_PendingRestores.empty() || !m_DockSpace)
            return;
        for (const auto& restore : m_PendingRestores)
        {
            const Panel* panel = Find(restore.ID);
            if (!panel)
                continue;
            ImGuiDockNode* node = restore.Node ? ImGui::DockBuilderGetNode(restore.Node) : nullptr;
            ImGuiID        target = 0;
            if (node && node->IsLeafNode() && ImGui::DockNodeGetRootNode(node)->ID == m_DockSpace)
                target = node->ID;
            else
                ImGui::DockBuilderSplitNode(m_DockSpace,
                                            restore.Side == SidebarSide::Left ? ImGuiDir_Left : ImGuiDir_Right,
                                            SidebarRestoreShare,
                                            &target,
                                            nullptr);
            if (target)
                ImGui::DockBuilderDockWindow(WindowName(*panel).c_str(), target);
        }
        m_PendingRestores.clear();
        ImGui::DockBuilderFinish(m_DockSpace);
    }

    std::vector<std::string> PanelManager::SidebarTabs(SidebarSide side) const
    {
        std::vector<std::string> tabs;
        for (const auto& entry : m_Sidebar)
            if (entry.Side == side && IsOpen(entry.ID))
                tabs.push_back(entry.ID);
        return tabs;
    }

    PanelManager::SidebarSide PanelManager::SidebarSideOf(const std::string& id) const
    {
        const SidebarEntry* entry = FindSidebar(id);
        return entry ? entry->Side : SidebarSide::Left;
    }

    std::string PanelManager::ShownSidebarPanel() const
    {
        if (!m_SidebarOpen.empty() && IsInSidebar(m_SidebarOpen) && IsOpen(m_SidebarOpen))
            return m_SidebarOpen;
        for (const auto& entry : m_Sidebar)
            if (entry.Pinned && IsOpen(entry.ID) && Find(entry.ID))
                return entry.ID;
        return {};
    }

    void PanelManager::ToggleSidebarPanel(const std::string& id)
    {
        if (!IsInSidebar(id))
            return;
        if (ShownSidebarPanel() == id)
        {
            if (!IsSidebarPinned(id))
                m_SidebarOpen.clear(); // Slides back (a pinned panel stays).
            return;
        }
        // While another panel is pinned the pin moves to this one (one pinned panel; the other goes back to its
        // tab), as in Unreal.
        const bool pinnedOther = std::any_of(m_Sidebar.begin(), m_Sidebar.end(), [&](const SidebarEntry& entry) {
            return entry.Pinned && entry.ID != id && IsOpen(entry.ID);
        });
        if (pinnedOther)
        {
            SetSidebarPinned(id, true);
            m_SidebarOpen.clear();
            return;
        }
        m_SidebarOpen = IsSidebarPinned(id) ? std::string() : id;
    }

    void PanelManager::SetSidebarPinned(const std::string& id, bool pinned)
    {
        SidebarEntry* entry = FindSidebar(id);
        if (!entry)
            return;
        const bool shown = ShownSidebarPanel() == id;
        if (pinned)
            for (auto& other : m_Sidebar)
                other.Pinned = false; // One pinned panel at a time.
        entry->Pinned = pinned;
        if (pinned && m_SidebarOpen == id)
            m_SidebarOpen.clear();
        else if (!pinned && shown)
            m_SidebarOpen = id; // Stays out until a click outside.
        ImGui::MarkIniSettingsDirty();
    }

    bool PanelManager::IsSidebarPinned(const std::string& id) const
    {
        const SidebarEntry* entry = FindSidebar(id);
        return entry && entry->Pinned;
    }

    float PanelManager::SidebarWidth(const std::string& id) const
    {
        if (const SidebarEntry* entry = FindSidebar(id); entry && entry->Width > 0.0f)
            return EditorTheme::Px(entry->Width);
        // A quarter of the layout until the user drags the edge.
        return m_LayoutRect.GetWidth() > 0.0f ? std::max(EditorTheme::Px(SidebarWidthLowest), m_LayoutRect.GetWidth() * 0.25f) :
                                                EditorTheme::Px(320.0f);
    }

    ImGuiWindow* PanelManager::SidebarWindow() const
    {
        const std::string shown = ShownSidebarPanel();
        if (shown.empty())
            return nullptr;
        ImGuiWindow* window = ImGui::FindWindowByName(SidebarWindowName(shown).c_str());
        return window && window->Active ? window : nullptr;
    }

    ImRect PanelManager::SidebarTabRect(const std::string& id) const
    {
        const auto found = m_SidebarTabRects.find(id);
        return found != m_SidebarTabRects.end() ? found->second : ImRect {};
    }

    void PanelManager::DrawSidebarStrip(const std::vector<std::string>& tabs, const ImRect& strip)
    {
        using EditorTheme::Px;
        ImDrawList*       draw    = ImGui::GetWindowDrawList();
        const std::string shown   = ShownSidebarPanel();
        const float       pad     = Px(12.0f);
        float             y       = strip.Min.y;
        std::string       restore, close;
        for (const auto& id : tabs)
        {
            const Panel* panel = Find(id);
            if (!panel)
                continue;
            // The panel's name turned to read top to bottom, as Unreal's sidebar tabs.
            const char*  title = panel->Spec.Title.c_str();
            const ImRect tab {strip.Min.x, y, strip.Max.x, y + ImGui::CalcTextSize(title).x + pad * 2.0f};
            m_SidebarTabRects[id] = tab;
            ImGui::PushID(id.c_str());
            ImGui::SetCursorScreenPos(tab.Min);
            ImGui::InvisibleButton("##SidebarTab", tab.GetSize(), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
            const bool hovered = ImGui::IsItemHovered();
            if (hovered)
                m_SidebarHovered = id;
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
                ToggleSidebarPanel(id);
            const bool active = ShownSidebarPanel() == id;
            draw->AddRectFilled(tab.Min, tab.Max,
                                // An idle tab: a light fill over the background, so it reads as a button.
                                active    ? ImGui::GetColorU32(ImGuiCol_TabSelected) :
                                hovered   ? ImGui::GetColorU32(ImGuiCol_TabHovered) :
                                            ImGui::GetColorU32(ImGuiCol_TabHovered, 0.5f),
                                ImGui::GetStyle().TabRounding);
            if (active) // The selected tab's line, on the side facing the layout.
            {
                const bool  left = strip.Min.x < m_LayoutRect.GetCenter().x;
                const float x    = left ? tab.Max.x - Px(1.0f) : tab.Min.x + Px(1.0f);
                draw->AddLine({x, tab.Min.y}, {x, tab.Max.y}, ImGui::GetColorU32(ImGuiCol_TabSelectedOverline), Px(2.0f));
            }
            AddVerticalText(draw, tab.GetCenter(), ImGui::GetColorU32(active || hovered ? ImGuiCol_Text : ImGuiCol_TextDisabled), title);
            // The slid-out panel has no close button: its tab's menu closes it.
            if (ImGui::BeginPopupContextItem("##SidebarTabMenu"))
            {
                Widgets::PushMenuStyle();
                if (Widgets::IconMenuItem(ICON_FA_WINDOW_RESTORE, "Restore from Sidebar"))
                    restore = id;
                if (Widgets::IconMenuItem(ICON_FA_XMARK, "Close", nullptr, false, panel->Spec.Closable))
                    close = id;
                Widgets::PopMenuStyle();
                ImGui::EndPopup();
            }
            ImGui::PopID();
            y = tab.Max.y + Px(2.0f);
        }
        (void)shown;
        if (!restore.empty())
            RestoreFromSidebar(restore);
        if (!close.empty())
            Close(close);
    }

    void PanelManager::DrawSidebar()
    {
        using EditorTheme::Px;
        const std::string shown = ShownSidebarPanel();
        if (shown != m_SidebarShown)
        {
            // Another panel slides out: from its edge again, with the keyboard.
            m_SidebarSlide        = {};
            m_SidebarSlide.Focus  = !shown.empty();
            m_SidebarShown        = shown;
        }
        Panel*        panel = shown.empty() ? nullptr : Find(shown);
        SidebarEntry* entry = shown.empty() ? nullptr : FindSidebar(shown);
        if (!panel || !entry || m_LayoutRect.GetWidth() <= 0.0f)
            return;
        bool       restore = false, pin = false;
        const bool pinned  = entry->Pinned;
        const auto result  = DrawSlideOut(
            SidebarWindowName(shown), entry->Side == SidebarSide::Left ? SlideEdge::Left : SlideEdge::Right, m_LayoutRect,
            SidebarWidth(shown), Px(SidebarWidthLowest), m_SidebarSlide, *panel, !m_SidebarHovered.empty(),
            [&](ImGuiWindow* window) {
                // The pin on the right of the header; a right-click on the header restores it to the layout.
                const float  pad  = Px(8.0f);
                const float  side = ImGui::GetFrameHeight();
                const bool   left = entry->Side == SidebarSide::Left;
                const float  grip = Px(6.0f);
                const float  x    = window->Pos.x + window->Size.x - pad - side - (left ? grip : 0.0f);
                ImGui::SetCursorScreenPos({x, window->Pos.y + Px(6.0f) + (Px(26.0f) - side) * 0.5f});
                pin = Widgets::ToolButton("##Pin", ICON_FA_THUMBTACK, pinned ? "Unpin" : "Pin: keep it open over the layout", pinned);
                const ImRect band {window->Pos.x, window->Pos.y, window->Pos.x + window->Size.x, window->Pos.y + Px(6.0f) + Px(26.0f) + Px(4.0f)};
                if (ImGui::IsWindowHovered() && band.Contains(ImGui::GetIO().MousePos) && ImGui::IsMouseReleased(ImGuiMouseButton_Right))
                    ImGui::OpenPopup("##SidebarHeaderMenu");
                if (ImGui::BeginPopup("##SidebarHeaderMenu"))
                {
                    Widgets::PushMenuStyle();
                    restore = Widgets::IconMenuItem(ICON_FA_WINDOW_RESTORE, "Restore from Sidebar");
                    Widgets::PopMenuStyle();
                    ImGui::EndPopup();
                }
            });
        if (result.Resized)
            entry->Width = result.Size / EditorTheme::Scale();
        if (result.ResizeEnded)
            ImGui::MarkIniSettingsDirty();
        if (restore)
            RestoreFromSidebar(shown);
        else if (pin)
            SetSidebarPinned(shown, !pinned);
        else if (result.Close && !pinned)
            m_SidebarOpen.clear();
    }

    std::vector<std::string> PanelManager::WindowMenuPanels() const
    {
        std::vector<std::string> listed;
        for (const auto category : {PanelCategory::Scene, PanelCategory::Assets, PanelCategory::Debug})
            for (const auto& panel : m_Panels)
                if (panel.Spec.Category == category && !panel.Spec.DrawerOnly && !EditorMenus::OpenedFromMainMenus(panel.Spec.ID))
                    listed.push_back(panel.Spec.ID);
        return listed;
    }

    bool PanelManager::OwnsPanel(const ImGuiWindow* root) const
    {
        if (root == DrawerWindow() || root == SidebarWindow())
            return true;
        for (const auto& panel : m_Panels)
            if (auto* window = ImGui::FindWindowByName(WindowName(panel).c_str());
                window && window->WasActive && window->RootWindow == root)
                return true;
        return false;
    }

    ImGuiWindow* PanelManager::VisiblePanel(const std::string& name) const
    {
        for (const auto& panel : m_Panels)
            if (name == panel.Spec.ID || name == panel.Spec.Title)
            {
                auto window = ImGui::FindWindowByName(WindowName(panel).c_str());
                if (window && window->Active && !window->Hidden && !window->Collapsed)
                    return window;
            }
        return nullptr;
    }

    void PanelManager::DrawWindowMenu()
    {
        const std::pair<PanelCategory, const char*> categories[] = {
            {PanelCategory::Scene, "Scene"}, {PanelCategory::Assets, "Assets"}, {PanelCategory::Debug, "Debug"}};
        for (const auto& [category, name] : categories)
        {
            Widgets::MenuSection(name);
            for (auto& panel : m_Panels)
            {
                if (panel.Spec.Category != category || panel.Spec.DrawerOnly || (panel.Spec.Available && !panel.Spec.Available()) ||
                    EditorMenus::OpenedFromMainMenus(panel.Spec.ID))
                    continue;
                if (!Widgets::IconMenuItem(panel.Spec.Icon, panel.Spec.Title.c_str(), panel.Spec.Shortcut, panel.Open, panel.Spec.Closable))
                    continue;
                // A panel with a drawer opens docked (its previous dock area, else the bottom area); in a sidebar, there.
                if (!panel.Open && !IsInSidebar(panel.Spec.ID) &&
                    std::find(m_Drawers.begin(), m_Drawers.end(), panel.Spec.ID) != m_Drawers.end())
                    DockInLayout(panel.Spec.ID);
                else if (panel.Open && m_Collapse.IsWindowHidden(WindowName(panel).c_str()))
                    Open(panel.Spec.ID); // Hidden beside another panel: shown and focused, not closed.
                else
                    Toggle(panel.Spec.ID);
            }
        }
        ImGui::Separator();
        if (Widgets::IconMenuItem(ICON_FA_ROTATE_LEFT, "Reset Layout"))
            ResetLayout();
    }

    void PanelManager::InstallSettingsHandler()
    {
        // The main layout's sections are KansPanels, KansSidebars and KansDockHidden; a second layout's take its prefix.
        const std::string prefix = m_Prefix.empty() ? std::string("Kans") : m_Prefix;
        m_Collapse.InstallSettingsHandler((prefix + "DockHidden").c_str());
        // One line per sidebar panel, in tab order: side, pinned, width at scale 1, the dock node it left.
        m_SidebarSettings.Install(
            (prefix + "Sidebars").c_str(),
            [this](const char* id, const char* value) {
                char         side   = 'L';
                int          pinned = 0;
                float        width  = 0.0f;
                unsigned int node   = 0;
                if (std::sscanf(value, "%c,%d,%f,0x%X", &side, &pinned, &width, &node) < 3)
                    return;
                SidebarEntry entry;
                entry.ID     = id;
                entry.Side   = side == 'R' ? SidebarSide::Right : SidebarSide::Left;
                entry.Pinned = pinned != 0;
                entry.Width  = std::max(0.0f, width);
                entry.Node   = node;
                if (SidebarEntry* existing = FindSidebar(id))
                    *existing = entry;
                else
                    m_Sidebar.push_back(entry);
            },
            [this](ImGuiTextBuffer& buffer) {
                for (const auto& entry : m_Sidebar)
                    buffer.appendf("%s=%c,%d,%.1f,0x%08X\n",
                                   entry.ID.c_str(),
                                   entry.Side == SidebarSide::Right ? 'R' : 'L',
                                   entry.Pinned ? 1 : 0,
                                   entry.Width,
                                   entry.Node);
            });
        m_Settings.Install(
            (prefix + "Panels").c_str(),
            [this](const char* id, const char* value) {
                const bool open  = std::strcmp(value, "1") == 0;
                m_SavedOpen[id] = open;
                if (auto* panel = Find(id); panel && panel->Spec.Closable)
                    panel->Open = open;
            },
            [this](ImGuiTextBuffer& buffer) {
                for (const auto& panel : m_Panels)
                    buffer.appendf("%s=%d\n", panel.Spec.ID.c_str(), panel.Open ? 1 : 0);
            });
    }
} // namespace Kans
