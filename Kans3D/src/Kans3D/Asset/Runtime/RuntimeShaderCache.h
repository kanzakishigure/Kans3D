#pragma once
#include <string>
#include <string_view>
#include <vector>
#include <shaderc/shaderc.hpp>

namespace Kans
{
    struct RuntimeShaderCompilation
    {
        std::vector<uint32_t> Words;
        std::string           Error;
    };

    RuntimeShaderCompilation CompileRuntimeShader(std::string_view    source,
                                                  shaderc_shader_kind kind,
                                                  const char*         name,
                                                  std::string_view    profileName = {});
    RuntimeShaderCompilation CompileRuntimeShader(std::string_view               source,
                                                  shaderc_shader_kind            kind,
                                                  const char*                    name,
                                                  std::string_view               profileName,
                                                  const shaderc::CompileOptions& options,
                                                  std::string_view               optionsKey,
                                                  std::string_view               includesKey);
} // namespace Kans
