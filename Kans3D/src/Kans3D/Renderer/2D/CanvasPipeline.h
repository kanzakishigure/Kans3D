#pragma once
#include "Kans3D/Renderer/Passes/ImmediatePassState.h"

namespace Kans
{
    // Bit zero belongs to selection outlines. Rebuild only the mask bit for the current scope.
    inline void ConfigureMaskWrite(RenderHardware::PipelineDesc& desc, uint32_t reference)
    {
        auto& stencil           = desc.DepthStencil;
        stencil.DepthTest       = false;
        stencil.StencilTest     = true;
        stencil.Front.WriteMask = 2;
        stencil.Front.Reference = reference;
        stencil.Front.Pass      = RenderHardware::StencilOp::Replace;
        stencil.Back            = stencil.Front;
    }

    inline void ConfigureMaskTest(RenderHardware::PipelineDesc& desc, int interaction)
    {
        if (!interaction)
            return;
        auto& stencil           = desc.DepthStencil;
        stencil.StencilTest     = true;
        stencil.Front           = {};
        stencil.Front.Compare   = RenderHardware::CompareOp::Equal;
        stencil.Front.ReadMask  = 2;
        stencil.Front.WriteMask = 0;
        stencil.Front.Reference = interaction == 1 ? 2 : 0;
        stencil.Back            = stencil.Front;
    }
    void ConfigureSpritePipeline(RenderHardware::PipelineDesc& desc, const ImmediatePassState& state);
    void ConfigureTextPipeline(RenderHardware::PipelineDesc& desc,
                               bool                          shadow,
                               bool                          point,
                               bool                          doubleSided,
                               bool                          alwaysOnTop);
} // namespace Kans
