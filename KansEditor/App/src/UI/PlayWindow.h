#pragma once
#include <imgui.h>
#include <cstdint>
#include <functional>
#include <ostream> // Kans3D/UI/UIInput.h reaches KeyCodes.h, which streams codes without including it.
#include <glm/glm.hpp>
#include "Kans3D/UI/UIInput.h"
#include "KansEditorCore/EditorPreferences.h"
#include "KansEditorCore/ViewportImage.h"

namespace Kans
{
    // The game image as the viewport and the Play window show it: black bars over the panel outside
    // the image rectangle, the image (bottom-left origin) inside it. True when the pointer is over
    // the image itself.
    bool DrawGameImage(ImTextureID texture, const ViewportImageRect& image, ImVec2 panelMin, ImVec2 panelMax);
    // The game's pointer input: presses and the wheel only over the image; releases anywhere, so a
    // drag can end outside it.
    void GameImageInput(bool overImage, UIInputState& input);
    // The image's screen rectangle and the scale from it to the `pixels` the game renders.
    UIViewport GameImageViewport(const ViewportImageRect& image, glm::uvec2 pixels);

    // Play in a New Editor Window: the game view in an OS window of its own (an ImGui platform
    // window that never merges into the editor's) whose client area is the chosen size, rendered
    // at exactly that size. Closing the window ends Play (Draw returns false).
    class PlayWindow
    {
    public:
        static constexpr const char* WindowName = "###KansPlayWindow";
        // Renders the game at `size` and returns its image.
        using Renderer = std::function<ImTextureID(glm::uvec2 size)>;

        void Open(const PlayWindowPlacement& placement);
        void Close();
        bool IsOpen() const { return m_Open; }
        // Draws the window (nothing while closed); false when its close button closed it this frame.
        bool Draw(const Renderer& render);

        const PlayWindowPlacement& GetPlacement() const { return m_Placement; }
        // The size the game last rendered at (0 x 0 before the first frame).
        glm::uvec2     GetRenderedSize() const { return m_Rendered; }
        ImGuiViewport* GetViewport() const { return m_Viewport; }
        bool           IsFocused() const { return m_Focused; }
        UIViewport     GameViewport() const { return GameImageViewport(m_Image, m_Rendered); }
        void           GameInput(UIInputState& input) const;

    private:
        bool                m_Open = false, m_Appearing = false, m_Hovered = false, m_Focused = false;
        PlayWindowPlacement m_Placement;
        glm::uvec2          m_Rendered {0, 0};
        ViewportImageRect   m_Image;
        ImGuiViewport*      m_Viewport = nullptr;
    };
} // namespace Kans
