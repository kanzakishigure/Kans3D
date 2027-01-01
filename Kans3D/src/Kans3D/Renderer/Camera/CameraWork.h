#pragma once
#include "Kans3D/Renderer/View/RenderView.h"

namespace Kans
{
    // ViewTarget layers compose into display UNORM. Only the two published texture
    // formats cross from top-left view coordinates to bottom-left asset UVs.
    inline bool CameraTextureOutput(RenderHardware::Format format)
    {
        return format == RenderHardware::Format::RGBA8Srgb || format == RenderHardware::Format::RGBA16Float;
    }

    inline unsigned CameraVariant(CameraClear clear, RenderHardware::Format format, bool erase)
    {
        const bool overlay = clear == CameraClear::Depth || clear == CameraClear::Nothing;
        if (erase)
            return overlay ? 4u : 5u;
        if (!CameraTextureOutput(format))
            return 0;
        if (format == RenderHardware::Format::RGBA8Srgb)
            return overlay ? 2u : 3u;
        return overlay ? 8u : 1u;
    }

    inline void ConfigureCameraDepth(RenderHardware::PipelineDesc& desc, uint32_t samples)
    {
        using namespace RenderHardware;
        desc.Samples                   = samples;
        desc.HasDepthStencil           = true;
        desc.DepthStencilFormat        = Format::Depth24Stencil8;
        desc.DepthStencil.DepthTest    = true;
        desc.DepthStencil.DepthWrite   = true;
        desc.DepthStencil.DepthCompare = CompareOp::Always;
        desc.Rasterizer.Cull           = CullMode::None;
    }

    inline void ConfigureCameraPicture(RenderHardware::PipelineDesc& desc,
                                       RenderHardware::Format        format,
                                       bool                          depth,
                                       CameraClear                   clear,
                                       bool                          erase)
    {
        using namespace RenderHardware;
        desc.ColorFormats = {format};
        desc.Blends.resize(1);
        desc.Rasterizer.Cull = CullMode::None;
        if (depth)
        {
            desc.HasDepthStencil        = true;
            desc.DepthStencilFormat     = Format::Depth24Stencil8;
            desc.DepthStencil.DepthTest = desc.DepthStencil.DepthWrite = true;
            desc.DepthStencil.DepthCompare = clear == CameraClear::Nothing ? CompareOp::LessEqual : CompareOp::Always;
        }
        if (clear == CameraClear::Depth || clear == CameraClear::Nothing)
        {
            auto& blend   = desc.Blends.front();
            blend.Enabled = true;
            if (erase)
                blend.SourceColor = blend.SourceAlpha = BlendFactor::Zero;
            blend.DestinationColor = blend.DestinationAlpha = BlendFactor::OneMinusSourceAlpha;
        }
    }

    // Owned by one composition. The graph of a producer has already been submitted
    // before a later camera imports its buffers and maps.
    struct CameraWork
    {
        struct ShadowSet
        {
            glm::mat4                        View, Projection;
            glm::uvec2                       Size;
            uint32_t                         Layers;
            uint64_t                         Revision;
            std::shared_ptr<ShadowResources> Maps;
            EngineFrameUniforms              Lighting;
            std::array<uint32_t, 4>          Indices;
        };
        std::vector<ShadowSet>                                                               Shadows;
        std::map<std::vector<unsigned char>, RenderHardware::Handle<RenderHardware::Buffer>> LightLists;
    };
} // namespace Kans
