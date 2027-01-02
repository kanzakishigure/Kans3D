#pragma once
#include "Kans3D/Asset/Runtime/MeshData.h"
#include "Kans3D/Asset/Runtime/ModelData.h"
#include "../../Passes/ImmediatePassState.h"
#include "MeshInstances.h"
namespace Kans
{
    // Shared by live view bindings and the exported mesh recipes.
    inline MaterialRenderState SpriteRenderState(MaterialRenderState state)
    {
        state.DoubleSided = true;
        return state;
    }

    inline void ConfigureSky(RenderHardware::PipelineDesc& desc, const ImmediatePassState& state)
    {
        using namespace RenderHardware;
        desc.VertexBindings            = {{0, 64, false}};
        desc.Attributes                = {{0, 0, 0, VertexFormat::Float3}};
        desc.DepthStencil.DepthCompare = state.DepthCompare;
        desc.DepthStencil.DepthWrite   = state.DepthWrite;
        desc.Blends[0].Enabled         = state.Blend;
        desc.Blends[0].WriteMask       = state.WriteMask;
        desc.Blends[0].SourceColor = desc.Blends[0].SourceAlpha = BlendFactor::SourceAlpha;
        desc.Blends[0].DestinationColor = desc.Blends[0].DestinationAlpha = BlendFactor::OneMinusSourceAlpha;
        if (desc.Blends.size() > 1)
            desc.Blends[1] = desc.Blends[0];
    }
    inline void ConfigureVelocityGeometry(RenderHardware::PipelineDesc& pipeline,
                                          bool                          skinned,
                                          bool                          instanced,
                                          bool                          pooled,
                                          bool                          bindless)
    {
        using namespace RenderHardware;
        if (skinned)
        {
            pipeline.VertexBindings.push_back({2, 64, false});
            pipeline.Attributes.push_back({8, 2, 0, VertexFormat::Float3});
        }
        else
        {
            pipeline.VertexBindings.resize(1);
            pipeline.Attributes.resize(5);
            if (!instanced)
            {
                pipeline.VertexBindings.push_back({1, pipeline.VertexBindings.front().Stride, false});
                pipeline.Attributes.push_back({8, 1, 0, VertexFormat::Float3});
            }
        }
        if (instanced)
            AddInstanceMatrixInput(pipeline);
        if (pooled)
            pipeline.VertexBindings.back().Stride = sizeof(InstanceMatrices) + sizeof(uint32_t);
        if (bindless)
            pipeline.Attributes.push_back({5, 3, sizeof(InstanceMatrices), VertexFormat::Uint});
    }
    inline void ConfigureVelocity(RenderHardware::PipelineDesc& pipeline,
                                  bool                          surfaceDepth,
                                  bool                          doubleSided,
                                  bool                          wireframe,
                                  RenderHardware::Format        depth)
    {
        using namespace RenderHardware;
        pipeline.ColorFormats              = {Format::RG16Float};
        pipeline.HasDepthStencil           = true;
        pipeline.DepthStencilFormat        = depth;
        pipeline.DepthStencil.DepthTest    = true;
        pipeline.DepthStencil.DepthWrite   = false;
        pipeline.DepthStencil.DepthCompare = surfaceDepth ? CompareOp::Equal : CompareOp::LessEqual;
        pipeline.Rasterizer.Cull           = doubleSided ? CullMode::None : CullMode::Back;
        pipeline.Rasterizer.Polygon        = wireframe ? PolygonMode::Line : PolygonMode::Fill;
        // One D24 quantization step, no slope term: cannot reach meaningfully occluded geometry.
        pipeline.Rasterizer.DepthBiasConstant = surfaceDepth ? 0 : -1;
        pipeline.Blends.resize(1);
    }
    inline void ConfigureOpaqueShadow(RenderHardware::PipelineDesc& desc,
                                      bool                          point,
                                      bool                          twoSided,
                                      float                         constantBias,
                                      float                         slopeBias)
    {
        using namespace RenderHardware;
        desc.VertexBindings = {{0, sizeof(MeshVertexData), false}, {3, sizeof(InstanceMatrices), true}};
        desc.Attributes     = {{0, 0, 0, VertexFormat::Float3}, {15, 3, 112, VertexFormat::Float4}};
        for (uint32_t column = 0; column < 4; ++column)
            desc.Attributes.push_back({8 + column, 3, column * 16, VertexFormat::Float4});
        desc.ColorFormats.clear();
        desc.HasDepthStencil        = true;
        desc.DepthStencilFormat     = Format::Depth32Float;
        desc.DepthStencil.DepthTest = desc.DepthStencil.DepthWrite = true;
        desc.DepthStencil.DepthCompare                             = CompareOp::LessEqual;
        desc.Rasterizer.Front             = point ? FrontFace::Clockwise : FrontFace::CounterClockwise;
        desc.Rasterizer.Cull              = twoSided ? CullMode::None : CullMode::Back;
        desc.Rasterizer.DepthBiasConstant = constantBias;
        desc.Rasterizer.DepthBiasSlope    = slopeBias;
    }
    struct DebugLineVertex
    {
        glm::vec3 Position;
        glm::vec4 Color;
    };

    inline void ConfigureDebugLines(RenderHardware::PipelineDesc& desc, bool tested)
    {
        using namespace RenderHardware;
        desc.Primitive      = Topology::LineList;
        desc.VertexBindings = {{0, sizeof(DebugLineVertex), false}};
        desc.Attributes     = {{0, 0, uint32_t(offsetof(DebugLineVertex, Position)), VertexFormat::Float3},
                               {1, 0, uint32_t(offsetof(DebugLineVertex, Color)), VertexFormat::Float4}};
        desc.Blends.clear();
        for (size_t i = 0; i < desc.ColorFormats.size(); ++i)
        {
            BlendState blend;
            blend.Enabled          = true;
            blend.SourceColor      = BlendFactor::SourceAlpha;
            blend.DestinationColor = BlendFactor::OneMinusSourceAlpha;
            blend.WriteMask        = i == 0 ? 15 : 0;
            desc.Blends.push_back(blend);
        }
        desc.DepthStencil.DepthTest    = tested && desc.HasDepthStencil;
        desc.DepthStencil.DepthWrite   = false;
        desc.DepthStencil.DepthCompare = CompareOp::LessEqual;
    }
    inline void ConfigureBeam(RenderHardware::PipelineDesc& pipeline, bool march, bool composite, uint32_t samples)
    {
        using namespace RenderHardware;
        if (march)
        {
            pipeline.ColorFormats      = {Format::RGBA16Float};
            pipeline.Rasterizer.Cull   = CullMode::None;
            pipeline.PushConstantBytes = 4;
            pipeline.Blends.resize(1);
            auto& blend            = pipeline.Blends[0];
            blend.Enabled          = true;
            blend.SourceColor      = BlendFactor::One;
            blend.DestinationColor = BlendFactor::One;
            blend.SourceAlpha      = BlendFactor::One;
            blend.DestinationAlpha = BlendFactor::Zero;
            return;
        }
        pipeline.ColorFormats    = {Format::RGBA16Float};
        pipeline.Rasterizer.Cull = CullMode::None;
        pipeline.Samples         = composite ? samples : 1;
        pipeline.Blends.resize(1);
        if (composite)
        {
            auto& blend            = pipeline.Blends[0];
            blend.Enabled          = true;
            blend.SourceColor      = BlendFactor::One;
            blend.DestinationColor = BlendFactor::One;
            blend.WriteMask        = 7;
        }
    }

    inline void ConfigureFogBackground(RenderHardware::PipelineDesc& d, uint32_t samples)
    {
        using namespace RenderHardware;
        d.Samples         = samples;
        d.ColorFormats    = {Format::RGBA16Float};
        d.Rasterizer.Cull = CullMode::None;
        d.Blends.resize(1);
        auto& b            = d.Blends[0];
        b.Enabled          = true;
        b.SourceColor      = BlendFactor::One;
        b.DestinationColor = BlendFactor::SourceAlpha;
        b.WriteMask        = 7;
    }

    inline void ConfigureHalfEffects(RenderHardware::PipelineDesc& pipeline,
                                     uint32_t                      samples,
                                     RenderHardware::Format        format,
                                     bool                          depthOnly,
                                     bool                          resolve,
                                     bool                          fog,
                                     bool                          temporal)
    {
        using namespace RenderHardware;
        pipeline.Samples         = samples;
        pipeline.Rasterizer.Cull = CullMode::None;
        if (depthOnly)
        {
            pipeline.HasDepthStencil        = true;
            pipeline.DepthStencilFormat     = format;
            pipeline.DepthStencil.DepthTest = pipeline.DepthStencil.DepthWrite = true;
            pipeline.DepthStencil.DepthCompare                                 = CompareOp::Always;
        }
        else
        {
            pipeline.ColorFormats.push_back(format);
            BlendState blend;
            blend.Enabled          = resolve;
            blend.SourceColor      = BlendFactor::One;
            blend.DestinationColor = fog ? BlendFactor::SourceAlpha : BlendFactor::OneMinusSourceAlpha;
            blend.WriteMask        = resolve ? 7 : 15;
            pipeline.Blends.push_back(blend);
            if (temporal)
            {
                pipeline.ColorFormats.push_back(Format::RG8Unorm);
                blend.SourceColor = blend.DestinationColor = BlendFactor::One;
                blend.ColorOp                              = BlendOp::Max;
                blend.WriteMask                            = 3;
                pipeline.Blends.push_back(blend);
            }
        }
    }
    inline void
    ConfigureDisplayDepth(RenderHardware::PipelineDesc& pipeline, RenderHardware::Format format, bool stencil)
    {
        using namespace RenderHardware;
        pipeline.Rasterizer.Cull        = CullMode::None;
        pipeline.HasDepthStencil        = true;
        pipeline.DepthStencilFormat     = format;
        pipeline.DepthStencil.DepthTest = pipeline.DepthStencil.DepthWrite = true;
        pipeline.DepthStencil.DepthCompare                                 = CompareOp::Always;
        if (stencil)
        {
            pipeline.DepthStencil.DepthTest = pipeline.DepthStencil.DepthWrite = false;
            pipeline.DepthStencil.StencilTest                                  = true;
            pipeline.DepthStencil.Front.Compare                                = CompareOp::Always;
            pipeline.DepthStencil.Front.Reference                              = 1;
            pipeline.DepthStencil.Front.Pass                                   = StencilOp::Replace;
            pipeline.DepthStencil.Back                                         = pipeline.DepthStencil.Front;
        }
    }
    inline void ConfigureEnvironment(RenderHardware::PipelineDesc& desc, bool cube, bool depth)
    {
        using namespace RenderHardware;
        desc.ColorFormats = {Format::RGBA16Float};
        if (depth)
        {
            desc.HasDepthStencil        = true;
            desc.DepthStencilFormat     = Format::Depth24Stencil8;
            desc.DepthStencil.DepthTest = desc.DepthStencil.DepthWrite = true;
            desc.DepthStencil.DepthCompare                             = CompareOp::LessEqual;
        }
        desc.Blends.resize(1);
        desc.Rasterizer.Cull = CullMode::None;
        if (cube)
        {
            desc.VertexBindings = {{0, 64, false}};
            desc.Attributes     = {{0, 0, 0, VertexFormat::Float3}};
        }
        else
            desc.Primitive = Topology::TriangleStrip;
    }
    inline void ConfigureToneMapping(RenderHardware::PipelineDesc&              desc,
                                     const std::vector<RenderHardware::Format>& formats)
    {
        using namespace RenderHardware;
        desc.ColorFormats    = formats;
        desc.Rasterizer.Cull = CullMode::None;
        desc.Blends.resize(formats.size());
        // Secondary compatibility target is preserved, as with all material draws.
        for (size_t i = 1; i < formats.size(); ++i)
            desc.Blends[i].WriteMask = 0;
    }
} // namespace Kans
