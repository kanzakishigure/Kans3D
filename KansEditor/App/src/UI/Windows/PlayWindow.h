#pragma once
#include <imgui.h>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <ostream> // Kans3D/UI/UIInput.h reaches KeyCodes.h, which streams codes without including it.
#include <glm/glm.hpp>
#include "Kans3D/UI/UIInput.h"
#include "KansEditorCore/Workspace/EditorPreferences.h"
#include "KansEditorCore/Viewport/ViewportImage.h"
#include "Titlebar.h"

namespace Kans
{
    // Letterbox the image and return whether the pointer is over the image itself.
    bool DrawGameImage(ImTextureID               texture,
                       const ViewportImageRect& image,
                       ImVec2                    panelMin,
                       ImVec2                    panelMax,
                       bool                      cameraPicture = false);
    bool FocusGameImage(bool overImage);
    // The game's pointer input: presses and the wheel only over the image; releases anywhere, so a
    // drag can end outside it.
    void GameImageInput(bool overImage, UIInputState& input);
    // ImGui receives keys and characters for platform windows outside the main window.
    void CaptureGameKeyboard(UIInputState& input, bool focused);
    // The image's screen rectangle and the scale from it to the `pixels` the game renders.
    UIViewport GameImageViewport(const ViewportImageRect& image, glm::uvec2 pixels);

    // Play in a New Editor Window: the game view in an OS window of its own (an ImGui platform
    // window that never merges into the editor's and never docks) with the Kans3D titlebar, whose
    // client area below the titlebar is the chosen size, rendered at exactly that size. Closing the
    // window ends Play (Draw returns false).
    // The engine's key for an ImGui key (none for keys the game does not see).
    std::optional<KeyCode> GameKeyCode(ImGuiKey key);

    class PlayWindow
    {
    public:
        static constexpr const char* WindowName = "###KansPlayWindow";
        // Renders the game at `size` and returns its image.
        using Renderer = std::function<ImTextureID(glm::uvec2 size)>;

        // Whether the viewport is the Play window's OS window.
        static bool OwnsViewport(const ImGuiViewport* viewport);

        void Open(const PlayWindowPlacement& placement);
        // Named in the titlebar after "Play" (the project and the scene).
        void SetSubtitle(const std::string& subtitle) { m_Subtitle = subtitle; }
        void Close();
        bool IsOpen() const { return m_Open; }
        // Draws the window (nothing while closed); false when its close button closed it this frame.
        bool Draw(const Renderer& render);

        const PlayWindowPlacement& GetPlacement() const { return m_Placement; }
        // The size the game last rendered at (0 x 0 before the first frame).
        glm::uvec2     GetRenderedSize() const { return m_Rendered; }
        ImGuiViewport* GetViewport() const { return m_Viewport; }
        // The game image in screen pixels (below the titlebar).
        const ViewportImageRect& GetImage() const { return m_Image; }
        const Titlebar&          GetTitlebar() const { return m_Titlebar; }
        bool           IsFocused() const { return m_Focused; }
        bool                     IsHovered() const { return m_Hovered; }
        UIViewport     GameViewport() const { return GameImageViewport(m_Image, m_Rendered); }
        // The pointer over the image, and the keys and text typed while the window had focus since the
        // last call (the game's keyboard input when it plays here; the OS sends them to this window).
        void GameInput(UIInputState& input);

    private:
        UIInputState m_Keyboard; // Keys held, and this window's key edges and text not yet delivered.
        bool                m_Open = false, m_Appearing = false, m_Hovered = false, m_Focused = false;
        PlayWindowPlacement m_Placement;
        glm::uvec2          m_Rendered {0, 0};
        ViewportImageRect   m_Image;
        ImGuiViewport*      m_Viewport = nullptr;
        Titlebar            m_Titlebar;
        std::string         m_Subtitle;
        bool                m_Moving = false; // Dragged by the titlebar's blank area (without the native frame).
        ImVec2              m_Grab {};
    };
} // namespace Kans
