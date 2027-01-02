#include "kspch.h"
#include "RuntimeShaderCache.h"
#include <cstring>
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Asset/Runtime/ShaderCompileCounter.h"
#include "Kans3D/Renderer/Shading/Library/ShaderLibrary.h"
#include "Kans3D/Core/Debug/ApplicationFrameProfile.h"
#include "Kans3D/Core/FileSystem/UserCache.h"
#include "EngineShaderEnvironment.h"

namespace Kans
{
    namespace
    {
        constexpr size_t MaximumShaderBytes = 4 * 1024 * 1024;
    }

    RuntimeShaderCompilation CompileRuntimeShader(std::string_view    source,
                                                  shaderc_shader_kind kind,
                                                  const char*         name,
                                                  std::string_view    profileName)
    {
        if (GetShaderLibrary())
            return {{}, "Runtime shader compilation is disabled with a shader library"};
        shaderc::CompileOptions options;
        options.SetTargetEnvironment(shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
        options.SetTargetSpirv(shaderc_spirv_version_1_5);
        return CompileRuntimeShader(source, kind, name, profileName, options, "vulkan1.2", {});
    }

    RuntimeShaderCompilation CompileRuntimeShader(std::string_view               source,
                                                  shaderc_shader_kind            kind,
                                                  const char*                    name,
                                                  std::string_view               profileName,
                                                  const shaderc::CompileOptions& options,
                                                  std::string_view               optionsKey,
                                                  std::string_view               includesKey)
    {
        if (GetShaderLibrary())
            return {{}, "Runtime shader compilation is disabled with a shader library"};
        std::filesystem::path entry;
        if (const auto directory = GetUserCacheDirectory(); !directory.empty())
        {
            unsigned spvVersion = 0, spvRevision = 0;
            shaderc_get_spv_version(&spvVersion, &spvRevision);
            ContentHasher          key;
            const auto             append = [&](std::string_view value) {
                const auto  length = std::to_string(value.size()) + ":";
                key.Update(length.data(), length.size());
                key.Update(value.data(), value.size());
            };
            append("shaderc-glsl-spirv-v1");
            append(std::to_string(spvVersion));
            append(std::to_string(spvRevision));
            append(GetEngineShaderDigest());
            append(std::to_string(kind));
            append(name);
            append(optionsKey);
            append(includesKey);
            append(source);
            entry = directory / "spirv" / (key.Finish() + ".bin");
            if (const auto cached = ReadUserCacheEntry(entry, MaximumShaderBytes);
                cached && cached->size() >= 5 * sizeof(uint32_t) && cached->size() % sizeof(uint32_t) == 0)
            {
                RuntimeShaderCompilation result;
                result.Words.resize(cached->size() / sizeof(uint32_t));
                std::memcpy(result.Words.data(), cached->data(), cached->size());
                if (result.Words.front() == 0x07230203)
                    return result;
            }
        }

        thread_local shaderc::Compiler compiler;
        const auto compiled = ProfileShaderCompile(profileName.empty() ? std::string_view(name) : profileName, [&] {
            ++ShaderCompilerCalls;
            return compiler.CompileGlslToSpv(source.data(), source.size(), kind, name, options);
        });
        if (compiled.GetCompilationStatus() != shaderc_compilation_status_success)
            return {{}, compiled.GetErrorMessage()};

        RuntimeShaderCompilation result {{compiled.cbegin(), compiled.cend()}, {}};
        const size_t             bytes = result.Words.size() * sizeof(uint32_t);
        if (!entry.empty() && bytes <= MaximumShaderBytes - 64)
        {
            const auto* first = reinterpret_cast<const std::byte*>(result.Words.data());
            WriteUserCacheEntry(entry, {first, first + bytes});
        }
        return result;
    }
} // namespace Kans
