#pragma once
#include "Kans3D/Renderer/2D/SpriteBatch.h"

namespace Kans
{
    struct RenderFrame;

    // Borrow the renderer's batch for the current graph pass. The frame and
    // its output belong to the host and must not be kept after the pass.
    struct RenderFeatureOutput
    {
        SpriteBatch&                            Sprites;
        std::shared_ptr<RenderHardware::Device> Device;
        RenderHardware::RenderingDesc           Target;
    };
    KANS_API RenderFeatureOutput GetRenderFeatureOutput(RenderFrame& frame);
} // namespace Kans
