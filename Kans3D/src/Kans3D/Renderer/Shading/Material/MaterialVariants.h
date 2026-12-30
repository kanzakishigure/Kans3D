#pragma once
#include "Kans3D/Renderer/Shading/Library/ShaderVariant.h"

namespace Kans
{
    // Only the sprite and ribbon paths have a volumetric lighting layout.
    struct ParticleVariant
    {
        bool              Mesh, Ribbon, Volume;
        ShaderVariantDesc Selection() const
        {
            return {ShaderOperation::Particle, uint32_t(Mesh) | (uint32_t(Ribbon) << 1) | (uint32_t(Volume) << 2)};
        }
    };
    inline constexpr ParticleVariant ParticleVariants[] = {{false, false, false},
                                                           {true, false, false},
                                                           {false, true, false},
                                                           {false, false, true},
                                                           {false, true, true}};

    // The texture table is indexed by the instance stream.
    struct ScatteringVariant
    {
        bool              Instanced, Bindless;
        ShaderVariantDesc Selection() const
        {
            return {ShaderOperation::Scatter, uint32_t(Instanced) | (uint32_t(Bindless) << 1)};
        }
    };
    inline constexpr ScatteringVariant ScatteringVariants[] = {{false, false}, {true, false}, {true, true}};

    struct StandardVariant
    {
        bool              Particle, Volume;
        ShaderVariantDesc Selection(ShaderOperation operation) const
        {
            return {operation, Particle ? Volume ? 2u : 1u : 0u};
        }
    };
    inline constexpr StandardVariant StandardVariants[] = {{false, false}, {true, false}, {true, true}};

    struct BindlessVariant
    {
        bool              Depth, Reflections;
        ShaderVariantDesc Selection() const { return {ShaderOperation::Bindless, Depth ? Reflections ? 2u : 1u : 0u}; }
    };
    inline constexpr BindlessVariant BindlessVariants[] = {{false, false}, {true, false}, {true, true}};
} // namespace Kans
