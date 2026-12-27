#pragma once
#include "GpuShader.h"
namespace Kans
{
    std::variant<ShaderData, AssetError> RenderTextureProgram(const ShaderData& source);
    std::variant<GpuShader, AssetError> MakeRenderTextureShader(const ShaderData&,
                                                                std::shared_ptr<RenderHardware::Device>);
}
