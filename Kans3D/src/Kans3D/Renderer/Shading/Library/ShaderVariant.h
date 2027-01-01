#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Asset/Runtime/ModelData.h"
#include "Kans3D/Asset/Runtime/ShaderData.h"

namespace Kans
{
    inline constexpr uint32_t ShaderKeyABI = 3;
    enum class ShaderOperation : uint32_t
    {
        Original,
        Graphics,
        Compute,
        Standard,
        Smoke,
        Skin,
        DeformedShadow,
        Particle,
        DepthNormals,
        Bindless,
        Scatter,
        Temporal,
        Invalidate,
        DepthOnly,
        Fog,
        Instances,
        RenderTexture,
        Video,
        Ray,
        Beam
    };

    struct ShaderVariantDesc
    {
        ShaderOperation          Operation;
        uint32_t                 Argument = 0, Location = 0;
        MaterialAlphaMode        Alpha    = MaterialAlphaMode::Opaque;
        MaterialTemporalResponse Response = MaterialTemporalResponse::Default;
    };

    struct SurfaceOutputs
    {
        uint32_t               LastLocation;
        bool                   Temporal, Invalidate, Fog, Deferred, Scatter;
        ShaderOutputSpace      Space;
        const ShaderPassState* Extra = nullptr;
    };

    std::vector<ShaderVariantDesc> SurfaceVariants(const SurfaceOutputs& outputs, const MaterialRenderState& render);
    ShaderProgramCode ApplySurfaceVariants(ShaderProgramCode code, const std::vector<ShaderVariantDesc>& variants);
    bool              PatchInstanceModule(ShaderModuleCode& module);
    KANS_API std::string ShaderVariantKey(const ShaderProgramCode& input, const ShaderVariantDesc& variant);
} // namespace Kans
