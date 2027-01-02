#include "kspch.h"
#include "ImGuiLayer.h"
#include "Kans3D/ImGui/OffscreenSession.h"
#include "Kans3D/Platform/Windows/Win32InputMethod.h"
#include "EditorFonts.h"
#include "ImGuiRecovery.h"

#include <imgui.h>

#include "Kans3D/Core/Application.h"

#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/ImGui/EditorTheme.h"
// Temp

namespace Kans
{
    ImGuiLayer::ImGuiLayer() : Layer("ImGuiLayer") {}

    ImGuiLayer::~ImGuiLayer() {}

    void ImGuiLayer::OnAttach()
    {
        KANS_PROFILE_FUNCTION();

        // Setup Dear ImGui context
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        (void)io;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard; // Enable Keyboard Controls
        // io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;      // Enable Gamepad Controls
        io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;   // Enable Docking
        io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable; // Enable Multi-Viewport / Platform Windows
        // io.ConfigFlags |= ImGuiConfigFlags_ViewportsNoTaskBarIcons;
        // io.ConfigFlags |= ImGuiConfigFlags_ViewportsNoMerge;

        if (Application::Get().GetSpecification().Player)
        {
            io.IniFilename = nullptr;
            io.ConfigFlags = ImGuiConfigFlags_None;
            io.Fonts->AddFontDefault();
        }
        else
        {
            LoadEditorFonts();
            EditorTheme::Apply();
        }

        if (auto* session = OffscreenSession::Current)
        {
            io.ConfigFlags &= ~ImGuiConfigFlags_ViewportsEnable;
            io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
            io.ConfigInputTextCursorBlink = false;
            io.IniFilename = nullptr;
            m_Renderer = RenderHardware::CreateImGuiRenderer(RenderHardware::GetBackend(), nullptr);
            session->UI = m_Renderer.get();
            return;
        }
        m_Renderer = RenderHardware::CreateImGuiRenderer(RenderHardware::GetBackend(), &Application::Get().GetWindow());
#ifdef _WIN32
        ImGui::GetPlatformIO().Platform_SetImeDataFn = nullptr;
        Win32InputMethod::Update();
#endif
    }

    void ImGuiLayer::OnDetach()
    {
        KANS_PROFILE_FUNCTION();

        m_Renderer.reset();
        ImGui::DestroyContext();
    }

    bool ImGuiLayer::ShouldRunFrame(bool mainVisible)
    {
        if (mainVisible)
            return true;
        auto& platform = ImGui::GetPlatformIO();
        for (int i = 1; i < platform.Viewports.Size; ++i)
        {
            auto* viewport = platform.Viewports[i];
            // Query the native state even when every window was minimized last frame.
            // ImGui refreshes its cached flag only when we start another frame.
            if (viewport->PlatformRequestClose ||
                (viewport->PlatformWindowCreated &&
                 !(platform.Platform_GetWindowMinimized ? platform.Platform_GetWindowMinimized(viewport) :
                                                          (viewport->Flags & ImGuiViewportFlags_IsMinimized) != 0)))
                return true;
        }
        return false;
    }

    void ImGuiLayer::Begin()
    {
        KANS_PROFILE_SCOPE("ImGui begin frame");

        m_Renderer->NewFrame();
        if (auto* session = OffscreenSession::Current)
        {
            ImGui::GetIO().DisplaySize = {float(session->Width), float(session->Height)};
            ImGui::GetIO().DeltaTime = session->Delta;
        }
        ImGui::NewFrame();
    }

    void ImGuiLayer::End()
    {
        KANS_PROFILE_SCOPE("ImGui render and platform windows");

        ImGuiIO&     io  = ImGui::GetIO();
        Application& app = Application::Get();
        if (!OffscreenSession::Current)
            io.DisplaySize   = ImVec2((float)app.GetWindow().GetWidth(), (float)app.GetWindow().GetHeight());

        const ImGuiRecovery recovery;
        try
        {
            // Rendering
            ImGui::Render();
            m_Renderer->Render(ImGui::GetDrawData());

            if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
            {
                m_Renderer->RenderPlatformWindows();
            }
#ifdef _WIN32
            if (!OffscreenSession::Current)
                Win32InputMethod::Update();
#endif
        }
        catch (...)
        {
            if (GImGui->WithinFrameScope)
            {
                recovery.Recover();
                ImGui::EndFrame();
            }
            m_Renderer->EndFrame();
            throw;
        }
        m_Renderer->EndFrame();
    }

    void ImGuiLayer::OnImGuiRender() {}

    void ImGuiLayer::OnEvent(Event& e)
    {

        if (m_BlokEvents)
        {

            ImGuiIO& io = ImGui::GetIO();
            e.Handled |= e.IsInCategory(EventCategoryMouse) & io.WantCaptureMouse;
            e.Handled |= e.IsInCategory(EventCategoryKeyboard) & io.WantCaptureKeyboard;
        }
    }

} // namespace Kans
