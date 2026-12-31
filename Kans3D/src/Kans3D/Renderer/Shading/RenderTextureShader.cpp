#include "kspch.h"
#include "RenderTextureShader.h"
#include <shaderc/shaderc.hpp>
#include "Kans3D/Asset/Runtime/EngineShaderText.h"
#include "Kans3D/Asset/Runtime/RuntimeShaderCache.h"
#include "Kans3D/Core/Debug/ApplicationFrameProfile.h"
#include "Library/ShaderLibrary.h"
namespace Kans
{
    std::variant<ShaderData, AssetError> RenderTextureProgram(const ShaderData& source)
    {
        if (source.Domain == ShaderDomain::UI)
            return AssetError {AssetErrorCode::InvalidData, "UI materials cannot render into render textures"};
        ShaderData data;
        data.DebugName   = source.DebugName + "/RenderTexture";
        data.OutputSpace = source.OutputSpace;

        const auto& code = source.RenderTextureCode.Modules.empty() ? source.Code : source.RenderTextureCode;
        for (const auto& m : code.Modules)
            if (m.Stage == ShaderProductStage::Fragment)
                data.Code.Modules.push_back(m);
        auto inspected = InspectShaderProgram(data.Code);
        if (auto* e = std::get_if<AssetError>(&inspected))
            return *e;
        const auto resources = MaterialShaderResources(std::get<std::vector<ShaderStageReflection>>(inspected));
        for (const auto& [name, role] : source.TextureFallbacks)
            if (std::any_of(
                    resources.begin(), resources.end(), [&name = name](const auto& b) { return b.Name == name; }))
                data.TextureFallbacks.emplace(name, role);
        if (auto library = GetShaderLibrary())
        {
            data.Code = LookupShader(*library,
                                     ShaderVariantKey(data.Code, {ShaderOperation::RenderTexture}),
                                     source.DebugName,
                                     "render texture")
                            .Code;
            return data;
        }
#ifdef KANS_COOKED_PLAYER
        throw std::logic_error("A shader library is required");
#else
        std::string vertex = ShaderText::RenderTextureVertexPrefix;
        std::string assignments;
        for (const auto& stage : std::get<std::vector<ShaderStageReflection>>(inspected))
            for (const auto& input : stage.Inputs)
            {
                if (input.Columns != 1)
                    return AssetError {AssetErrorCode::NotImplemented, "RenderTexture matrix varyings are unsupported"};
                const auto type = input.Components == 1 ? (input.Scalar == ShaderInterfaceScalar::Float  ? "float" :
                                                           input.Scalar == ShaderInterfaceScalar::Signed ? "int" :
                                                                                                           "uint") :
                                                          (input.Scalar == ShaderInterfaceScalar::Float  ? "vec" :
                                                           input.Scalar == ShaderInterfaceScalar::Signed ? "ivec" :
                                                                                                           "uvec") +
                                                              std::to_string(input.Components);
                const auto name = "rt_" + std::to_string(input.Location);
                vertex += "layout(location=" + std::to_string(input.Location) + ") " +
                          (input.Scalar == ShaderInterfaceScalar::Float ? "" : "flat ") + "out " + type + " " + name +
                          ";\n";
                const auto value = input.Scalar != ShaderInterfaceScalar::Float ? type + "(0)" :
                                   input.Components == 2                        ? "uv" :
                                   input.Components == 3                        ? "vec3(uv,0)" :
                                   input.Components == 4                        ? "vec4(1)" :
                                                                                  "0.0";
                assignments += name + "=" + value + ";\n";
            }
        vertex += std::string(ShaderText::RenderTextureVertexMain) + assignments + ShaderText::RenderTextureVertexEnd;
        auto compiled = CompileRuntimeShader(vertex, shaderc_vertex_shader, "RenderTexture.vert");
        if (compiled.Words.empty())
            return AssetError {AssetErrorCode::InvalidData, compiled.Error};
        data.Code.Modules.insert(data.Code.Modules.begin(),
                                 {ShaderProductStage::Vertex, "main", std::move(compiled.Words)});
        return data;
#endif
    }

    std::variant<GpuShader, AssetError> MakeRenderTextureShader(const ShaderData&                       source,
                                                                std::shared_ptr<RenderHardware::Device> device)
    {
        auto result = RenderTextureProgram(source);
        if (auto error = std::get_if<AssetError>(&result))
            return *error;
        return GpuShader::Create(std::get<ShaderData>(result), std::move(device));
    }
} // namespace Kans
