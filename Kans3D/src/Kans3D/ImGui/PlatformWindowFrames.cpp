#include "kspch.h"
#include "PlatformWindowFrames.h"
#include <imgui.h>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <GLFW/glfw3.h>

#ifdef _WIN32
#include "Kans3D/Platform/Windows/Win32WindowFrame.h"
#endif

namespace Kans::PlatformWindowFrames
{
    namespace
    {
        struct Frame
        {
            HitTest Hit;
#ifdef _WIN32
            std::unique_ptr<Win32WindowFrame> Native; // Holds a reference to Hit: destroyed first.
#endif
        };

        struct State
        {
            bool                                                 Installed = false;
            FramedPredicate                                      Framed;
            void                                                 (*Create)(ImGuiViewport*)  = nullptr;
            void                                                 (*Destroy)(ImGuiViewport*) = nullptr;
            std::unordered_map<const ImGuiViewport*, std::unique_ptr<Frame>> Frames;
            float                                                Edge[3] = {0.0f, 0.0f, 0.0f};
            bool                                                 HasEdge = false;
        };
        State& Get()
        {
            static State state;
            return state;
        }

        // The GLFW backend stores the GLFWwindow in PlatformHandle; other backends (tests) do not.
        GLFWwindow* GlfwWindow(const ImGuiViewport* viewport)
        {
            const char* backend = ImGui::GetIO().BackendPlatformName;
            if (!viewport || !viewport->PlatformHandle || !backend || std::strncmp(backend, "imgui_impl_glfw", 15) != 0)
                return nullptr;
            return static_cast<GLFWwindow*>(viewport->PlatformHandle);
        }

        void Attach(ImGuiViewport* viewport)
        {
            auto& state = Get();
            if (!state.Framed || !state.Framed(viewport) || state.Frames.count(viewport))
                return;
            auto frame = std::make_unique<Frame>();
#ifdef _WIN32
            if (GLFWwindow* window = GlfwWindow(viewport))
            {
                frame->Native = std::make_unique<Win32WindowFrame>(window, frame->Hit, true);
                // While ImGui drags the window it takes no inputs: the window under it gets the mouse.
                frame->Native->SetPassThrough([viewport] { return (viewport->Flags & ImGuiViewportFlags_NoInputs) != 0; });
                if (!frame->Native->IsInstalled())
                    frame->Native.reset();
                else if (state.HasEdge)
                    frame->Native->SetWindowEdgeColor(state.Edge[0], state.Edge[1], state.Edge[2]);
            }
#endif
            state.Frames[viewport] = std::move(frame);
        }

        void Detach(ImGuiViewport* viewport) { Get().Frames.erase(viewport); }

        void CreatePlatformWindow(ImGuiViewport* viewport)
        {
            if (auto create = Get().Create)
                create(viewport);
            Attach(viewport);
        }
        void DestroyPlatformWindow(ImGuiViewport* viewport)
        {
            Detach(viewport); // Unhooks the window procedure before the backend destroys the window.
            if (auto destroy = Get().Destroy)
                destroy(viewport);
        }
    } // namespace

    void Install(FramedPredicate framed)
    {
        auto& state = Get();
        if (state.Installed)
            Uninstall();
        auto& platform  = ImGui::GetPlatformIO();
        state.Framed    = std::move(framed);
        state.Create    = platform.Platform_CreateWindow;
        state.Destroy   = platform.Platform_DestroyWindow;
        state.Installed = true;
        platform.Platform_CreateWindow  = CreatePlatformWindow;
        platform.Platform_DestroyWindow = DestroyPlatformWindow;
        for (ImGuiViewport* viewport : platform.Viewports)
            if (viewport != ImGui::GetMainViewport() && viewport->PlatformHandle)
                Attach(viewport);
    }

    void Uninstall()
    {
        auto& state = Get();
        if (!state.Installed)
            return;
        state.Frames.clear();
        if (ImGui::GetCurrentContext())
        {
            auto& platform = ImGui::GetPlatformIO();
            if (platform.Platform_CreateWindow == CreatePlatformWindow)
                platform.Platform_CreateWindow = state.Create;
            if (platform.Platform_DestroyWindow == DestroyPlatformWindow)
                platform.Platform_DestroyWindow = state.Destroy;
        }
        state = {};
    }

    bool IsInstalled() { return Get().Installed; }

    void Refresh()
    {
        auto& state = Get();
        if (!state.Installed)
            return;
        for (ImGuiViewport* viewport : ImGui::GetPlatformIO().Viewports)
        {
            if (viewport == ImGui::GetMainViewport() || !viewport->PlatformHandle)
                continue;
            if (state.Framed(viewport))
                Attach(viewport);
            else
                Detach(viewport);
        }
    }

    bool IsFramed(const ImGuiViewport* viewport) { return viewport && Get().Frames.count(viewport) != 0; }

    bool HasNativeFrame(const ImGuiViewport* viewport)
    {
#ifdef _WIN32
        const auto& frames = Get().Frames;
        const auto  found  = frames.find(viewport);
        return found != frames.end() && found->second->Native != nullptr;
#else
        (void)viewport;
        return false;
#endif
    }

    void SetHitTest(const ImGuiViewport* viewport, HitTest hitTest)
    {
        auto& frames = Get().Frames;
        if (const auto found = frames.find(viewport); found != frames.end())
            found->second->Hit = std::move(hitTest);
    }

    TitlebarButtonState GetButtonState(const ImGuiViewport* viewport)
    {
#ifdef _WIN32
        const auto& frames = Get().Frames;
        if (const auto found = frames.find(viewport); found != frames.end() && found->second->Native)
            return found->second->Native->GetButtonState();
#else
        (void)viewport;
#endif
        return {};
    }

    void SetWindowEdgeColor(float r, float g, float b)
    {
        auto& state   = Get();
        state.Edge[0] = r;
        state.Edge[1] = g;
        state.Edge[2] = b;
        state.HasEdge = true;
#ifdef _WIN32
        for (auto& entry : state.Frames)
            if (entry.second->Native)
                entry.second->Native->SetWindowEdgeColor(r, g, b);
#endif
    }

    void Minimize(ImGuiViewport* viewport)
    {
        if (GLFWwindow* window = GlfwWindow(viewport))
            glfwIconifyWindow(window);
    }

    void ToggleMaximize(ImGuiViewport* viewport)
    {
        if (GLFWwindow* window = GlfwWindow(viewport))
        {
            if (glfwGetWindowAttrib(window, GLFW_MAXIMIZED))
                glfwRestoreWindow(window);
            else
                glfwMaximizeWindow(window);
        }
    }

    bool IsMaximized(const ImGuiViewport* viewport)
    {
        GLFWwindow* window = GlfwWindow(viewport);
        return window && glfwGetWindowAttrib(window, GLFW_MAXIMIZED) != 0;
    }
} // namespace Kans::PlatformWindowFrames
