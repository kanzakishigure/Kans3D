#pragma once
#include "Kans3D/Renderer/2D/SpriteBatch.h"

namespace Kans
{
    struct RenderFrame;
    class Entity;
    // The view camera, or the scene camera when previewing in the editor.
    KANS_API Entity GetRenderFeatureCamera(const RenderFrame& frame);
    // Access the same target without initializing SpriteBatch or requiring its shaders.
    KANS_API std::shared_ptr<RenderHardware::Device>
    GetRenderFeatureDevice(RenderFrame& frame, RenderHardware::RenderingDesc* target = nullptr);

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
