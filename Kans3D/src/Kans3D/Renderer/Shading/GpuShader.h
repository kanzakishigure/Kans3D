#pragma once
#include <map>
#include <tuple>
#include <unordered_map>
#include <variant>
#include "Kans3D/Asset/Runtime/MaterialShaderInterface.h"
#include "Kans3D/Asset/Runtime/ModelData.h"
#include "Kans3D/RHI/RHI.h"

namespace Kans
{
    // RHI upload-buffer owner.
    class GpuUniformBuffer
    {
    public:
        explicit GpuUniformBuffer(size_t                                  bytes,
                                  const void*                             data   = nullptr,
                                  std::shared_ptr<RenderHardware::Device> device = {});
        ~GpuUniformBuffer();
        GpuUniformBuffer(GpuUniformBuffer&& other) noexcept;
        GpuUniformBuffer& operator=(GpuUniformBuffer&& other) noexcept;
        GpuUniformBuffer(const GpuUniformBuffer&)            = delete;
        GpuUniformBuffer& operator=(const GpuUniformBuffer&) = delete;

        GpuUniformBuffer Snapshot() const { return GpuUniformBuffer(m_Device, m_Buffer, m_Revision); }
        void             Update(const void* data, size_t bytes);
        uint64_t         Revision() const { return m_Revision; }
        const RenderHardware::Handle<RenderHardware::Buffer>& Resource() const { return m_Buffer; }

    private:
        GpuUniformBuffer(std::shared_ptr<RenderHardware::Device>        device,
                         RenderHardware::Handle<RenderHardware::Buffer> buffer,
                         uint64_t                                       revision) :
            m_Device(std::move(device)), m_Buffer(std::move(buffer)), m_Revision(revision)
        {}
        std::shared_ptr<RenderHardware::Device>        m_Device;
        RenderHardware::Handle<RenderHardware::Buffer> m_Buffer;
        uint64_t                                       m_Revision = 0;
    };

    struct MaterialPipelineKey
    {
        uint64_t Flags = 0;
        MaterialTemporalResponse Response = MaterialTemporalResponse::Default;
        std::array<RenderHardware::Format, 8> Formats {};
        size_t ColorCount = 0;
        size_t Pass = 0;
        bool Instanced = false;

        bool operator<(const MaterialPipelineKey& other) const
        {
            return std::tie(Flags, Response, ColorCount, Formats, Pass, Instanced) <
                   std::tie(other.Flags, other.Response, other.ColorCount, other.Formats, other.Pass, other.Instanced);
        }
    };

    struct GpuShaderPass
    {
        std::string                                                                  Name, Tag;
        ShaderPassState                                                              State;
        RenderHardware::Handle<RenderHardware::Shader>                               Program;
        mutable RenderHardware::Handle<RenderHardware::Shader>                       SkinnedProgram;
        mutable RenderHardware::Handle<RenderHardware::Shader>                       DeformedShadowProgram;
        mutable std::map<MaterialPipelineKey, RenderHardware::Handle<RenderHardware::Pipeline>> Pipelines;

        mutable std::unordered_map<std::string, RenderHardware::Handle<RenderHardware::Pipeline>> DepthPipelines;
        mutable RenderHardware::Handle<RenderHardware::Shader>                       SkinnedNormalFallbackProgram;
        bool                                                                         UsesSmoothNormals = false;
        mutable std::array<RenderHardware::Handle<RenderHardware::Shader>, 3>        DepthOnlyPrepassPrograms;
    };
    // Validated material product backed by an RHI Shader and cached state pipelines.
    class GpuShader
    {
        std::shared_ptr<RenderHardware::Device> m_Device;
        friend class RenderAssetCache;
        // Module creation may run on the compiler pool. Layouts belong to the render thread.
        static std::variant<GpuShader, AssetError> Compile(const ShaderData&, RenderHardware::Device&);
        static std::variant<GpuShader, AssetError> Finish(std::variant<GpuShader, AssetError>,
                                                          std::shared_ptr<RenderHardware::Device>);

    public:
        // Validates the material contract; the owning device must be current.
        // Omitting the device is a transitional current-context construction path.
        [[nodiscard]] static std::variant<GpuShader, AssetError>
        Create(const ShaderData& data, std::shared_ptr<RenderHardware::Device> device = {});

        GpuShader                                                       Snapshot() const;
        std::shared_ptr<const ShaderData>                               Source() const { return m_Source; }
        bool                                                            PrepareParticleSprite() const;
        bool                                                            PrepareParticleMesh() const;
        bool                                                            PrepareParticleRibbon() const;
        bool                                                            PrepareParticleVolume(bool ribbon) const;
        mutable RenderHardware::Handle<RenderHardware::Shader>          SpriteVolumeProgram, RibbonVolumeProgram;
        mutable RenderHardware::Handle<RenderHardware::BindGroupLayout> ParticleVolumeLayout;
        mutable RenderHardware::Handle<RenderHardware::Shader>          RibbonProgram, RibbonDepthProgram;
        mutable RenderHardware::Handle<RenderHardware::BindGroupLayout> RibbonLayout;
        mutable RenderHardware::Handle<RenderHardware::Shader>          MeshProgram, MeshDepthProgram;
        mutable RenderHardware::Handle<RenderHardware::BindGroupLayout> MeshLayout;
        mutable RenderHardware::Handle<RenderHardware::Shader>          SpriteProgram;
        mutable RenderHardware::Handle<RenderHardware::BindGroupLayout> SpriteLayout;
        bool PrepareSkinning(bool smoothNormalFallback = false) const;
        RenderHardware::Handle<RenderHardware::Shader> PrepareStandardDepthNormals(bool skinned,
                                                                                   bool reflections = false) const;
        RenderHardware::Handle<RenderHardware::Shader> PrepareBindlessStandard(bool depth, bool reflections) const;
        struct StandardVariant
        {
            RenderHardware::Handle<RenderHardware::Pipeline> Ready;
            std::shared_future<RenderHardware::Handle<RenderHardware::Pipeline>> Pending;
        };
        mutable std::map<std::pair<RenderHardware::Handle<RenderHardware::Pipeline>, uint8_t>, StandardVariant> StandardVariants;
        mutable std::map<MaterialPipelineKey, RenderHardware::Handle<RenderHardware::Pipeline>> BindlessPipelines;
        RenderHardware::Handle<RenderHardware::Shader>
        PrepareDepthOnlyPrepass(size_t pass, bool skinned, bool smoothNormalFallback = false) const;
        RenderHardware::Handle<RenderHardware::Shader>
        PreparePrepassInvalidation(uint32_t location, bool skinned, bool smoothNormalFallback = false) const;
        RenderHardware::Handle<RenderHardware::Shader>
        PrepareTemporalMasks(const MaterialPipelineKey&                    key,
                             uint32_t                                       location,
                             const MaterialRenderState&                     render,
                             RenderHardware::Handle<RenderHardware::Shader> vertexSource,
                             bool                                           skinned,
                             bool                                           smoothFallback,
                             bool                                           invalidateNormals,
                             const GpuShaderPass*                           extraPass) const;
        RenderHardware::Handle<RenderHardware::Shader>
        PrepareFog(const MaterialPipelineKey&                    key,
                   uint32_t                                       location,
                   const MaterialRenderState&                     render,
                   RenderHardware::Handle<RenderHardware::Shader> vertexSource,
                   bool                                           skinned,
                   bool                                           smoothFallback,
                   bool                                           invalidateNormals,
                   bool                                           temporal,
                   const GpuShaderPass*                           extraPass,
                   bool                                           deferFog) const;
        ~GpuShader();
        GpuShader(GpuShader&& other) noexcept;
        GpuShader& operator=(GpuShader&& other) noexcept;
        GpuShader(const GpuShader&)            = delete;
        GpuShader& operator=(const GpuShader&) = delete;

        RenderHardware::Handle<RenderHardware::Shader>                               Program;
        RenderHardware::Handle<RenderHardware::BindGroupLayout>                      EngineLayout, MaterialLayout;
        std::vector<ShaderResourceBinding>                                           EngineResources;
        mutable std::map<MaterialPipelineKey, RenderHardware::Handle<RenderHardware::Pipeline>> Pipelines;
        mutable std::unordered_map<std::string, RenderHardware::Handle<RenderHardware::Pipeline>> DepthPipelines;
        mutable std::map<std::pair<size_t, MaterialPipelineKey>,
                         std::shared_future<RenderHardware::Handle<RenderHardware::Pipeline>>> PendingPipelines;

        mutable RenderHardware::Handle<RenderHardware::Shader>          SkinnedProgram;
        mutable RenderHardware::Handle<RenderHardware::BindGroupLayout> SkinLayout;
        std::vector<GpuShaderPass>                                      Passes;
        mutable RenderHardware::Handle<RenderHardware::Shader>          SkinnedNormalFallbackProgram;
        bool                                                            UsesSmoothNormals = false;
        ShaderDomain                                                    Domain            = ShaderDomain::Surface;
        PostProcessStage                                                PostStage   = PostProcessStage::BeforeToneMap;
        ShaderOutputSpace                                               OutputSpace = ShaderOutputSpace::Display;

        const std::map<uint32_t, ShaderTextureFallback>& MaterialSamplerFallbacks() const { return m_SamplerFallbacks; }

    private:
        mutable std::map<MaterialPipelineKey, RenderHardware::Handle<RenderHardware::Shader>> m_FogPrograms;
        GpuShader() = default;
        mutable std::map<MaterialPipelineKey, RenderHardware::Handle<RenderHardware::Shader>> m_TemporalMaskPrograms;
        std::shared_ptr<const ShaderData> m_Source;
        mutable std::array<std::shared_ptr<const ShaderData>, 2>              m_SkinnedSources;
        mutable std::array<RenderHardware::Handle<RenderHardware::Shader>, 4>      m_StandardDepthNormalsPrograms;
        mutable std::array<RenderHardware::Handle<RenderHardware::Shader>, 3>      m_BindlessStandardPrograms;

        std::map<uint32_t, ShaderTextureFallback> m_SamplerFallbacks;
        mutable std::map<uint32_t, std::array<RenderHardware::Handle<RenderHardware::Shader>, 3>>
            m_PrepassInvalidationPrograms;
    };
} // namespace Kans
