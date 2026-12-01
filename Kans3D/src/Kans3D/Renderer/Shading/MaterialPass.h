#pragma once
#include "Kans3D/Renderer/Resource/RenderAssetCache.h"
#include "GpuMeshCulling.h"

namespace Kans
{
    class FrameUniforms;
    struct FogState;
    struct MaterialPassData
    {
        std::shared_ptr<const MaterialParameterUniforms>               MaterialParameters;
        std::shared_ptr<FrameUniforms>                                 UniformStorage;
        RenderHardware::Handle<RenderHardware::Buffer>                 Frame, Object;
        RenderHardware::Handle<RenderHardware::Buffer>                 Palette;
        size_t                                                         FrameOffset = 0, ObjectOffset = 0;
        RenderHardware::Handle<RenderHardware::Texture>                AmbientOcclusion;
        RenderHardware::Handle<RenderHardware::Texture>                ContactDepth;
        RenderHardware::Handle<RenderHardware::Texture>                Reflections;
        std::array<RenderHardware::Handle<RenderHardware::Texture>, 3> Environment;
        RenderHardware::Handle<RenderHardware::Sampler>                EnvironmentSampler;
        std::vector<RenderHardware::Format> ColorFormats {RenderHardware::Format::RGBA8Unorm};
        std::string                                                    DebugName {};
        bool                                Wireframe = false, WriteStencil = false;
        bool                                                           ParticleMesh   = false;
        size_t                                                         IndirectOffset = 0;
        std::optional<size_t>                                          IndirectCount;
        uint32_t                                                       IndirectCommands = 1, IndirectStride = 0;
        std::shared_ptr<StaticGeometry>                                Geometry;
        void                                                           SetCullDraw(const GpuMeshCullPass::Draw& draw)
        {
            Instances         = draw.Instances;
            IndirectArguments = draw.Arguments;
            IndirectOffset    = draw.ArgumentOffset;
            IndirectCount     = draw.CountOffset;
            IndirectCommands  = draw.Commands;
            IndirectStride    = draw.Stride;
        }
        uint32_t                                                       Samples = 1;
        float                                                          MaterialMipBias = 0;
        MaterialRenderState                 Render;
        RenderHardware::Handle<RenderHardware::Shader>                 VertexSource;
        RenderHardware::Handle<RenderHardware::BindGroupLayout>        VertexLayout;
        RenderHardware::Handle<RenderHardware::BindGroup>              VertexGroup;
        RenderHardware::Handle<RenderHardware::Buffer>                 IndirectArguments;
        Ref<const InstanceMaterialParameters>                          Parameters;
        uint32_t                                                       Section = 0;
        std::shared_ptr<ShadowResources>                               Shadows;
        std::shared_ptr<AreaLightResources>                            AreaLighting;
        std::shared_ptr<FogState>                                      Fog;
        bool                                                           ShadowDepth = false, CustomDepth = false;
        bool                                                           DepthPrepass = false, PrepassCovered = false;
        bool                                                           ReflectionSurface        = false;
        bool                                                           InvalidatePrepassNormals = false;
        bool                                                           WriteTemporalMasks       = false;
        uint8_t                                                        CustomStencil = 0;
        RenderHardware::Handle<RenderHardware::BindGroup>              MaterialGroup;
        RenderHardware::Handle<RenderHardware::BindGroup>              BindlessGroup;
        UniformRange                                                   Instances;
        const std::vector<InstanceMatrices>*                           InstanceData = nullptr;
        glm::vec4                                                      InstanceRender {0};
        RenderHardware::FrontFace                      DepthFront = RenderHardware::FrontFace::CounterClockwise;
        RenderHardware::Handle<RenderHardware::Shader> DepthProgram;
        float                                          ConstantBias = 0, SlopeBias = 0;
    };
    RenderHardware::Handle<RenderHardware::BindGroup>
    CreateMaterialEngineGroup(RenderAssetCache&, const GpuShader&, const MaterialPassData&);
    // Shared immutable pipeline/engine group/material group binding for scene and previews.
    // Returns false when assigned textures are unavailable; fallback textures still draw.
    // recorded distinguishes a submitted draw from a missing material group.
    bool RecordMaterialDraw(RenderAssetCache&            cache,
                            RenderHardware::CommandList& commands,
                            const GpuShader&             shader,
                            const GpuMaterialBindings&   bindings,
                            const GpuMesh&               mesh,
                            const MaterialPassData&      data,
                            const GpuShaderPass*         extraPass = nullptr,
                            bool*                        recorded  = nullptr,
                            uint32_t*                    drawCalls = nullptr);
} // namespace Kans
