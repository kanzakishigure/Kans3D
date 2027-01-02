#include "kspch.h"
#include "ShaderVariant.h"
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Asset/Product/ShaderProduct.h"
#include "Kans3D/Asset/Runtime/EngineShaderEnvironment.h"
#include "Kans3D/Renderer/Lighting/Fog.h"
#include "Kans3D/Renderer/Shading/Material/DepthNormals.h"
#include "ShaderLibrary.h"

namespace Kans
{
    std::vector<ShaderVariantDesc> SurfaceVariants(const SurfaceOutputs& outputs, const MaterialRenderState& render)
    {
        std::vector<ShaderVariantDesc> result;
        if (outputs.Temporal)
        {
            // Only additive, transparent and opaque coverage have distinct mask equations.
            auto alpha = render.AlphaMode;
            if (render.TemporalResponse == MaterialTemporalResponse::Reactive || !IsTransparentMaterial(alpha))
                alpha = MaterialAlphaMode::Opaque;
            else if (alpha != MaterialAlphaMode::Additive)
                alpha = MaterialAlphaMode::Blend;
            result.push_back({ShaderOperation::Temporal, 0, outputs.LastLocation, alpha, render.TemporalResponse});
        }
        if (outputs.Invalidate && !outputs.Extra)
            result.push_back({ShaderOperation::Invalidate, 0, outputs.LastLocation - uint32_t(outputs.Temporal)});
        if (outputs.Fog)
        {
            auto alpha = render.AlphaMode;
            if (outputs.Extra && outputs.Extra->Blend)
            {
                if (outputs.Extra->DestinationColor == ShaderBlendFactor::One)
                    alpha = MaterialAlphaMode::Additive;
                else if (outputs.Extra->SourceColor == ShaderBlendFactor::One)
                    alpha = MaterialAlphaMode::Premultiplied;
            }
            if (alpha != MaterialAlphaMode::Premultiplied && alpha != MaterialAlphaMode::Additive)
                alpha = MaterialAlphaMode::Opaque;
            const uint32_t flags = (outputs.Space == ShaderOutputSpace::Display ? 256u : 0u) |
                                   (outputs.Deferred ? 512u : 0u) | (outputs.Scatter ? 1024u : 0u);
            result.push_back({ShaderOperation::Fog, flags, 0, alpha});
        }
        return result;
    }

    ShaderProgramCode ApplySurfaceVariants(ShaderProgramCode code, const std::vector<ShaderVariantDesc>& variants)
    {
        for (const auto& variant : variants)
        {
            if (auto library = GetShaderLibrary())
            {
                code = LookupFragment(*library,
                                      code,
                                      variant,
                                      variant.Operation == ShaderOperation::Fog      ? "fog" :
                                      variant.Operation == ShaderOperation::Temporal ? "temporal" :
                                                                                       "normal invalidation")
                           .Code;
                continue;
            }
#ifdef KANS_COOKED_PLAYER
            throw std::logic_error("A shader library is required");
#else
            std::variant<ShaderData, AssetError> result;
            switch (variant.Operation)
            {
                case ShaderOperation::Temporal: {
                    MaterialRenderState render;
                    render.AlphaMode        = variant.Alpha;
                    render.TemporalResponse = variant.Response;
                    result                  = MakeTemporalMaskShader(code, variant.Location, render);
                    break;
                }
                case ShaderOperation::Invalidate:
                    result = MakePrepassInvalidationShader(code, variant.Location);
                    break;
                case ShaderOperation::Fog:
                    result = MakeFogShader(code, variant.Argument | uint32_t(variant.Alpha));
                    break;
                default:
                    throw std::logic_error("Unexpected surface output operation");
            }
            if (auto error = std::get_if<AssetError>(&result))
                throw std::runtime_error(error->Message);
            code = std::move(std::get<ShaderData>(result).Code);
#endif
        }
        return code;
    }

    std::string ShaderVariantKey(const ShaderProgramCode& input, const ShaderVariantDesc& variant)
    {
        std::vector<std::byte> bytes;
        auto                   number = [&](uint64_t value) {
            for (unsigned shift = 0; shift < 64; shift += 8)
                bytes.push_back(std::byte(value >> shift));
        };
        for (char c : GetEngineShaderDigest())
            bytes.push_back(std::byte(c));
        number(ShaderProductVersion);
        number(ShaderKeyABI);
        number(uint32_t(variant.Operation));
        number(variant.Argument);
        number(variant.Location);
        number(uint32_t(variant.Alpha));
        number(uint32_t(variant.Response));
        for (const auto& module : input.Modules)
        {
            number(uint32_t(module.Stage));
            number(module.EntryPoint.size());
            for (char c : module.EntryPoint)
                bytes.push_back(std::byte(c));
            // Package modules can omit debug instructions. Variant selection
            // still uses the original compiler output, including during chained transforms.
            const auto* source = module.Words.SourceDigest();
            const auto  digest =
                source ? *source : ComputeContentDigest(module.Words.data(), module.Words.size() * sizeof(uint32_t));
            for (char c : digest)
                bytes.push_back(std::byte(c));
        }
        return ComputeContentDigest(bytes);
    }
} // namespace Kans
