#include "PlayWindow.h"
#include "Kans3D/ImGui/PlatformWindowFrames.h"
#include <imgui_internal.h>
#include <algorithm>
#include <optional>
#include <string>

namespace Kans
{
    bool DrawGameImage(ImTextureID               texture,
                       const ViewportImageRect& image,
                       ImVec2                    panelMin,
                       ImVec2                    panelMax,
                       bool                      cameraPicture)
    {
        if (image.Letterboxed)
            ImGui::GetWindowDrawList()->AddRectFilled(panelMin, panelMax, IM_COL32(0, 0, 0, 255));
        ImGui::SetCursorScreenPos({image.Position.x, image.Position.y});
        // A solo camera can return a published texture instead of the screen target.
        if (cameraPicture)
            ImGui::Image(texture, {image.Size.x, image.Size.y});
        else
            ImGui::Image(texture, {image.Size.x, image.Size.y}, ImVec2(0, 1), ImVec2(1, 0));
        return ImGui::IsItemHovered();
    }

    bool FocusGameImage(bool overImage)
    {
        if (!overImage || !(ImGui::IsMouseClicked(0) || ImGui::IsMouseClicked(1) || ImGui::IsMouseClicked(2)))
            return false;
        ImGui::SetWindowFocus();
        return true;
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

    bool PlayWindow::OwnsViewport(const ImGuiViewport* viewport)
    {
        const auto*        owner  = viewport ? static_cast<const ImGuiViewportP*>(viewport) : nullptr;
        const ImGuiWindow* window = owner ? owner->Window : nullptr;
        return window && window->ID == ImHashStr(WindowName);
    }

    bool PlayWindow::Draw(const Renderer& render)
    {
        if (!m_Open)
            return true;
        // A platform window of its own without the OS's decoration: the Kans3D titlebar on top, the game below it
        // at the chosen size. It never docks (as in Unreal).
        ImGuiWindowClass windowClass;
        windowClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge | ImGuiViewportFlags_NoDecoration;
        ImGui::SetNextWindowClass(&windowClass);
        const float  band = Titlebar::BandHeight();
        const ImVec2 size {float(m_Placement.Size.x), float(m_Placement.Size.y) + band};
        const ImGuiIO& io = ImGui::GetIO();
        if (m_Appearing)
        {
            ImGui::SetNextWindowPos({float(m_Placement.Position.x), float(m_Placement.Position.y)});
            ImGui::SetNextWindowFocus();
            m_Appearing = false;
            m_Moving    = false;
        }
        else if (m_Moving)
            ImGui::SetNextWindowPos({io.MousePos.x - m_Grab.x, io.MousePos.y - m_Grab.y});
        // Maximized, the OS sizes the window; the game keeps its size, fitted into the larger area.
        const bool maximized = m_Viewport && PlatformWindowFrames::IsMaximized(m_Viewport);
        if (!maximized)
            ImGui::SetNextWindowSize(size);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, {1, 1});
        bool              open    = true;
        const std::string caption = m_Subtitle.empty() ? std::string("Play") : "Play  \xC2\xB7  " + m_Subtitle;
        const std::string title   = caption + WindowName;
        const bool        shown   = ImGui::Begin(title.c_str(),
                                        &open,
                                        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking |
                                            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                                            ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar(4);
        m_Hovered = false;
        if (shown)
        {
            m_Viewport            = ImGui::GetWindowViewport();
            const ImVec2 min      = ImGui::GetWindowPos();
            const ImVec2 extent   = ImGui::GetWindowSize();
            const bool   owned    = m_Viewport && m_Viewport != ImGui::GetMainViewport();
            const bool   native   = owned && PlatformWindowFrames::HasNativeFrame(m_Viewport);

            ImGui::SetCursorScreenPos(min);
            const auto clicked = DrawWindowTitlebar(m_Titlebar,
                                                    caption.c_str(),
                                                    maximized,
                                                    native ? PlatformWindowFrames::GetButtonState(m_Viewport) : TitlebarButtonState {},
                                                    band,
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
                m_Grab   = {io.MousePos.x - min.x, io.MousePos.y - min.y};
            }
            if (!io.MouseDown[ImGuiMouseButton_Left])
                m_Moving = false;

            // The game: exactly the chosen size below the titlebar (fitted, keeping its shape, when maximized).
            const ImVec2 body {min.x, min.y + band};
            const ImVec2 area {extent.x, std::max(1.0f, extent.y - band)};
            m_Image               = FitViewportImage({body.x, body.y},
                                       {area.x, area.y},
                                       float(m_Placement.Size.x) / float(m_Placement.Size.y));
            m_Rendered            = m_Placement.Size;
            const ImTextureID out = render ? render(m_Rendered) : ImTextureID {};
            m_Hovered             = DrawGameImage(out, m_Image, body, {body.x + area.x, body.y + area.y});
        }
        FocusGameImage(m_Hovered);
        m_Focused = shown && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        CaptureGameKeyboard(m_Keyboard, m_Focused);
        ImGui::End();
        if (!open)
        {
            Close();
            return false;
        }
        return true;
    }

    void CaptureGameKeyboard(UIInputState& input, bool focused)
    {
        // ImGui's platform backend receives this OS window's keys and characters; the editor's own
        // events come from the main window only.
        if (!focused)
        {
            // Focus went elsewhere: whatever is held comes up (the game must not see it stuck down).
            for (const KeyCode key : input.Keys)
                input.KeyUp.insert(key);
            input.Keys.clear();
            input.Shift = input.Control = input.Alt = input.Super = false;
            return;
        }
        for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k)
        {
            const auto code = GameKeyCode(ImGuiKey(k));
            if (!code)
                continue;
            if (ImGui::IsKeyPressed(ImGuiKey(k), false))
            {
                input.KeyDown.insert(*code);
                input.Keys.insert(*code);
            }
            if (ImGui::IsKeyReleased(ImGuiKey(k)))
            {
                input.KeyUp.insert(*code);
                input.Keys.erase(*code);
            }
        }
        const ImGuiIO& io = ImGui::GetIO();
        // The processed events retain GLFW's full scalar even with 16-bit ImWchar.
        for (const auto& event : ImGui::GetCurrentContext()->InputEventsTrail)
        {
            if (event.Type != ImGuiInputEventType_Text)
                continue;
            const char32_t c = event.Text.Char;
            if (c <= 0x10ffff && !(c >= 0xd800 && c <= 0xdfff))
                input.Typed += c;
        }
        input.Shift   = io.KeyShift;
        input.Control = io.KeyCtrl;
        input.Alt     = io.KeyAlt;
        input.Super   = io.KeySuper;
    }

    void PlayWindow::GameInput(UIInputState& input)
    {
        GameImageInput(m_Hovered, input);
        input.GameFocused = m_Focused;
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
