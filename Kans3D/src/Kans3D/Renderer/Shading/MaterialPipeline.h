#pragma once
#include "Kans3D/RHI/RHI.h"
namespace Kans
{
    RenderHardware::BindGroupLayoutDesc ParticleLayoutDescription(bool volume);
    RenderHardware::BindGroupLayoutDesc FogLayoutDescription();
    struct MaterialPassData;
    struct ShaderPassState;
    void ConfigureMaterialPipeline(RenderHardware::PipelineDesc& pipeline,
                                   const MaterialPassData&       data,
                                   const ShaderPassState*        extraPass);
} // namespace Kans
