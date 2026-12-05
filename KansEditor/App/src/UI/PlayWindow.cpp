#include "PlayWindow.h"
#include <imgui_internal.h>
#include <algorithm>
#include <optional>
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

    std::optional<KeyCode> GameKeyCode(ImGuiKey key)
    {
        if (key >= ImGuiKey_A && key <= ImGuiKey_Z)
            return KeyCode(uint16_t(KeyCode::A) + (key - ImGuiKey_A));
        if (key >= ImGuiKey_0 && key <= ImGuiKey_9)
            return KeyCode(uint16_t(KeyCode::D0) + (key - ImGuiKey_0));
        if (key >= ImGuiKey_F1 && key <= ImGuiKey_F12)
            return KeyCode(uint16_t(KeyCode::F1) + (key - ImGuiKey_F1));
        switch (key)
        {
            case ImGuiKey_Space: return KeyCode::Space;
            case ImGuiKey_Apostrophe: return KeyCode::Apostrophe;
            case ImGuiKey_Comma: return KeyCode::Comma;
            case ImGuiKey_Minus: return KeyCode::Minus;
            case ImGuiKey_Period: return KeyCode::Period;
            case ImGuiKey_Slash: return KeyCode::Slash;
            case ImGuiKey_Semicolon: return KeyCode::Semicolon;
            case ImGuiKey_Equal: return KeyCode::Equal;
            case ImGuiKey_LeftBracket: return KeyCode::LeftBracket;
            case ImGuiKey_Backslash: return KeyCode::Backslash;
            case ImGuiKey_RightBracket: return KeyCode::RightBracket;
            case ImGuiKey_GraveAccent: return KeyCode::GraveAccent;
            case ImGuiKey_Escape: return KeyCode::Escape;
            case ImGuiKey_Enter: return KeyCode::Enter;
            case ImGuiKey_KeypadEnter: return KeyCode::KPEnter;
            case ImGuiKey_Tab: return KeyCode::Tab;
            case ImGuiKey_Backspace: return KeyCode::Backspace;
            case ImGuiKey_Insert: return KeyCode::Insert;
            case ImGuiKey_Delete: return KeyCode::Delete;
            case ImGuiKey_RightArrow: return KeyCode::Right;
            case ImGuiKey_LeftArrow: return KeyCode::Left;
            case ImGuiKey_DownArrow: return KeyCode::Down;
            case ImGuiKey_UpArrow: return KeyCode::Up;
            case ImGuiKey_PageUp: return KeyCode::PageUp;
            case ImGuiKey_PageDown: return KeyCode::PageDown;
            case ImGuiKey_Home: return KeyCode::Home;
            case ImGuiKey_End: return KeyCode::End;
            case ImGuiKey_LeftShift: return KeyCode::LeftShift;
            case ImGuiKey_LeftCtrl: return KeyCode::LeftControl;
            case ImGuiKey_LeftAlt: return KeyCode::LeftAlt;
            case ImGuiKey_LeftSuper: return KeyCode::LeftSuper;
            case ImGuiKey_RightShift: return KeyCode::RightShift;
            case ImGuiKey_RightCtrl: return KeyCode::RightControl;
            case ImGuiKey_RightAlt: return KeyCode::RightAlt;
            case ImGuiKey_RightSuper: return KeyCode::RightSuper;
            default: return std::nullopt;
        }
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
        m_Keyboard = {};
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
        CaptureKeyboard();
        ImGui::End();
        if (!open)
        {
            Close();
            return false;
        }
        return true;
    }

    void PlayWindow::CaptureKeyboard()
    {
        // ImGui's platform backend receives this OS window's keys and characters; the editor's own
        // events come from the main window only.
        if (!m_Focused)
        {
            // Focus went elsewhere: whatever is held comes up (the game must not see it stuck down).
            for (const KeyCode key : m_Keyboard.Keys)
                m_Keyboard.KeyUp.insert(key);
            m_Keyboard.Keys.clear();
            m_Keyboard.Shift = m_Keyboard.Control = m_Keyboard.Alt = m_Keyboard.Super = false;
            return;
        }
        for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k)
        {
            const auto code = GameKeyCode(ImGuiKey(k));
            if (!code)
                continue;
            if (ImGui::IsKeyPressed(ImGuiKey(k), false))
            {
                m_Keyboard.KeyDown.insert(*code);
                m_Keyboard.Keys.insert(*code);
            }
            if (ImGui::IsKeyReleased(ImGuiKey(k)))
            {
                m_Keyboard.KeyUp.insert(*code);
                m_Keyboard.Keys.erase(*code);
            }
        }
        const ImGuiIO& io = ImGui::GetIO();
        for (int i = 0; i < io.InputQueueCharacters.Size; ++i)
        {
            const char32_t c = io.InputQueueCharacters[i]; // ImGui hands non-BMP characters over as U+FFFD.
            if (c <= 0x10ffff && !(c >= 0xd800 && c <= 0xdfff))
                m_Keyboard.Typed += c;
        }
        m_Keyboard.Shift   = io.KeyShift;
        m_Keyboard.Control = io.KeyCtrl;
        m_Keyboard.Alt     = io.KeyAlt;
        m_Keyboard.Super   = io.KeySuper;
    }

    void PlayWindow::GameInput(UIInputState& input)
    {
        GameImageInput(m_Hovered, input);
        input.KeyDown.insert(m_Keyboard.KeyDown.begin(), m_Keyboard.KeyDown.end());
        input.KeyUp.insert(m_Keyboard.KeyUp.begin(), m_Keyboard.KeyUp.end());
        for (const KeyCode key : m_Keyboard.KeyUp)
            input.Keys.erase(key);
        input.Keys.insert(m_Keyboard.Keys.begin(), m_Keyboard.Keys.end());
        input.Typed += m_Keyboard.Typed;
        input.Shift   = input.Shift || m_Keyboard.Shift;
        input.Control = input.Control || m_Keyboard.Control;
        input.Alt     = input.Alt || m_Keyboard.Alt;
        input.Super   = input.Super || m_Keyboard.Super;
        m_Keyboard.KeyDown.clear();
        m_Keyboard.KeyUp.clear();
        m_Keyboard.Typed.clear();
    }
} // namespace Kans
