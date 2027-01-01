#pragma once
#include <unordered_set>
#include "Kans3D/Renderer/Resource/RenderAssetCache.h"
#include "Kans3D/Renderer/Shading/Culling/GpuMeshCulling.h"

namespace Kans
{
    class FrameUniforms;
    struct FogState;
    struct RayShadowState;
    RenderHardware::Handle<RenderHardware::Texture> RayThickness(const std::shared_ptr<RayShadowState>&);
    struct MaterialPassData
    {
        std::shared_ptr<const MaterialParameterUniforms>               MaterialParameters;
        std::shared_ptr<FrameUniforms>                                 UniformStorage;
        RenderHardware::Handle<RenderHardware::Buffer>                 Frame, Object;
        RenderHardware::Handle<RenderHardware::Buffer>                 ClusterLights;
        RenderHardware::Handle<RenderHardware::Buffer> ProbeList;
        RenderHardware::Handle<RenderHardware::Texture> ProbeAtlas;
        RenderHardware::Handle<RenderHardware::Buffer> VolumeList;
        std::array<RenderHardware::Handle<RenderHardware::Texture>, 8> VolumeTextures;
        RenderHardware::Handle<RenderHardware::Buffer>                 Palette;
        RenderHardware::Handle<RenderHardware::Buffer>                 DeformedPositions;
        uint32_t                                                       DeformedPositionStride = 0;
        size_t                                                         FrameOffset = 0, ObjectOffset = 0;
        RenderHardware::Handle<RenderHardware::Texture>                AmbientOcclusion;
        RenderHardware::Handle<RenderHardware::Texture>                ContactDepth;
        RenderHardware::Handle<RenderHardware::Texture> ShadowMask, Thickness;
        RenderHardware::Handle<RenderHardware::Buffer> ShadowSlices;
        RenderHardware::Handle<RenderHardware::Texture>                Reflections;
        std::array<RenderHardware::Handle<RenderHardware::Texture>, 3> Environment;
        RenderHardware::Handle<RenderHardware::Sampler>                EnvironmentSampler;
        std::optional<RenderHardware::Format>                          SelectionDepth;
        std::vector<RenderHardware::Format> ColorFormats {RenderHardware::Format::RGBA8Unorm};
        std::string                                                    DebugName {};
        bool                                Wireframe = false, WriteStencil = false;
        bool                                                           ParticleMesh   = false;
        RenderHardware::Handle<RenderHardware::Buffer> ClusterIndices;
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
        uint8_t                                                        Lod     = 0;
        std::shared_ptr<ShadowResources>                               Shadows;
        std::shared_ptr<AreaLightResources>                            AreaLighting;
        std::shared_ptr<FogState>                                      Fog;
        bool                                                           ShadowDepth = false, CustomDepth = false;
        bool                                                           DepthPrepass = false, PrepassCovered = false;
        bool                                                           ReflectionSurface        = false;
        bool                                                           InvalidatePrepassNormals = false;
        bool DeferFog = false, WriteCoverage = false;
        bool                                                           WriteTemporalMasks       = false;
        int                                                            MaskInteraction          = 0;
        bool                                                           OrderedSprite            = false;
        bool PickParticle = false, PickImmediateSprite = false;
        uint8_t                                                        CustomStencil = 0;
        RenderHardware::Handle<RenderHardware::BindGroup>              MaterialGroup;
        RenderHardware::Handle<RenderHardware::BindGroup>              BindlessGroup;
        bool Scatter = false;
        uint8_t StandardMask = 31;
        uint32_t                                                       FigureCount  = 1;
        UniformRange                                                   Instances;
        const std::vector<InstanceMatrices>*                           InstanceData = nullptr;
        glm::vec4                                                      InstanceRender {0};
        RenderHardware::FrontFace                      DepthFront = RenderHardware::FrontFace::CounterClockwise;
        RenderHardware::Handle<RenderHardware::Shader> DepthProgram;
        bool                                              ReuseMaterialPreparation = false;
        RenderHardware::Handle<RenderHardware::Pipeline>* PreparedPipeline         = nullptr;
        float                                          ConstantBias = 0, SlopeBias = 0;
    };
    struct RenderFrame;
    // Join adjacent GPU batches without changing the order chosen by MaterialBatches.
    class CameraCullSubmission
    {
    public:
        CameraCullSubmission(RenderFrame& frame, RenderHardware::CommandList& commands, GpuMeshCullPass* cull) :
            m_Frame(frame), m_Commands(commands), m_Cull(cull)
        {}

        void Append(const MeshInstanceBatches::Batch&,
                    const GpuMesh&,
                    const GpuShader&,
                    MaterialPassData&,
                    const glm::vec4& objectRender);
        void Flush();

    private:
        RenderFrame&                              m_Frame;
        RenderHardware::CommandList&              m_Commands;
        GpuMeshCullPass*                          m_Cull;
        const GpuShader*                          m_Shader = nullptr;
        MaterialPassData                          m_Data;
        glm::vec4                                 m_ObjectRender {0};
        GpuMeshCullPass::Draw                     m_Draw;
        std::unordered_set<const StaticGeometry*> m_Retained;
    };

    RenderHardware::Handle<RenderHardware::BindGroup>
    CreateMaterialEngineGroup(RenderAssetCache&, const GpuShader&, const MaterialPassData&);
    bool RecordSpriteCoverage(RenderAssetCache&, RenderHardware::CommandList&, const GpuShader&,
                              const GpuMaterialBindings&, const GpuMesh&, MaterialPassData&);
    // Resolve a snapshot before declaring the graph's sampled images. Both
    // procedural particles and indexed surfaces retain it in MaterialPassData.
    const GpuMaterialBindings* PrepareSurfaceBindings(RenderAssetCache&,
                                                      const GpuShader&,
                                                      const GpuMaterialBindings&,
                                                      MaterialPassData&,
                                                      bool* complete = nullptr);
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
    bool PrepareMaterialDrawPipeline(RenderAssetCache&, const GpuShader&, const GpuMesh&, const MaterialPassData&);
    bool RecordBoundMaterialDraw(RenderAssetCache&,
                                 RenderHardware::CommandList&,
                                 const GpuShader&,
                                 const GpuMesh&,
                                 const MaterialPassData&);
} // namespace Kans
