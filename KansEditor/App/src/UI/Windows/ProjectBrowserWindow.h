#pragma once
#include <imgui.h>
#include <filesystem>
#include <functional>
#include <memory>
#include "Launcher/ProjectBrowser.h"
#include "Titlebar.h"

namespace Kans
{
    // The editor's project browser (File > New Project / Open Project) as in Unreal: a normal window in an OS window
    // of its own (an ImGui platform window that never merges into the editor's, never docks and takes no docked
    // panels) with the Kans3D titlebar, which leaves the editor usable while it is open. It first opens centred on
    // the main window; afterwards where it was left (imgui.ini), clamped onto a monitor.
    class ProjectBrowserWindow
    {
    public:
        static constexpr const char* WindowName = "Projects###KansProjectBrowser";
        // Gets the .kproj chosen in the browser (the window has closed by then).
        using Chooser = std::function<void(const std::filesystem::path& project)>;

        // The size it first opens at, within `workSize`, and the size it never goes below.
        static ImVec2 FirstSize(ImVec2 workSize);
        static ImVec2 MinimumSize();

        // Whether the viewport is the browser's OS window.
        static bool OwnsViewport(const ImGuiViewport* viewport);

        // Opens the window on `page`; when it is open already, switches its page and brings it to the front.
        // Returns the browser (to start the Open Project browse).
        ProjectBrowser& Open(ProjectBrowser::Page page, const std::filesystem::path& templatesDir);
        void            Close();
        bool            IsOpen() const { return m_Browser != nullptr; }
        // Draws the window (nothing while closed); a chosen project closes it and goes to `choose`.
        void Draw(const Chooser& choose);

        ProjectBrowser*      GetBrowser() const { return m_Browser.get(); }
        ImGuiViewport*       GetViewport() const { return m_Viewport; }
        const Titlebar&      GetTitlebar() const { return m_Titlebar; }

    private:
        void PlaceOnMonitor();

        std::unique_ptr<ProjectBrowser> m_Browser;
        ImGuiViewport*                  m_Viewport  = nullptr;
        bool                            m_Appearing = false, m_Focus = false;
        Titlebar                        m_Titlebar;
        bool                            m_Moving = false; // Dragged by the titlebar's blank area (without the native frame).
        ImVec2                          m_Grab {};
    };
} // namespace Kans
