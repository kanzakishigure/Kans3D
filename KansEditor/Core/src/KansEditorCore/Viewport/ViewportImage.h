#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Renderer/Camera/Picture.h"
#include <glm/glm.hpp>

namespace Kans
{
    // Where a viewport's image goes in its panel: the whole panel, or (a camera constraining its
    // aspect ratio) the largest rectangle of that aspect centred in it, with black bars around it.
    struct ViewportImageRect
    {
        glm::vec2 Position {0.0f};
        glm::vec2 Size {1.0f};
        bool      Letterboxed = false;
        bool      Contains(glm::vec2 point) const
        {
            return point.x >= Position.x && point.y >= Position.y && point.x < Position.x + Size.x &&
                   point.y < Position.y + Size.y;
        }
    };
    // `aspect` is width / height; 0 (or less) follows the panel.
    inline float GameImageAspect(PictureMode mode, float aspect) { return mode == PictureMode::Window ? aspect : 0.f; }
    KANS_EDITOR_API ViewportImageRect FitViewportImage(glm::vec2 panelPosition, glm::vec2 panelSize, float aspect);

    // What the docked viewport looks through.
    struct ViewportCameraState
    {
        bool Playing            = false;
        bool EditorCameraInPlay = false; // The toolbar's "Editor camera while playing".
        bool GameInOwnWindow    = false; // Play runs in a New Editor Window.
        bool GameView           = false;
        bool PreviewSceneCamera = false; // A timeline preview looks through its camera.
        bool SceneHasCamera     = false;
    };
    // True: the scene's primary camera; false: the editor camera.
    KANS_EDITOR_API bool ShowsSceneCamera(const ViewportCameraState& state);
} // namespace Kans
