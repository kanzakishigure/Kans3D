#pragma once
#include "Kans3D/Renderer/ImmediatePassState.h"

namespace Kans
{
    void ConfigureSpritePipeline(RenderHardware::PipelineDesc& desc, const ImmediatePassState& state);
    void ConfigureTextPipeline(RenderHardware::PipelineDesc& desc,
                               bool                          shadow,
                               bool                          point,
                               bool                          doubleSided,
                               bool                          alwaysOnTop);
} // namespace Kans
