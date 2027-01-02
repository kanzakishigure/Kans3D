#pragma once
#include "Kans3D/Renderer/View/RenderView.h"

namespace Kans
{
    inline PictureLayout CameraLayout(const PictureLayout& picture, glm::uvec4 rect)
    {
        const glm::uvec2 size(rect.z, rect.w);
        const auto       origin = glm::uvec2(glm::round(picture.ToWindow(glm::vec2(rect))));
        const auto       end    = glm::uvec2(glm::round(picture.ToWindow(glm::vec2(glm::uvec2(rect) + size))));
        return {size, origin, end - origin};
    }

    // Move the orthographic view in picture pixels. Round the remainder only
    // at presentation, so each screen step is as fine as the window allows.
    inline glm::vec2 SnapPictureCamera(RenderCamera& camera, const PictureLayout& layout)
    {
        const auto& projection = camera.camera.GetProjectionMatrix();
        if (projection[2][3] != 0)
            return {};
        const auto pixels = .5f * glm::vec2(layout.Size) * glm::vec2(projection[0][0], -projection[1][1]);
        if (!pixels.x || !pixels.y)
            return {};
        const auto p = glm::vec2(camera.viewMatrix[3]) * pixels;
        camera.viewMatrix[3] += glm::vec4((glm::round(p) - p) / pixels, 0, 0);
        camera.Position = glm::vec3(glm::inverse(camera.viewMatrix)[3]);
        return glm::round((p - glm::round(p)) * layout.Scale());
    }

    // For projection and hit testing, express the final window displacement
    // as a camera translation. It has no effect on the scene transform.
    inline void PresentedCamera(RenderCamera& camera, const PictureSettings& settings, const PictureLayout& layout)
    {
        if (!settings.SnapCamera || settings.Mode == PictureMode::Window)
            return;
        const auto shift = SnapPictureCamera(camera, layout);
        if (shift == glm::vec2(0))
            return;
        const auto& projection = camera.camera.GetProjectionMatrix();
        const auto  pixels     = .5f * glm::vec2(layout.Extent) * glm::vec2(projection[0][0], -projection[1][1]);
        camera.viewMatrix[3] += glm::vec4(shift / pixels, 0, 0);
        camera.Position = glm::vec3(glm::inverse(camera.viewMatrix)[3]);
    }
} // namespace Kans
