#include "PlayWindow.h"
#include <imgui_internal.h>
#include <algorithm>
#include <string>

namespace Kans
{
    bool DrawGameImage(ImTextureID texture, const ViewportImageRect& image, ImVec2 panelMin, ImVec2 panelMax)
    {
        if (image.Letterboxed)
            ImGui::GetWindowDrawList()->AddRectFilled(panelMin, panelMax, IM_COL32(0, 0, 0, 255));
        ImGui::SetCursorScreenPos({image.Position.x, image.Position.y});
        ImGui::Image(texture, {image.Size.x, image.Size.y}, ImVec2(0, 1), ImVec2(1, 0));
        return ImGui::IsItemHovered();
    }

    void GameImageInput(bool overImage, UIInputState& input)
    {
        const ImGuiIO& io   = ImGui::GetIO();
        input.Pointer       = {io.MousePos.x, io.MousePos.y};
        input.PointerInside = overImage;
        for (int b = 0; b < int(input.Buttons.size()) && b < ImGuiMouseButton_COUNT; ++b)
        {
            input.ButtonDown[b] = overImage && io.MouseClicked[b];
            input.ButtonUp[b]   = io.MouseReleased[b];
            input.Buttons[b]    = io.MouseDown[b] && (input.Buttons[b] || input.ButtonDown[b]);
        }
        if (overImage)
            input.Scroll += glm::vec2(io.MouseWheelH, io.MouseWheel);
    }

    UIViewport GameImageViewport(const ViewportImageRect& image, glm::uvec2 pixels)
    {
        return {image.Position, image.Size, glm::vec2(pixels) / glm::max(image.Size, glm::vec2(1.0f))};
    }

    void PlayWindow::Open(const PlayWindowPlacement& placement)
    {
        m_Placement = placement;
        m_Placement.Size = glm::max(placement.Size, glm::uvec2(1));
        m_Open      = true;
        m_Appearing = true;
        m_Rendered  = {0, 0};
        m_Viewport  = nullptr;
    }

    void PlayWindow::Close()
    {
        m_Open     = false;
        m_Hovered  = false;
        m_Focused  = false;
        m_Viewport = nullptr;
    }

    bool PlayWindow::Draw(const Renderer& render)
    {
        if (!m_Open)
            return true;
        // A platform window of its own with the OS's title bar and close button; the ImGui window
        // has no decoration, so its size is the OS window's client area.
        ImGuiWindowClass windowClass;
        windowClass.ViewportFlagsOverrideSet   = ImGuiViewportFlags_NoAutoMerge;
        windowClass.ViewportFlagsOverrideClear = ImGuiViewportFlags_NoDecoration;
        ImGui::SetNextWindowClass(&windowClass);
        const ImVec2 size {float(m_Placement.Size.x), float(m_Placement.Size.y)};
        if (m_Appearing)
        {
            ImGui::SetNextWindowPos({float(m_Placement.Position.x), float(m_Placement.Position.y)});
            ImGui::SetNextWindowFocus();
            m_Appearing = false;
        }
        ImGui::SetNextWindowSize(size);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, {1, 1});
        bool              open  = true;
        const std::string title = "Game Preview (" + std::to_string(m_Placement.Size.x) + " x " +
                                  std::to_string(m_Placement.Size.y) + ")" + WindowName;
        const bool        shown = ImGui::Begin(title.c_str(),
                                        &open,
                                        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking |
                                            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                                            ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar(4);
        m_Hovered = false;
        if (shown)
        {
            m_Viewport            = ImGui::GetWindowViewport();
            m_Focused             = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
            const ImVec2 min      = ImGui::GetWindowPos();
            const ImVec2 extent   = ImGui::GetWindowSize();
            m_Image               = FitViewportImage({min.x, min.y}, {extent.x, extent.y}, 0.0f);
            m_Rendered            = glm::uvec2(m_Image.Size);
            const ImTextureID out = render ? render(m_Rendered) : ImTextureID {};
            m_Hovered             = DrawGameImage(out, m_Image, min, {min.x + extent.x, min.y + extent.y});
        }
        ImGui::End();
        if (!open)
        {
            Close();
            return false;
        }
        return true;
    }

    void PlayWindow::GameInput(UIInputState& input) const { GameImageInput(m_Hovered, input); }
} // namespace Kans
