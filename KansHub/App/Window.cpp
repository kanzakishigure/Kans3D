#include "Window.h"
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl2.h>
#include <cstdio>
#include "Pages.h"
#ifdef _WIN32
#include <windows.h>
#include "Tray.h"
#endif
#include <GL/gl.h>
#include <GLFW/glfw3.h>
#ifdef _WIN32
#include "Kans3D/Platform/Windows/Win32InputMethod.h"
#include "Kans3D/Platform/Windows/Win32WindowFrame.h"
#endif

namespace Kans::Hub
{
    int
    RunWindow(const fs::path& resources, const FrameObserver& observe, float displayScale, const WindowOptions& options)
    {
        if (!glfwInit())
            throw std::runtime_error("Cannot start the window system");
        struct Session
        {
            ~Session() { glfwTerminate(); }
        } session;
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        float scale = 1, sy = 1;
        auto  monitor = glfwGetPrimaryMonitor();
        glfwGetMonitorContentScale(monitor, &scale, &sy);
        if (displayScale > 0)
            scale = displayScale;
        int  x = 0, y = 0, w = 0, h = 0;
        auto workArea = [&] {
            glfwGetMonitorWorkarea(monitor, &x, &y, &w, &h);
            if (options.WorkWidth > 0)
                w = std::min(w, options.WorkWidth);
            if (options.WorkHeight > 0)
                h = std::min(h, options.WorkHeight);
        };
        workArea();
        int  width = std::min(int(1440 * scale), w), height = std::min(int(900 * scale), h);
        auto window = glfwCreateWindow(width, height, "Kans Hub", nullptr, nullptr);
        if (!window)
            throw std::runtime_error("Cannot create the Kans Hub window");
#ifdef _WIN32
        std::function<TitlebarHit(int, int)> hit = [&](int px, int py) {
            if (py >= Style::CaptionHeight * scale)
                return TitlebarHit::Client;
            const float right = (width - px) / scale;
            if (right <= Style::CaptionWidth)
                return TitlebarHit::Client;
            if (right <= 2 * Style::CaptionWidth)
                return TitlebarHit::Maximize;
            if (right <= 3 * Style::CaptionWidth)
                return TitlebarHit::Client;
            return TitlebarHit::Caption;
        };
        Win32WindowFrame frame(window, hit);
        frame.SetSize(width, height);
        frame.SetPosition(x + (w - width) / 2, y + (h - height) / 2);
#else
        glfwSetWindowPos(window, x + (w - width) / 2, y + (h - height) / 2);
#endif
        glfwMakeContextCurrent(window);
        glClearColor(0, 0, 0, 1);
        glfwSwapInterval(1);
        ImGui::CreateContext();
        auto& io       = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.ConfigInputTextCursorBlink = false;
        // The backend chains the GLFW callbacks. A timeout used to collect a
        // worker result is not itself a reason to render a frame.
        bool input = false;
        glfwSetWindowUserPointer(window, &input);
        auto invalidate = [](GLFWwindow* w) { *static_cast<bool*>(glfwGetWindowUserPointer(w)) = true; };
        glfwSetWindowRefreshCallback(window, invalidate);
        glfwSetWindowFocusCallback(window,
                                   [](GLFWwindow* w, int) { *static_cast<bool*>(glfwGetWindowUserPointer(w)) = true; });
        glfwSetKeyCallback(
            window, [](GLFWwindow* w, int, int, int, int) { *static_cast<bool*>(glfwGetWindowUserPointer(w)) = true; });
        glfwSetCharCallback(window,
                            [](GLFWwindow* w, unsigned) { *static_cast<bool*>(glfwGetWindowUserPointer(w)) = true; });
        glfwSetCursorPosCallback(
            window, [](GLFWwindow* w, double, double) { *static_cast<bool*>(glfwGetWindowUserPointer(w)) = true; });
        glfwSetMouseButtonCallback(
            window, [](GLFWwindow* w, int, int, int) { *static_cast<bool*>(glfwGetWindowUserPointer(w)) = true; });
        glfwSetScrollCallback(
            window, [](GLFWwindow* w, double, double) { *static_cast<bool*>(glfwGetWindowUserPointer(w)) = true; });
        glfwSetCursorEnterCallback(window,
                                   [](GLFWwindow* w, int) { *static_cast<bool*>(glfwGetWindowUserPointer(w)) = true; });
        ImGui_ImplGlfw_InitForOpenGL(window, true);
        ImGui_ImplOpenGL2_Init();
#ifdef _WIN32
        ImGui::GetPlatformIO().Platform_SetImeDataFn = nullptr;
#endif
        {
            Pages pages(window, resources, options.Home, options.PublicKey);
#ifdef _WIN32
            if (options.Installer)
                pages.BeginInstaller(*options.Installer);
            std::optional<Tray> tray;
#endif
            bool  first = true, compact = false;
            int   previousWidth = width, previousHeight = height, previousX = x, previousY = y;
            float lastScale  = 0;
            auto  setMinimum = [&] {
                const int minWidth = std::min(int(800 * scale), w), minHeight = std::min(int(540 * scale), h);
#ifdef _WIN32
                frame.SetMinimumSize({minWidth, minHeight});
#else
                glfwSetWindowSizeLimits(window, minWidth, minHeight, GLFW_DONT_CARE, GLFW_DONT_CARE);
#endif
                lastScale = scale;
            };
            bool hover = false, pressed = false;
            int  settle = 3;
            // Give ImGui a follow-up frame for queued press/release, navigation,
            // layout and popup positioning. Idle windows sleep in GLFW.
            while (!glfwWindowShouldClose(window))
            {
#ifdef _WIN32
                if (tray && tray->Hidden)
                {
                    if (pages.Busy() || pages.WatchingEditors() || pages.Picker.Pending())
                        glfwWaitEventsTimeout(0.1);
                    else
                        glfwWaitEvents();
                    tray->PollHidden();
                    settle = 3;
                }
                else
#endif
                if (options.Installer && pages.Current == Page::Installing)
                    glfwWaitEventsTimeout(0.04);
                else if ((!observe || options.WaitForEvents) && settle == 0 && !pages.Redraw)
                {
                    if (pages.Busy() || pages.WatchingEditors() || pages.Picker.Pending())
                    {
                        input = false;
                        glfwWaitEventsTimeout(0.08);
#ifdef _WIN32
                        const auto buttons = frame.GetButtonState();
                        input |= buttons.MaximizeHovered != hover || buttons.MaximizePressed != pressed;
                        input |= pages.Redraw || glfwWindowShouldClose(window);
#endif
                        if (!input && !pages.Picker.Pending() && !pages.Poll())
                            continue;
                    }
                    else
                        glfwWaitEvents();
                    settle = 2;
                }
                else
                    glfwPollEvents();
#ifdef _WIN32
                if (options.Installer)
                    pages.PollInstaller();
                if (tray)
                {
                    tray->Update();
                    if (tray->Hidden)
                        continue;
                }
#endif
                if (glfwWindowShouldClose(window))
                    break;
                glfwGetWindowSize(window, &width, &height);
                if (width <= 0 || height <= 0 || glfwGetWindowAttrib(window, GLFW_ICONIFIED))
                {
                    if (options.Installer && pages.Current == Page::Installing)
                        continue; // The installer already waited at the top of the loop.
                    if (pages.Busy() || pages.WatchingEditors() || pages.Picker.Pending())
                    {
                        glfwWaitEventsTimeout(0.08);
                        pages.Picker.Poll();
                        pages.Poll();
                    }
                    else
                        glfwWaitEvents();
                    continue;
                }
                if (displayScale <= 0)
                    glfwGetWindowContentScale(window, &scale, &sy);
                if (compact != pages.FirstStart && !glfwGetWindowAttrib(window, GLFW_MAXIMIZED))
                {
                    int wx, wy, count;
                    glfwGetWindowPos(window, &wx, &wy);
                    auto monitors = glfwGetMonitors(&count);
                    int  best     = -1;
                    for (int i = 0; i < count; ++i)
                    {
                        int mx, my, mw, mh;
                        glfwGetMonitorWorkarea(monitors[i], &mx, &my, &mw, &mh);
                        int overlap = std::max(0, std::min(wx + width, mx + mw) - std::max(wx, mx)) *
                                      std::max(0, std::min(wy + height, my + mh) - std::max(wy, my));
                        if (overlap > best)
                        {
                            monitor = monitors[i];
                            best    = overlap;
                        }
                    }
                    workArea();
                    compact = pages.FirstStart;
                    if (compact)
                    {
                        previousWidth  = width;
                        previousHeight = height;
                        previousX      = wx;
                        previousY      = wy;
                    }
                    width    = std::min(compact ? int(946 * scale) : previousWidth, w);
                    height   = std::min(compact ? int(590 * scale) : previousHeight, h);
                    int left = std::clamp(previousX + (previousWidth - width) / 2, x, x + w - width);
                    int top  = std::clamp(previousY + (previousHeight - height) / 2, y, y + h - height);
                    setMinimum();
#ifdef _WIN32
                    frame.SetSize(width, height);
                    frame.SetPosition(left, top);
#else
                    glfwSetWindowSize(window, width, height);
                    glfwSetWindowPos(window, left, top);
#endif
                    settle = 3;
                }
                if (scale != lastScale)
                    setMinimum();
#ifdef _WIN32
                hover   = frame.GetButtonState().MaximizeHovered;
                pressed = frame.GetButtonState().MaximizePressed;
#endif
                pages.Redraw = false;
                ImGui_ImplOpenGL2_NewFrame();
                ImGui_ImplGlfw_NewFrame();
                ImGui::NewFrame();
                pages.Draw(scale, hover, pressed);
                ImGui::Render();
#ifdef _WIN32
                Win32InputMethod::Update();
#endif
                int fw, fh;
                glfwGetFramebufferSize(window, &fw, &fh);
                glViewport(0, 0, fw, fh);
                glClear(GL_COLOR_BUFFER_BIT);
                // OpenGL2 applies source alpha to all channels. Keep the opaque window's alpha intact.
                glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
                ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
                glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                if (observe)
                    observe(window, pages);
                glfwSwapBuffers(window);
                if (first)
                {
#ifdef _WIN32
                    if (!options.Installer && !options.OneFrame)
                        tray.emplace(window, pages, options.InstanceProperty);
#endif
                    glfwShowWindow(window);
                    if (options.OneFrame && options.Home.empty())
                        break;
                    first            = false;
                    pages.Compatible = EditorSupported();
                    if (!options.Installer)
                    {
                        pages.ProjectChoice = options.ProjectChoice;
                        pages.ComponentsVersion = options.ComponentsVersion;
                        pages.Start(resources.parent_path());
                        if (!options.ReadyVersion.empty())
                        {
                            pages.ReadyForProject(options.ReadyVersion);
                        }
                    }
                }
                if (options.OneFrame && !pages.Busy())
                {
                    Json state = {{"list", pages.List}, {"name", pages.ByName}, {"versions", Json::object()}};
                    for (const auto& item : pages.Versions)
                        if (item.Problem.empty())
                            state["versions"][item.Id] = item.Folder.u8string();
                    std::puts(state.dump().c_str());
                    break;
                }
                if (settle > 0)
                    --settle;
                if (io.MouseDelta.x != 0 || io.MouseDelta.y != 0 || io.MouseWheel != 0 || ImGui::IsMouseClicked(0) ||
                    ImGui::IsMouseReleased(0) || ImGui::IsMouseClicked(1) || ImGui::IsMouseReleased(1))
                    settle = 2;
            }
        }
        ImGui_ImplOpenGL2_Shutdown();
        ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext();
        return 0;
    }
} // namespace Kans::Hub
