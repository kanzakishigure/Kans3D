#pragma once
#include "Kans3D/RHI/RHI.h"
namespace Kans
{
    RenderHardware::BindGroupLayoutDesc ParticleLayoutDescription(bool volume);
    RenderHardware::BindGroupLayoutDesc FogLayoutDescription();
    // Stencil draws prefer the first enabled depth pass, then the first enabled shadow pass.
    template<class Passes>
    size_t CustomDepthPass(const Passes& passes, const std::vector<std::string>& disabled)
    {
        for (const auto* tag : {"DepthOnly", "ShadowCaster"})
            for (size_t i = 0; i < passes.size(); ++i)
                if (passes[i].Tag == tag &&
                    std::find(disabled.begin(), disabled.end(), passes[i].Name) == disabled.end())
                    return i;
        return SIZE_MAX;
    }

    struct MaterialPassData;
    struct ShaderPassState;
    void ConfigureHalfResolutionParticle(MaterialPassData& data);
    void ConfigureMaterialPipeline(RenderHardware::PipelineDesc& pipeline,
                                   const MaterialPassData&       data,
                                   const ShaderPassState*        extraPass);
} // namespace Kans
