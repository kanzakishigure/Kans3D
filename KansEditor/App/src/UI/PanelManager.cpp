#include "PanelManager.h"
#include "EditorMenus.h"
#include <imgui_internal.h>
#include <algorithm>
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
        // The default layout's bottom area takes this share of the centre.
        constexpr float BottomShare = 0.32f;

        std::string DrawerWindowName(const std::string& id) { return "##Drawer." + id; }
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
        if (auto* panel = Find(id))
        {
            panel->Reopened     = panel->Reopened || !panel->Open;
            panel->Open         = true;
            panel->FocusRequest = focus;
        }
    }

    void PanelManager::Close(const std::string& id)
    {
        if (auto* panel = Find(id); panel && panel->Spec.Closable)
            panel->Open = false;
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

    float PanelManager::LayoutGap() { return EditorTheme::Px(4.0f); }

    void PanelManager::DrawDockSpace(ImGuiID dockspace)
    {
        const float  gap   = LayoutGap();
        const ImVec2 from  = ImGui::GetCursorScreenPos();
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        // Below the menu band, above the status bar, between the window's edges: a gap on every side.
        m_LayoutRect = {from.x + gap, from.y + gap, from.x + avail.x - gap, from.y + avail.y - StatusBarHeight() - gap};
        const ImVec2 size {std::max(1.0f, m_LayoutRect.GetWidth()), std::max(1.0f, m_LayoutRect.GetHeight())};
        PrepareDockSpace(dockspace, size);
        ImGui::SetCursorScreenPos(m_LayoutRect.Min);
        ImGui::DockSpace(dockspace, size);
    }

    void PanelManager::PrepareDockSpace(ImGuiID dockspace, ImVec2 size)
    {
        m_DockSpace = dockspace;
        m_Floating.ApplyPending();
        DockCollapse::ApplyMinimumHeight();
        if (!ImGui::DockBuilderGetNode(dockspace) || m_ResetLayout)
        {
            m_ResetLayout = false;
            m_Collapse.Reset();
            ImGui::DockBuilderRemoveNode(dockspace);
            ImGui::DockBuilderAddNode(dockspace, ImGuiDockNodeFlags_DockSpace);
            ImGui::DockBuilderSetNodeSize(dockspace, size);
            ImGuiID center = dockspace, left = 0, right = 0, bottom = 0;
            ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.18f, &left, &center);
            ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.26f, &right, &center);
            ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, BottomShare, &bottom, &center);
            m_BottomNode = bottom;
            for (const auto& panel : m_Panels)
            {
                if (panel.Spec.Dock == PanelDock::Floating)
                    continue;
                const ImGuiID node = panel.Spec.Dock == PanelDock::Left   ? left :
                                     panel.Spec.Dock == PanelDock::Right  ? right :
                                     panel.Spec.Dock == PanelDock::Bottom ? bottom :
                                                                            center;
                ImGui::DockBuilderDockWindow(WindowName(panel).c_str(), node);
            }
            ImGui::DockBuilderFinish(dockspace);
            // Panels with a drawer are reached from the status bar: the default layout leaves them out
            // (their dock area is kept for Dock in Layout and the Window menu).
            for (const auto& id : m_Drawers)
                if (auto* panel = Find(id); panel && panel->Spec.Closable &&
                                            std::find(m_PendingDocks.begin(), m_PendingDocks.end(), id) == m_PendingDocks.end())
                    panel->Open = false;
        }
        m_DockDrop.ApplyPending();
        DockPending();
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
        ImGui::DockBuilderSplitNode(central->ID, ImGuiDir_Down, BottomShare, &bottom, nullptr);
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
        if (!panel)
            return;
        if (std::find(m_PendingDocks.begin(), m_PendingDocks.end(), id) == m_PendingDocks.end())
            m_PendingDocks.push_back(id);
        panel->Open         = true;
        panel->FocusRequest = true;
        if (m_Drawer == id)
            CloseDrawer();
    }

    void PanelManager::Draw()
    {
        // Before any docked window begins: panels dragged past their minimum hide, the others may show
        // only their tab bar.
        m_Collapse.Update();
        // A dock node shows the tab of the window that appears last, so draw in
        // reverse: the first registered panel of each area is the visible tab.
        for (auto it = m_Panels.rbegin(); it != m_Panels.rend(); ++it)
        {
            auto& panel = *it;
            // A hidden panel stays open, but its window is not submitted; opening or focusing it (a focus
            // request) brings its node back at the minimum width.
            if (!panel.Open)
                continue;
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
                const ImGuiViewport* main = ImGui::GetMainViewport();
                if (place)
                    ImGui::SetNextWindowDockID(0, ImGuiCond_Always);
                ImGui::SetNextWindowSize({main->WorkSize.x * 0.5f, main->WorkSize.y * 0.5f}, when);
                ImGui::SetNextWindowPos({main->WorkPos.x + main->WorkSize.x * 0.5f, main->WorkPos.y + main->WorkSize.y * 0.5f},
                                        when, {0.5f, 0.5f});
            }
            if (panel.Spec.NoPadding)
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            bool       open    = true;
            const bool visible = FloatingWindows::BeginWindow(
                WindowName(panel).c_str(), panel.Spec.Closable ? &open : nullptr, panel.Spec.Flags);
            if (panel.Spec.NoPadding)
                ImGui::PopStyleVar();
            if (visible)
                DrawContents(panel);
            ImGui::End();
            if (!open)
                panel.Open = false;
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

    void PanelManager::DrawStatusBar()
    {
        using EditorTheme::Px;
        m_StatusBarHovered.clear();
        ImGuiWindow* host = ImGui::GetCurrentWindow();
        m_LayoutTop       = (host->Flags & ImGuiWindowFlags_MenuBar) ? host->MenuBarRect().Max.y : host->Pos.y;
        m_StatusBarTop    = host->Pos.y + host->Size.y - StatusBarHeight();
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
        ImGui::NewLine();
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
        m_Drawer        = id; // Replaces the open drawer: one at a time.
        m_DrawerReveal  = 0.0f;
        m_DrawerFocus   = true;
        m_DrawerDragged = false;
    }

    void PanelManager::CloseDrawer()
    {
        m_Drawer.clear();
        m_DrawerReveal  = 0.0f;
        m_DrawerDragged = false;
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

    void PanelManager::DrawDrawer()
    {
        using EditorTheme::Px;
        Panel* panel = m_Drawer.empty() ? nullptr : Find(m_Drawer);
        if (!panel)
        {
            CloseDrawer();
            return;
        }
        ImGuiContext&        g    = *GImGui;
        const ImGuiIO&       io   = ImGui::GetIO();
        const ImGuiViewport* main = ImGui::GetMainViewport();
        // Over the layout, along its whole width (it follows the layout's gap).
        const bool  inset  = m_LayoutRect.GetWidth() > 0.0f;
        const float bottom = inset ? m_LayoutRect.Max.y :
                             m_StatusBarTop > 0.0f ? m_StatusBarTop : main->WorkPos.y + main->WorkSize.y - StatusBarHeight();
        const float top    = inset ? m_LayoutRect.Min.y : m_LayoutTop > 0.0f ? m_LayoutTop : main->WorkPos.y;
        const float left   = inset ? m_LayoutRect.Min.x : main->WorkPos.x + Px(6.0f);
        const float right  = inset ? m_LayoutRect.Max.x : main->WorkPos.x + main->WorkSize.x - Px(6.0f);
        const float margin  = Px(6.0f);
        const float highest = std::max(Px(DrawerHeightLowest), bottom - top - margin);
        const float height  = std::clamp(DrawerHeight(m_Drawer), std::min(Px(DrawerHeightLowest), highest), highest);
        // Slides up from the status bar, over the layout (the dock nodes below keep their sizes).
        m_DrawerReveal     = std::min(1.0f, m_DrawerReveal + io.DeltaTime / DrawerSlideSeconds);
        const float eased  = 1.0f - (1.0f - m_DrawerReveal) * (1.0f - m_DrawerReveal) * (1.0f - m_DrawerReveal);
        const float shown  = std::max(1.0f, std::floor(height * eased));
        ImGui::SetNextWindowPos({left, bottom - shown});
        ImGui::SetNextWindowSize({right - left, shown});
        ImGui::SetNextWindowViewport(main->ID);
        if (m_DrawerFocus)
        {
            ImGui::SetNextWindowFocus();
            m_DrawerFocus = false;
        }
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0.0f, 0.0f});
        ImGui::PushStyleColor(ImGuiCol_WindowBg, EditorTheme::Colors().Panel);
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                       ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoScrollWithMouse;
        ImGui::Begin(DrawerWindowName(m_Drawer).c_str(), nullptr, flags);
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        ImGuiWindow* window = ImGui::GetCurrentWindow();
        const float  width  = window->Size.x;

        // The top edge sets the height; written to the user's preferences when the drag ends.
        ImGui::SetCursorScreenPos(window->Pos);
        ImGui::InvisibleButton("##Height", {width, Px(6.0f)});
        if (ImGui::IsItemHovered() || ImGui::IsItemActive())
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
            window->DrawList->AddLine({window->Pos.x, window->Pos.y + 1.0f}, {window->Pos.x + width, window->Pos.y + 1.0f},
                                      ImGui::GetColorU32(EditorTheme::Colors().Accent), Px(2.0f));
        }
        if (ImGui::IsItemActivated())
            m_DrawerGrab = io.MousePos.y - window->Pos.y;
        if (ImGui::IsItemActive() && m_DrawerReveal >= 1.0f)
            m_DrawerHeights[m_Drawer] = std::clamp(bottom - (io.MousePos.y - m_DrawerGrab), Px(DrawerHeightLowest), highest);
        if (ImGui::IsItemDeactivated() && m_Preferences)
        {
            auto preferences                     = m_Preferences->Get();
            preferences.DrawerHeights[m_Drawer] = DrawerHeight(m_Drawer) / EditorTheme::Scale();
            m_Preferences->Set(preferences);
            (void)m_Preferences->Flush(); // A failed write keeps the height for this session.
        }

        // Header: the panel's name, and Dock in Layout on the right.
        const float row = Px(26.0f), pad = Px(8.0f);
        ImGui::SetCursorScreenPos({window->Pos.x + pad + Px(4.0f), window->Pos.y + Px(6.0f) + (row - ImGui::GetFontSize()) * 0.5f});
        ImGui::TextUnformatted(panel->Spec.Icon);
        ImGui::SameLine(0.0f, Px(6.0f));
        ImGui::TextUnformatted(panel->Spec.Title.c_str());
        const char* dockLabel = "Dock in Layout";
        const float dockWidth = ImGui::CalcTextSize((std::string(ICON_FA_TABLE_COLUMNS) + "  " + dockLabel).c_str()).x + Px(16.0f);
        ImGui::SetCursorScreenPos({window->Pos.x + width - pad - dockWidth, window->Pos.y + Px(6.0f)});
        bool dock = Widgets::TextButton(ICON_FA_TABLE_COLUMNS, dockLabel, "Dock this panel in the layout and close the drawer");

        // The panel itself, as in its docked window.
        ImGui::SetCursorScreenPos({window->Pos.x, window->Pos.y + Px(6.0f) + row + Px(4.0f)});
        const ImGuiWindowFlags bodyFlags = panel->Spec.Flags & (ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        if (ImGui::BeginChild("##Body", {0.0f, 0.0f}, panel->Spec.NoPadding ? ImGuiChildFlags_None : ImGuiChildFlags_AlwaysUseWindowPadding, bodyFlags))
            DrawContents(*panel);
        ImGui::EndChild();

        bool close = false;
        // A click anywhere outside the drawer (and the popups it opened) closes it; the status-bar
        // buttons toggle it themselves.
        const bool clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
                             ImGui::IsMouseClicked(ImGuiMouseButton_Middle);
        if (clicked && m_StatusBarHovered.empty() &&
            !(g.HoveredWindow && ImGui::IsWindowChildOf(g.HoveredWindow, window, true, false)))
            close = true;
        // An item dragged out of the drawer closes it as it leaves, so the drop target shows.
        if (ImGui::IsDragDropActive())
        {
            if (g.DragDropSourceFrameCount == g.FrameCount && g.ActiveIdWindow && g.ActiveIdWindow->RootWindow == window)
                m_DrawerDragged = true;
            if (m_DrawerDragged && !window->Rect().Contains(io.MousePos))
                close = true;
        }
        else
            m_DrawerDragged = false;
        ImGui::End();
        if (dock)
            DockInLayout(panel->Spec.ID);
        else if (close)
            CloseDrawer();
    }

    std::vector<std::string> PanelManager::WindowMenuPanels() const
    {
        std::vector<std::string> listed;
        for (const auto category : {PanelCategory::Scene, PanelCategory::Assets, PanelCategory::Debug})
            for (const auto& panel : m_Panels)
                if (panel.Spec.Category == category && !EditorMenus::OpenedFromMainMenus(panel.Spec.ID))
                    listed.push_back(panel.Spec.ID);
        return listed;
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
                if (panel.Spec.Category != category || EditorMenus::OpenedFromMainMenus(panel.Spec.ID))
                    continue;
                if (!Widgets::IconMenuItem(panel.Spec.Icon, panel.Spec.Title.c_str(), panel.Spec.Shortcut, panel.Open, panel.Spec.Closable))
                    continue;
                // A panel with a drawer opens docked (its previous dock area, else the bottom area).
                if (!panel.Open && std::find(m_Drawers.begin(), m_Drawers.end(), panel.Spec.ID) != m_Drawers.end())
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
        m_Collapse.InstallSettingsHandler();
        m_Settings.Install(
            "KansPanels",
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
