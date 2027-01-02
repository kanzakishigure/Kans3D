#include "KansEditorCore/Viewport/ViewportImage.h"
#include <algorithm>
#include <cmath>

namespace Kans
{
    ViewportImageRect FitViewportImage(glm::vec2 panelPosition, glm::vec2 panelSize, float aspect)
    {
        ViewportImageRect rect;
        rect.Position = panelPosition;
        rect.Size     = glm::max(panelSize, glm::vec2(1.0f));
        if (!(aspect > 0.0f) || !std::isfinite(aspect))
            return rect;
        // The largest rectangle of the camera's aspect inside the panel, centred (whole pixels).
        glm::vec2 size = rect.Size.x / rect.Size.y > aspect ? glm::vec2(rect.Size.y * aspect, rect.Size.y) :
                                                              glm::vec2(rect.Size.x, rect.Size.x / aspect);
        size             = glm::max(glm::floor(size + 0.5f), glm::vec2(1.0f));
        rect.Letterboxed = size != rect.Size;
        rect.Position    = panelPosition + glm::floor((rect.Size - size) * 0.5f);
        rect.Size        = size;
        return rect;
    }

    bool ShowsSceneCamera(const ViewportCameraState& state)
    {
        // Without a primary camera the editor view shows. Play in its own window leaves the docked
        // viewport on the editor camera; a timeline preview looks through its camera in edit mode.
        const bool playingHere = state.Playing && !state.EditorCameraInPlay && !state.GameInOwnWindow;
        return (playingHere || state.PreviewSceneCamera || (!state.Playing && state.GameView)) && state.SceneHasCamera;
    }
} // namespace Kans
