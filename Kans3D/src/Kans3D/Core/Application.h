#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <optional>
#include <unordered_map>
#include "Kans3D/Core/Base/Base.h"
#include "Kans3D/Core/Debug/ApplicationFrameProfile.h"
#include "Kans3D/Core/Debug/ErrorBoundary.h"
#include "Kans3D/Core/EventWait.h"
#include "Kans3D/Core/Events/ApplicationEvent.h"
#include "Kans3D/Core/Events/Event.h"
#include "Kans3D/Core/LayerStack.h"
#include "Kans3D/Core/TimeStep.h"
#include "Kans3D/Core/Window.h"

#include "Kans3D/ImGui/ImGuiLayer.h"
namespace Kans
{

    // Returns true for a consumed close request, including one vetoed by the handler.
    inline bool HandleCloseRequest(bool& running, WindowCloseEvent& event, const std::function<bool()>& handler)
    {
        if (!handler || handler())
            running = false;
        event.Handled = true;
        return true;
    }

    struct ApplicationSpecification
    {
        std::string Name = "Kans3D";
        std::string ConfigPath;
        bool        ShowFatalErrorDialog = true; // Disable for headless applications; stderr reporting remains enabled.

        // the Windows Specification
        uint32_t Width        = 1920;
        uint32_t Height       = 1080;
        bool     Fullscreen   = false;
        TitlebarMode Titlebar     = TitlebarMode::Custom;
        bool        Player = false;
        bool         InitiallyHidden = false;
    };

    struct ScriptInitOptions;
    class KANS_TYPE_API Application
    {
    public:
        KANS_API Application(const ApplicationSpecification& spec);
        KANS_API
        Application(const ApplicationSpecification& spec, const ScriptInitOptions& scripts, Scope<Window> window = {});
        static KANS_API Scope<Window> OpenWindow(const ApplicationSpecification& spec);

        // 保证application在派生类调用时，能调用到派生类的虚析构函数
        virtual KANS_API ~Application();

        KANS_API void run();
        KANS_API void OnEvent(Event& e);
        KANS_API void PushLayer(Layer* layer);
        KANS_API void PushOverlay(Layer* overlay);
        // Detaches and deletes the layer. Call from SubmitPostFrame, never while layers are iterated.
        KANS_API void PopLayer(Layer* layer);
        // Runs `task` after the current frame, outside layer iteration (e.g. to swap layers).
        void SubmitPostFrame(std::function<void()> task) { m_PostFrame.push_back(std::move(task)); }
        void Close() { m_Running = false; }
        void SetExitCode(int code) { m_ExitCode = code; }
        int  ExitCode() const { return m_ExitCode; }
        void SetCloseRequestHandler(std::function<bool()> handler) { m_CloseRequestHandler = std::move(handler); }
        // While set, the loop sleeps on window events between frames (see EventWait); clear it
        // to poll every frame again. Call between frames or from layer callbacks.
        KANS_API void SetEventWait(std::optional<EventWait> wait);
        bool IsWaitingForEvents() const { return m_EventWait.has_value(); }

        // 返回的是application的单例，所以不应该将指针返回
        inline static Application& Get() { return *s_Instance; }
        inline Window&             GetWindow() { return *m_Window; }

        const ApplicationSpecification& GetSpecification() const { return m_Specification; }

        static Application* TryGet() { return s_Instance; }
        uint64_t            GetFrameNumber() const { return m_FrameNumber; }
#ifndef KS_DIST
        const ApplicationFrameProfile& GetLastFrameProfile() const { return m_LastFrameProfile; }
#endif
        KANS_API float GetTime() const;
        TimeStep GetTimestep() const { return m_TimeStep; }
        // Game time follows real time down to 10 fps and slows only below that. The former 33 ms cap
        // made game-clocked timelines fall behind their audio below 30 fps. 0.1 s stays inside the
        // physics substep budget (8 x 1/60 s), the VFX step cap and the 250 ms audio cue look-ahead.
        static constexpr float MaxTimeStepSeconds = .1f;
        TimeStep GetFrametime() const { return m_Frametime; }

    public:
        ImGuiLayer* GetImGuiLayer() { return m_ImGuiLayer; }

    private:
        friend struct ViewportInputTest;
        // Borrow already initialized layers for windowless event dispatch.
        Application(Layer& layer, ImGuiLayer& overlay) : m_ImGuiLayer(&overlay)
        {
            m_LayerStack.PushLayer(&layer);
            m_LayerStack.PushOverlay(&overlay);
        }
        void          InitRenderer();
        void          ShutdownRenderer();
        KANS_API void ProcessEvents();
        bool OnWindowClose(WindowCloseEvent& e);
        bool OnWindowResize(WindowResizeEvent& e);

    private:
        static KANS_API Application* s_Instance;

        ApplicationSpecification m_Specification;

        Scope<Window> m_Window;
        ImGuiLayer*   m_ImGuiLayer = nullptr;
        std::string   m_CapturePath;
        uint32_t      m_CaptureAfter = 0, m_CaptureFrame = 0;
        std::function<bool()> m_CloseRequestHandler;
        std::vector<std::function<void()>> m_PostFrame;
        std::optional<EventWait>           m_EventWait;
        EventWaitGate                      m_EventGate;
        uint64_t                           m_EventCount = 0;
        int                                m_ExitCode   = 0;
        bool          m_Running   = true;
        bool          m_Minimized = false;

#ifndef KS_DIST
        ApplicationFrameProfile m_LastFrameProfile;
#endif
        LayerStack m_LayerStack;
        struct LayerFailures
        {
            ErrorBoundary            Update, UI;
            ConsecutiveFrameFailures Consecutive;
            std::exception_ptr       Failure;
        };
        std::unordered_map<Layer*, LayerFailures> m_LayerFailures;

        TimeStep m_TimeStep;
        TimeStep m_Frametime;

        uint64_t m_FrameNumber   = 0;
        float m_LastFrameTime = 0.0f;
    };

    Application* createApplication(int argc, char** argv); // 该函数只应在应用端实现

} // namespace Kans
