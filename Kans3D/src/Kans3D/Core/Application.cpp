#include <thread>
#include "kspch.h"
#include "Kans3D/ImGui/OffscreenSession.h"
#include "Kans3D/Physics/PhysicsWorld.h"

#include <unordered_map>
#include "Kans3D/Audio/AudioSystem.h"
#include "Kans3D/Core/Application.h"
#include "Kans3D/Core/Debug/ErrorBoundary.h"
#include "Kans3D/Core/Debug/FatalError.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/Input/Input.h"
#include "Kans3D/Core/Input/KeyCodes.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Core/WindowStartup.h"
#include "Kans3D/ImGui/ImGuiRecovery.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Script/Bindings/ScriptInput.h"
#include "Kans3D/Script/ScriptEngine.h"

#include <cstdlib>
#include <filesystem>
#include <GLFW/glfw3.h>
namespace Kans
{
#define BIND_EVENT_FN(x) std::bind(&x, this, std::placeholders::_1)
    Application* Application::s_Instance = nullptr;
    // 使用在bind中使用this指针会永久的将函数this指针绑定为第一个参数

    Application::Application(const ApplicationSpecification& spec) : Application(spec, {}) {}

    Application::Application(const ApplicationSpecification& spec,
                             const ScriptInitOptions&        scripts,
                             Scope<Window>                   window) : m_Specification(spec)
    {
        FatalError::SetShowDialog(spec.ShowFatalErrorDialog);

        //-------------create application Surface--------------------//
        CORE_ASSERT(!s_Instance, "Application already exist!");

        const auto backend = RenderHardware::ResolveStartupBackend(spec.ConfigPath);
        const auto capture = RenderHardware::GetStartupFrameCapture();
        if (!capture.Path.empty())
            m_CapturePath = std::filesystem::absolute(std::filesystem::u8path(capture.Path)).u8string();
        m_CaptureAfter = capture.AfterFrames;
        KansFileSystem::Init(std::filesystem::u8path(spec.ConfigPath));

        CORE_INFO("Application [{:>8}]  is Create :", spec.Name);
        KANS_PROFILE_FUNCTION();
        s_Instance = this;

        //-------------create application Surface and init the render context-----------------//
        RenderHardware::SetBackend(backend);

        auto* startup = window.get();
        m_Window      = window ? std::move(window) : OpenWindow(spec);
        m_Window->SetEventCallback([this](Event& e) { OnEvent(e); });

        //-------------Init the Renderer----------------------------//
        if (OffscreenSession::Current)
            Renderer::Init();
        else
            Renderer::Init(m_Window);
        StartupEvents::Poll();
        if (!m_Running)
            return;

        AudioEngineConfig audioConfig;
        audioConfig.MaxListeners  = MaxAudioListeners;
        if (!OffscreenSession::Current)
            audioConfig.UserSettingsFile = AudioUserSettings::DefaultPath();
        const char* nullAudio = std::getenv("KANS_AUDIO_NULL");
        const bool forceSilent = OffscreenSession::Current || (nullAudio && std::string_view(nullAudio) == "1");
        audioConfig.UseNullDevice = forceSilent;
        // miniaudio owns a COM reference on the thread that creates its context.
        // Keep both device attempts on the same thread as AudioSystem::Shutdown.
        auto audioError = AudioSystem::Init(audioConfig);
        StartupEvents::Poll();
        if (!m_Running)
            return;
        if (audioError && !forceSilent)
        {
            CORE_WARN("Audio device unavailable: {}. Using silent audio.", *audioError);
            audioConfig.UseNullDevice = true;
            audioError = AudioSystem::Init(audioConfig);
        }
        if (audioError)
            CORE_WARN("Audio initialization failed: {}", *audioError);
        //-------------Init The UI Layer------------------------//
        m_ImGuiLayer = new ImGuiLayer();
        PushOverlay(m_ImGuiLayer);
        //-------------Init the ScriptEengine-----------------------//
        StartupEvents::Poll();
        if (m_Running && scripts.Backend != ScriptBackend::Disabled)
            RunStartupWork(startup, [&] { ScriptEngine::Init(scripts); });
    }
    Scope<Window> Application::OpenWindow(const ApplicationSpecification& spec)
    {
        WindowSpecification windowSpec;
        windowSpec.Title           = spec.Name;
        windowSpec.InitiallyHidden = spec.Player || spec.InitiallyHidden;
        windowSpec.Height          = spec.Height;
        windowSpec.Width           = spec.Width;
        windowSpec.Fullscreen      = spec.Fullscreen;
        windowSpec.Titlebar        = spec.Titlebar;
        Scope<Window> window(Window::Create(windowSpec));
        window->Init();
        return window;
    }

    Application::~Application()
    {
        if (!m_Window)
            return;

        // we will terminate  all thread here

        m_Window->SetEventCallback([](Event& e) {});

        // Bottom to top: overlays (the ImGui layer, which owns the ImGui context) outlive the layers below them.
        for (Layer* layer : m_LayerStack)
        {
            layer->OnDetach();
            delete layer;
        }

        m_LayerFailures.clear();
        KansFileSystem::ShutDown();
        AudioSystem::Shutdown();
        PhysicsWorld::Shutdown();
        Renderer::Shutdown();
        ScriptEngine::ShutDown();
        s_Instance = nullptr;
    }
    void Application::run()
    {
        KANS_PROFILE_FUNCTION();
        if (auto* session = OffscreenSession::Current)
        {
            session->Run([&](float dt) {
                ++m_FrameNumber;
                auto start = std::chrono::steady_clock::now();
                session->Delta = dt;
                session->Time += dt;
                m_TimeStep = m_Frametime = TimeStep(dt);
                for (auto* layer : m_LayerStack)
                    layer->OnUpdate(m_TimeStep);
                auto update = std::chrono::steady_clock::now();
                m_ImGuiLayer->Begin();
                for (auto* layer : m_LayerStack)
                    layer->OnImGuiRender();
                auto ui = std::chrono::steady_clock::now();
                m_ImGuiLayer->End();
                auto tasks = std::move(m_PostFrame);
                m_PostFrame.clear();
                for (auto& task : tasks)
                    task();
                auto end = std::chrono::steady_clock::now();
                if (end - start > std::chrono::milliseconds(100))
                {
                    using Ms = std::chrono::duration<double, std::milli>;
                    CORE_INFO("Slow capture frame {} update {} ms, UI {} ms, submit and tasks {} ms",
                              m_FrameNumber, Ms(update-start).count(), Ms(ui-update).count(), Ms(end-ui).count());
                }
            });
            return;
        }
        while (m_Running)
        {
            KANS_PROFILE_SCOPE("Application frame");
#ifndef KS_DIST
            const auto cpuStart    = RenderClockMilliseconds();
            // Sample without holding the device: a device rebuild must be able to release the old one.
            const auto deviceStart = RenderHardware::GetSharedDevice()->GetFrameCounters();
            const auto shaderStart = ProfileShaderCompiles;
            ProfileFixedSteps      = 0;
#endif
            ++m_FrameNumber;
            float time      = GetTime();
            m_Frametime     = TimeStep(float(glfwGetTime() - m_LastFrameTime));
            m_TimeStep      = glm::min<float>(m_Frametime, MaxTimeStepSeconds);
            m_LastFrameTime = time;

            const bool minimized = m_Minimized ||
                (m_Specification.Player &&
                 glfwGetWindowAttrib(static_cast<GLFWwindow*>(m_Window->GetNativeWindow()), GLFW_ICONIFIED));
            const bool visible = ImGuiLayer::ShouldRunFrame(!minimized);
            if (!visible)
            {
                for (Layer* layer : m_LayerStack)
                    layer->OnMinimized();
                std::this_thread::sleep_for(std::chrono::milliseconds(8));
            }
            RunApplicationFrame(
                visible,
                [&] {
                    for (auto& [layer, state] : m_LayerFailures)
                        state.Failure = {};
                    RenderHardware::BeginWindowFrame(*m_Window);
                    if (!m_CapturePath.empty() && ++m_CaptureFrame >= m_CaptureAfter)
                    {
                        RenderHardware::RequestFrameCapture(*m_Window, m_CapturePath);
                        m_CapturePath.clear();
                    }
                },
                [&] {
                    for (Layer* layer : m_LayerStack)
                    {
                        auto& state = m_LayerFailures[layer];
                        if (!state.Update.Try("Layer " + layer->GetName() + " OnUpdate",
                                              [&] { layer->OnUpdate(m_TimeStep); }))
                            state.Failure = state.Update.Exception();
                    }
                },
                [&] {
                    m_ImGuiLayer->Begin();
                    for (Layer* layer : m_LayerStack)
                    {
                        const ImGuiRecovery recovery;
                        auto&               state = m_LayerFailures[layer];
                        if (!state.UI.Try("Layer " + layer->GetName() + " OnImGuiRender",
                                          [&] { layer->OnImGuiRender(); }))
                        {
                            state.Failure = state.UI.Exception();
                            recovery.Recover();
                        }
                    }
                    // All layer UI scopes have been recovered before native GUI submission.
                    // Backend submission failures propagate to Main: swapchain acquisition or
                    // a lost device cannot be repaired by ImGui stack recovery.
                    m_ImGuiLayer->End();
                },
                [&] {
                    for (Layer* layer : m_LayerStack)
                    {
                        auto& state = m_LayerFailures[layer];
                        if (state.Consecutive.EndFrame(bool(state.Failure)))
                            FatalError::ReportException(
                                state.Failure,
                                ("Layer " + layer->GetName() + " failed on 3 consecutive frames").c_str());
                    }
                    m_Window->SwapBuffers();
                },
                [&] {
                    if (auto* audio = AudioSystem::Get())
                        audio->Update();
                },
                [&] { ProcessEvents(); },
                [&] {
                    auto tasks = std::move(m_PostFrame);
                    m_PostFrame.clear();
                    for (auto& task : tasks)
                        task();
                });
#ifndef KS_DIST
            m_LastFrameProfile = {m_FrameNumber,
                                  RenderClockMilliseconds() - cpuStart,
                                  ProfileFixedSteps,
                                  ProfileShaderCompiles - shaderStart,
                                  RenderHardware::GetSharedDevice()->GetFrameCounters().Since(deviceStart)};
#ifdef TRACY_ENABLE
            if (KANS_PROFILE_CONNECTED())
            {
                KANS_PROFILE_PLOT("Application CPU frame (ms)", m_LastFrameProfile.CpuMilliseconds);
                KANS_PROFILE_PLOT("Physics fixed steps", int64_t(m_LastFrameProfile.FixedSteps));
                KANS_PROFILE_PLOT("Vulkan acquire wait (ms)",
                                  m_LastFrameProfile.DeviceWork.AcquireWaitNanoseconds / 1e6);
                KANS_PROFILE_PLOT("Vulkan present wait (ms)",
                                  m_LastFrameProfile.DeviceWork.PresentWaitNanoseconds / 1e6);
                KANS_PROFILE_PLOT("Vulkan fence wait (ms)", m_LastFrameProfile.DeviceWork.FenceWaitNanoseconds / 1e6);
                KANS_PROFILE_PLOT("ImGui draw calls", int64_t(m_LastFrameProfile.DeviceWork.ImGuiDrawCalls));
                KANS_PROFILE_PLOT("ImGui triangles", int64_t(m_LastFrameProfile.DeviceWork.ImGuiTriangles));
                KANS_PROFILE_PLOT("Application shader stages compiled", int64_t(m_LastFrameProfile.ShaderCompiles));
                KANS_PROFILE_PLOT("Application pipeline compiles",
                                  int64_t(m_LastFrameProfile.DeviceWork.PipelineCompiles));
            }
#endif
#endif
            KANS_PROFILE_FRAME();
        }
    }
    void Application::OnEvent(Event& e)
    {
        KANS_PROFILE_FUNCTION();
        ++m_EventCount;
        EventDispatcher dispatcher(e);
        dispatcher.Dispatch<WindowCloseEvent>(BIND_EVENT_FN(Application::OnWindowClose));
        dispatcher.Dispatch<WindowResizeEvent>(BIND_EVENT_FN(Application::OnWindowResize));
        if (e.Handled)
            return;

        // Top to bottom: overlays (the ImGui layer) see an event first and can stop it reaching the layers below.
        for (auto it = m_LayerStack.rbegin(); it != m_LayerStack.rend(); ++it)
        {

            (*it)->OnEvent(
                e); // the processing order of events depends on render order ,the last layer will handle the event fast
            if (e.Handled)
                break;
        }
        if (!e.Handled && ScriptEngine::GetSceneContext()) ScriptInput::WindowEvent(e);
    }
    void Application::PushLayer(Layer* layer)
    {
        KANS_PROFILE_FUNCTION();

        m_LayerStack.PushLayer(layer);
        layer->OnAttach();
    }
    void Application::PopLayer(Layer* layer)
    {
        m_LayerFailures.erase(layer);
        m_LayerStack.PopLayer(layer);
        delete layer;
    }
    void Application::PushOverlay(Layer* overlay)
    {
        KANS_PROFILE_FUNCTION();

        m_LayerStack.PushOverlay(overlay);
        overlay->OnAttach();
    }

    float Application::GetTime() const
    {
        return OffscreenSession::Current ? OffscreenSession::Current->Time : (float)glfwGetTime();
    }

    void Application::SetEventWait(std::optional<EventWait> wait)
    {
        m_EventWait = std::move(wait);
        m_EventGate.Reset(m_EventCount);
    }

    void Application::ProcessEvents()
    {
        if (!m_EventWait || !m_EventGate.BeginEvents(m_EventCount))
        {
            m_Window->ProcessEvents();
            return;
        }
        KANS_PROFILE_SCOPE("Wait for events");
        while (m_Running)
        {
            m_Window->WaitEvents(m_EventWait->TimeoutSeconds);
            const bool changed = m_EventWait->Changed && m_EventWait->Changed();
            if (m_EventGate.Wake(m_EventCount, changed))
                break;
        }
    }

    bool Application::OnWindowClose(WindowCloseEvent& e)
    {
        return HandleCloseRequest(m_Running, e, m_CloseRequestHandler);
    }
    bool Application::OnWindowResize(WindowResizeEvent& e)
    {
        KANS_PROFILE_FUNCTION();

        if (e.GetHeight() == 0 || e.GetWidth() == 0)
        {
            m_Minimized = true;
            return false;
        }
        m_Minimized = false;
        return false;
    }

} // namespace Kans
