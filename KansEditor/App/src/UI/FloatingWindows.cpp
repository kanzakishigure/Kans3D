#include "FloatingWindows.h"
#include <algorithm>
#include <cstdio>
#include <string>
#include "Kans3D/Core/WindowGeometry.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/ImGui/PlatformWindowFrames.h"
#include "DockCollapse.h"

namespace Kans
{
    namespace
    {
        ImGuiID HookOwner() { return ImHashStr("Kans.FloatingWindows"); }

        // The frame padding that makes a tab bar (font plus twice the padding) as tall as the band.
        float BandPadding(float fontSize) { return std::max(0.0f, (Titlebar::BandHeight() - fontSize) * 0.5f); }

        ImVec2 SavedPadding {0.0f, 0.0f};

        // ImGui lays out floating windows' dock nodes (their tab bars) inside NewFrame: with the band's padding,
        // and without the node's own close button (the window has one, each tab another).
        void BeforeNewFrame(ImGuiContext* context, ImGuiContextHook*)
        {
            ImGuiContext& g = *context;
            SavedPadding    = g.Style.FramePadding;
            g.Style.FramePadding.y = BandPadding(g.FontSize > 0.0f ? g.FontSize : g.Style.FontSizeBase);
            for (int n = 0; n < g.DockContext.Nodes.Data.Size; ++n)
                if (auto* node = static_cast<ImGuiDockNode*>(g.DockContext.Nodes.Data[n].val_p))
                {
                    if (FloatingWindows::IsFloating(node))
                        node->LocalFlags |= ImGuiDockNodeFlags_NoCloseButton;
                    else
                        node->LocalFlags &= ~ImGuiDockNodeFlags_NoCloseButton;
                    node->UpdateMergedFlags();
                }
        }
        void AfterNewFrame(ImGuiContext* context, ImGuiContextHook*) { context->Style.FramePadding = SavedPadding; }

        std::string ButtonsWindowName(ImGuiID root)
        {
            char name[40];
            std::snprintf(name, sizeof(name), "##FloatingTitlebar.%08X", root);
            return name;
        }

        template <typename Visit>
        void ForEachLeaf(ImGuiDockNode* node, Visit visit)
        {
            if (!node)
                return;
            if (node->IsSplitNode())
            {
                ForEachLeaf(node->ChildNodes[0], visit);
                ForEachLeaf(node->ChildNodes[1], visit);
                return;
            }
            visit(node);
        }

        FloatingTitlebarLayout Offset(FloatingTitlebarLayout layout, float x, float y)
        {
            const auto move = [&](TitlebarRect& rect) {
                rect.MinX += x;
                rect.MaxX += x;
                rect.MinY += y;
                rect.MaxY += y;
            };
            move(layout.Band);
            move(layout.Buttons.Minimize);
            move(layout.Buttons.Maximize);
            move(layout.Buttons.Close);
            for (auto& tab : layout.Tabs)
                move(tab);
            return layout;
        }
    } // namespace

    void FloatingWindows::Configure(ImGuiIO& io)
    {
        io.ConfigViewportsNoAutoMerge = true;
        if (IsConfigured())
            return;
        ImGuiContextHook hook;
        hook.Owner    = HookOwner();
        hook.Type     = ImGuiContextHookType_NewFramePre;
        hook.Callback = BeforeNewFrame;
        ImGui::AddContextHook(GImGui, &hook);
        hook.Type     = ImGuiContextHookType_NewFramePost;
        hook.Callback = AfterNewFrame;
        ImGui::AddContextHook(GImGui, &hook);
    }

    bool FloatingWindows::IsConfigured()
    {
        if (!GImGui)
            return false;
        for (const ImGuiContextHook& hook : GImGui->Hooks)
            if (hook.Owner == HookOwner() && hook.Type == ImGuiContextHookType_NewFramePre)
                return true;
        return false;
    }

    bool FloatingWindows::IsFloating(const ImGuiDockNode* node)
    {
        if (!node)
            return false;
        while (node->ParentNode)
            node = node->ParentNode;
        return node->IsFloatingNode();
    }

    bool FloatingWindows::HasTitlebar(const ImGuiViewport* viewport)
    {
        const auto*  owner  = viewport ? static_cast<const ImGuiViewportP*>(viewport) : nullptr;
        ImGuiWindow* window = owner ? owner->Window : nullptr;
        return window && window->DockNodeAsHost && window->DockNodeAsHost->IsFloatingNode();
    }

    float FloatingWindows::TabBarHeight(const ImGuiDockNode* node)
    {
        return IsConfigured() && IsFloating(node) ? ImGui::GetFontSize() + 2.0f * BandPadding(ImGui::GetFontSize()) :
                                                    ImGui::GetFrameHeight();
    }

    bool FloatingWindows::BeginWindow(const char* name, bool* open, ImGuiWindowFlags flags)
    {
        bool floating = false;
        if (IsConfigured())
            if (const ImGuiWindow* window = ImGui::FindWindowByName(name))
                floating = IsFloating(window->DockNode ? window->DockNode : ImGui::DockBuilderGetNode(window->DockId));
        if (floating)
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {ImGui::GetStyle().FramePadding.x, BandPadding(ImGui::GetFontSize())});
        const bool visible = ImGui::Begin(name, open, flags);
        if (floating)
            ImGui::PopStyleVar();
        return visible;
    }

    void FloatingWindows::ApplyPending()
    {
        // Each panel's window closes as with the node's own close button: ImGui clears the open flag of every
        // closable window in the node as it begins.
        for (const ImGuiID id : m_PendingClose)
            ForEachLeaf(ImGui::DockBuilderGetNode(id), [](ImGuiDockNode* leaf) { leaf->WantCloseAll = true; });
        m_PendingClose.clear();
    }

    const FloatingTitlebarLayout* FloatingWindows::Layout(ImGuiID root) const
    {
        const auto found = m_Layouts.find(root);
        return found != m_Layouts.end() ? &found->second : nullptr;
    }

    ImGuiWindow* FloatingWindows::ButtonsWindow(ImGuiID root)
    {
        ImGuiWindow* window = ImGui::FindWindowByName(ButtonsWindowName(root).c_str());
        return window && window->Active ? window : nullptr;
    }

    void FloatingWindows::Update()
    {
        ImGuiContext& g = *GImGui;
        // A floating panel's platform window passes to the dock node hosting it after it was created.
        PlatformWindowFrames::Refresh();
        m_Layouts.clear();
        std::vector<ImGuiDockNode*> roots;
        for (int n = 0; n < g.DockContext.Nodes.Data.Size; ++n)
            if (auto* node = static_cast<ImGuiDockNode*>(g.DockContext.Nodes.Data[n].val_p))
                if (node->IsFloatingNode() && node->IsVisible && node->HostWindow && node->HostWindow->Active &&
                    !node->HostWindow->Hidden)
                    roots.push_back(node);
        const ImVec2 button = Titlebar::ButtonSize();
        for (ImGuiDockNode* root : roots)
        {
            ImGuiWindow* host   = root->HostWindow;
            const float  band   = TabBarHeight(root);
            const float  bottom = host->Pos.y + band;
            // The tabs standing in the band: those of the nodes along the window's top.
            std::vector<TitlebarRect> tabs;
            ForEachLeaf(root, [&](ImGuiDockNode* leaf) {
                if (!leaf->TabBar || leaf->IsHiddenTabBar() || leaf->IsNoTabBar() || leaf->TabBar->BarRect.Min.y >= bottom)
                    return;
                const ImGuiTabBar& bar = *leaf->TabBar;
                for (const ImGuiTabItem& tab : bar.Tabs)
                {
                    const float x = bar.BarRect.Min.x + tab.Offset;
                    tabs.push_back({x, bar.BarRect.Min.y, x + tab.Width, bar.BarRect.Max.y});
                }
            });
            const auto layout = LayoutFloatingTitlebar(
                {host->Pos.x, host->Pos.y, host->Pos.x + host->Size.x, host->Pos.y + host->Size.y}, band, button.x, button.y, std::move(tabs));
            m_Layouts[root->ID] = layout;
            if (host->ViewportOwned)
            {
                // The window procedure asks in client pixels, which start at the window's corner.
                PlatformWindowFrames::SetHitTest(host->Viewport,
                                                 [local = Offset(layout, -host->Pos.x, -host->Pos.y)](int x, int y) {
                                                     return FloatingTitlebarHit(local, float(x), float(y));
                                                 });
            }
            PlaceOnMonitor(root);
            DrawButtons(root, layout);
        }
    }

    void FloatingWindows::DrawButtons(ImGuiDockNode* root, const FloatingTitlebarLayout& layout)
    {
        ImGuiContext&   g        = *GImGui;
        ImGuiWindow*    host     = root->HostWindow;
        ImGuiViewportP* viewport = host->Viewport;
        const bool      owned    = host->ViewportOwned && viewport;
        const bool      native   = owned && PlatformWindowFrames::HasNativeFrame(viewport);
        const bool      maximized = owned && PlatformWindowFrames::IsMaximized(viewport);

        // Without the native frame a double click on the blank area maximizes here (Windows does it otherwise).
        if (owned && !native && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && g.HoveredWindow &&
            g.HoveredWindow->RootWindowDockTree == host &&
            FloatingTitlebarPartAt(layout, g.IO.MousePos.x, g.IO.MousePos.y) == TitlebarPart::Blank)
            PlatformWindowFrames::ToggleMaximize(viewport);

        const auto&  rects = layout.Buttons;
        const ImVec2 from {rects.Minimize.MinX, rects.Minimize.MinY};
        const ImVec2 to {rects.Close.MaxX, rects.Close.MaxY};
        ImGui::SetNextWindowPos(from);
        ImGui::SetNextWindowSize({to.x - from.x, to.y - from.y});
        if (viewport)
            ImGui::SetNextWindowViewport(viewport->ID);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0.0f, 0.0f});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, {1.0f, 1.0f});
        ImGui::Begin(ButtonsWindowName(root->ID).c_str(),
                     nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBackground |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoFocusOnAppearing |
                         ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollbar |
                         ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar(4);
        ImGuiWindow* window = ImGui::GetCurrentWindow();
        // The band's tone under the buttons, as in the main window's titlebar (a tab never shows through).
        window->DrawList->AddRectFilled(from, to, ImGui::GetColorU32(EditorTheme::Colors().App));
        m_Titlebar.Begin({layout.Band.MinX, layout.Band.MinY}, {layout.Band.MaxX, layout.Band.MaxY}, viewport ? viewport->Pos : ImVec2 {});
        const auto clicked = m_Titlebar.WindowButtons(
            maximized, native ? PlatformWindowFrames::GetButtonState(viewport) : TitlebarButtonState {}, native);
        m_Titlebar.End();
        ImGui::End();
        PlaceWindowAbove(window, host);

        switch (clicked)
        {
            case Titlebar::Button::Minimize:
                if (owned)
                    PlatformWindowFrames::Minimize(viewport);
                break;
            case Titlebar::Button::Maximize:
                if (owned)
                    PlatformWindowFrames::ToggleMaximize(viewport);
                break;
            case Titlebar::Button::Close: m_PendingClose.push_back(root->ID); break;
            default: break;
        }
    }

    void FloatingWindows::PlaceOnMonitor(ImGuiDockNode* root)
    {
        // Once per window and session: a window restored from imgui.ini onto a monitor that is gone comes back.
        if (!m_Placed.insert(root->ID).second)
            return;
        const auto& monitors = ImGui::GetPlatformIO().Monitors;
        if (!(ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) || monitors.empty())
            return;
        std::vector<MonitorWorkArea> areas;
        for (const ImGuiPlatformMonitor& monitor : monitors)
            areas.push_back({int(monitor.WorkPos.x), int(monitor.WorkPos.y), int(monitor.WorkSize.x), int(monitor.WorkSize.y)});
        WindowPlacement placement;
        placement.X      = int(root->Pos.x);
        placement.Y      = int(root->Pos.y);
        placement.Width  = int(root->Size.x);
        placement.Height = int(root->Size.y);
        const WindowPlacement placed = ClampWindowPlacement(placement, areas);
        if (placed.X != placement.X || placed.Y != placement.Y)
            ImGui::DockBuilderSetNodePos(root->ID, {float(placed.X), float(placed.Y)});
        if (placed.Width != placement.Width || placed.Height != placement.Height)
            ImGui::DockBuilderSetNodeSize(root->ID, {float(placed.Width), float(placed.Height)});
    }
} // namespace Kans
