#pragma once
#include "Kans3D/Asset/Runtime/ShaderData.h"
namespace Kans
{
    inline constexpr uint32_t ShaderProductVersion = 11;

    void AppendShaderModules(std::vector<std::byte>& bytes, const ShaderProgramCode& code, uint32_t version);

    std::variant<std::vector<std::byte>, AssetError>
    EncodeShaderProduct(const ShaderProgramCode&                   code,
                        const ShaderParameterDefaults&             defaults      = {},
                        const ShaderParameterHints&                hints         = {},
                        const ShaderTextureFallbacks&              fallbacks     = {},
                        const std::vector<MaterialParameterGroup>& groups        = {},
                        const std::vector<ShaderPass>&             passes        = {},
                        ShaderOutputSpace                          outputSpace   = ShaderOutputSpace::Display,
                        ShaderDomain                               domain        = ShaderDomain::Surface,
                        PostProcessStage                           postStage     = PostProcessStage::BeforeToneMap,
                        const ShaderProgramCode&                   renderTexture = {},
                        bool hasSurface = false, const std::string& warning = {}, const std::string& hitSource = {});
    std::variant<ShaderData, AssetError>             DecodeShaderProduct(const std::byte* bytes, size_t size);
} // namespace Kans
