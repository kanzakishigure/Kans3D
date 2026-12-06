#include "ProjectBrowserWindow.h"
#include <imgui_internal.h>
#include <algorithm>
#include <cfloat>
#include <optional>
#include <vector>
#include "Kans3D/Core/WindowGeometry.h"
#include "Kans3D/ImGui/PlatformWindowFrames.h"

namespace Kans
{
    ImVec2 ProjectBrowserWindow::FirstSize(ImVec2 workSize)
    {
        return {std::min(1000.0f, workSize.x - 80.0f), std::min(640.0f, workSize.y - 80.0f)};
    }

    // The sidebar, two template cards and the New Project form, and the titlebar's title and buttons.
    ImVec2 ProjectBrowserWindow::MinimumSize() { return {720.0f, 480.0f}; }

    bool ProjectBrowserWindow::OwnsViewport(const ImGuiViewport* viewport)
    {
        const auto*        owner  = viewport ? static_cast<const ImGuiViewportP*>(viewport) : nullptr;
        const ImGuiWindow* window = owner ? owner->Window : nullptr;
        return window && window->ID == ImHashStr(WindowName);
    }

    ProjectBrowser& ProjectBrowserWindow::Open(ProjectBrowser::Page page, const std::filesystem::path& templatesDir)
    {
        if (!m_Browser)
        {
            m_Browser   = std::make_unique<ProjectBrowser>(templatesDir);
            m_Appearing = true;
            m_Moving    = false;
            m_Viewport  = nullptr;
        }
        m_Browser->SetPage(page);
        m_Focus = true;
        return *m_Browser;
    }

    void ProjectBrowserWindow::Close()
    {
        m_Browser.reset();
        m_Viewport = nullptr;
        m_Moving   = false;
        m_Focus    = false;
    }

    void ProjectBrowserWindow::Draw(const Chooser& choose)
    {
        if (!m_Browser)
            return;
        // A platform window of its own without the OS's decoration: the Kans3D titlebar on top, the browser below.
        ImGuiWindowClass windowClass;
        windowClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge | ImGuiViewportFlags_NoDecoration;
        ImGui::SetNextWindowClass(&windowClass);
        const ImGuiViewport* main = ImGui::GetMainViewport();
        ImGui::SetNextWindowSize(FirstSize(main->WorkSize), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowPos(main->GetCenter(), ImGuiCond_FirstUseEver, {0.5f, 0.5f});
        ImGui::SetNextWindowSizeConstraints(MinimumSize(), {FLT_MAX, FLT_MAX});
        const ImGuiIO& io = ImGui::GetIO();
        if (m_Focus)
            ImGui::SetNextWindowFocus();
        if (m_Moving)
            ImGui::SetNextWindowPos({io.MousePos.x - m_Grab.x, io.MousePos.y - m_Grab.y});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        bool       open  = true;
        const bool shown = ImGui::Begin(WindowName,
                                        &open,
                                        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking |
                                            ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                                            ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar(3);
        std::optional<std::filesystem::path> chosen;
        if (shown)
        {
            if (m_Appearing)
            {
                PlaceOnMonitor();
                m_Appearing = false;
            }
            m_Viewport           = ImGui::GetWindowViewport();
            const bool owned     = m_Viewport && m_Viewport != ImGui::GetMainViewport();
            const bool native    = owned && PlatformWindowFrames::HasNativeFrame(m_Viewport);
            const bool maximized = owned && PlatformWindowFrames::IsMaximized(m_Viewport);
            // Opened again while open: the OS window comes to the front too.
            if (m_Focus && owned && m_Viewport->PlatformWindowCreated && ImGui::GetPlatformIO().Platform_SetWindowFocus)
                ImGui::GetPlatformIO().Platform_SetWindowFocus(m_Viewport);

            const ImVec2 corner  = ImGui::GetWindowPos();
            const auto   clicked = DrawWindowTitlebar(m_Titlebar,
                                                    "Projects",
                                                    maximized,
                                                    native ? PlatformWindowFrames::GetButtonState(m_Viewport) : TitlebarButtonState {},
                                                    Titlebar::BandHeight(),
                                                    m_Viewport,
                                                    native);
            if (owned)
                PlatformWindowFrames::SetHitTest(m_Viewport, [regions = m_Titlebar.Regions()](int x, int y) {
                    return regions.HitTest(float(x), float(y));
                });
            if (clicked == Titlebar::Button::Close)
                open = false;
            else if (clicked == Titlebar::Button::Minimize && owned)
                PlatformWindowFrames::Minimize(m_Viewport);
            else if (clicked == Titlebar::Button::Maximize && owned)
                PlatformWindowFrames::ToggleMaximize(m_Viewport);
            // The blank titlebar moves the window and a double click maximizes it (Windows does both natively).
            const ImVec2 local {io.MousePos.x - m_Viewport->Pos.x, io.MousePos.y - m_Viewport->Pos.y};
            const bool   onBlank = ImGui::IsWindowHovered() && m_Titlebar.Regions().HitTest(local.x, local.y) == TitlebarHit::Caption;
            if (onBlank && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && owned)
                PlatformWindowFrames::ToggleMaximize(m_Viewport);
            else if (onBlank && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !maximized)
            {
                m_Moving = true;
                m_Grab   = {io.MousePos.x - corner.x, io.MousePos.y - corner.y};
            }
            if (!io.MouseDown[ImGuiMouseButton_Left])
                m_Moving = false;

            chosen = m_Browser->Draw();
        }
        ImGui::End();
        m_Focus = false;
        if (!open || chosen)
            Close();
        if (chosen && choose)
            choose(*chosen);
    }

    void ProjectBrowserWindow::PlaceOnMonitor()
    {
        // A window restored from imgui.ini onto a monitor that is gone comes back.
        const auto& monitors = ImGui::GetPlatformIO().Monitors;
        if (!(ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) || monitors.empty())
            return;
        std::vector<MonitorWorkArea> areas;
        for (const ImGuiPlatformMonitor& monitor : monitors)
            areas.push_back({int(monitor.WorkPos.x), int(monitor.WorkPos.y), int(monitor.WorkSize.x), int(monitor.WorkSize.y)});
        const ImVec2    pos  = ImGui::GetWindowPos();
        const ImVec2    size = ImGui::GetWindowSize();
        WindowPlacement placement;
        placement.X                  = int(pos.x);
        placement.Y                  = int(pos.y);
        placement.Width              = int(size.x);
        placement.Height             = int(size.y);
        const WindowPlacement placed = ClampWindowPlacement(placement, areas);
        if (placed.X != placement.X || placed.Y != placement.Y)
            ImGui::SetWindowPos({float(placed.X), float(placed.Y)});
        if (placed.Width != placement.Width || placed.Height != placement.Height)
            ImGui::SetWindowSize({float(placed.Width), float(placed.Height)});
    }
} // namespace Kans
