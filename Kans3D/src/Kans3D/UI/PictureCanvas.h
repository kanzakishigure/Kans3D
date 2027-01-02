#pragma once
#include <ostream>
#include "Kans3D/Renderer/Camera/Picture.h"
#include "UIInput.h"

namespace Kans
{
    inline UIViewport PictureCanvas(const UIViewport& viewport, const PictureSettings& picture)
    {
        if (picture.Mode == PictureMode::Window || picture.UI == PictureUI::OverBars || viewport.Scale.x <= 0 ||
            viewport.Scale.y <= 0)
            return viewport;
        const auto      layout = LayoutPicture(picture, glm::uvec2(viewport.Pixels()));
        auto            canvas = viewport;
        const glm::vec2 inset(layout.Offset);
        canvas.Origin += inset / viewport.Scale;
        canvas.Size         = glm::vec2(layout.Extent) / viewport.Scale;
        const auto trailing = viewport.Pixels() - inset - glm::vec2(layout.Extent);
        canvas.SafeInsets   = glm::max(glm::vec4(0), viewport.SafeInsets - glm::vec4(inset, trailing));
        if (picture.UI == PictureUI::InPicture)
        {
            canvas.Scale /= layout.Scale();
            canvas.SafeInsets /= glm::vec4(layout.Scale(), layout.Scale());
        }
        return canvas;
    }
} // namespace Kans
