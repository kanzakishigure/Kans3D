#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Renderer/View/RenderView.h"

namespace Kans
{
    // Apply the view's billboard and pixel placement before comparing displayed centres.
    KANS_API glm::mat4 PlaceSprite(ViewSprite& sprite, const RenderView& view);
}
