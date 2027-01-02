#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <unordered_map>
#include <unordered_set>
#include <glm/glm.hpp>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/MaterialBindings.h"
#include "Kans3D/Asset/Runtime/MeshData.h"
#include "Kans3D/Asset/Runtime/ModelData.h"
#include "Kans3D/Asset/Runtime/TextureData.h"
#include "Kans3D/Core/Math/Bounds.h"
#include "Kans3D/Renderer/Resource/TextureStreaming.h"
#include "Kans3D/Renderer/Shading/GpuShader.h"
#include "Kans3D/Renderer/Shading/Deformation/Skinning.h"
#include "MeshKey.h"

namespace Kans
{
    class Renderer;
    struct ShadowResources;
    struct VideoClipInfo;
    struct VideoFrame;
    struct AreaLightResources;
    struct MaterialParameterUniforms;
    class StaticGeometryPool;
    struct StaticGeometry
    {
        RenderHardware::Handle<RenderHardware::Buffer> Vertices, Indices, SmoothNormals;
        uint32_t                                       FirstIndex   = 0;
        int32_t                                        VertexOffset = 0;
    };
    struct GpuMesh
    {
        void                        UploadMeshlets(const MeshletData&) const;
        bool                        EnsureBuffers(bool normalLines = false) const;
        mutable std::optional<AssetError> BufferError;
        mutable std::vector<MeshIndexRange> MeshletRanges;
        mutable uint32_t MeshletCount = 0;
        bool Deformed = false;
        uint32_t SectionMeshlets(uint32_t section, uint32_t lod) const
        {
            const auto index = size_t(lod) * Sections.size() + section;
            return index < MeshletRanges.size() ? MeshletRanges[index].IndexCount : 0;
        }
        bool                        HasSmoothNormals() const;
        std::shared_ptr<const void> GeometryIdentity() const;

        Ref<const MeshAsset>                                   DeferredSource;
        bool                                                   UseTransferUpload = false;
        // A retained mesh can be the last device owner. Declare all GPU handles after Device
        // so reverse member destruction retires them before destroying the device.
        std::shared_ptr<RenderHardware::Device> Device;
        mutable RenderHardware::Handle<RenderHardware::Buffer> Vertices, Indices, NormalLines, SmoothNormals, UV1;
        mutable RenderHardware::Handle<RenderHardware::Buffer> Meshlets, MeshletVertices, MicroIndices, MeshletBounds;
        RenderHardware::Handle<RenderHardware::Buffer>         Skin, NormalSkin, BindPalette;
        RenderHardware::Handle<RenderHardware::Buffer>         BindSmoothNormals;
        // Original mesh-local streams for submissions without an animator palette.
        RenderHardware::Handle<RenderHardware::Buffer> BindVertices, BindNormalLines;
        std::vector<RenderHardware::VertexBinding>     VertexBindings {{0, 64, false}};
        std::vector<RenderHardware::VertexAttribute>   Attributes {{0, 0, 0, RenderHardware::VertexFormat::Float3},
                                                                   {1, 0, 12, RenderHardware::VertexFormat::Float3},
                                                                   {2, 0, 24, RenderHardware::VertexFormat::Float2},
                                                                   {3, 0, 32, RenderHardware::VertexFormat::Float4},
                                                                   {4, 0, 48, RenderHardware::VertexFormat::Float4}};
        RenderHardware::Handle<RenderHardware::Buffer> MorphDeltas;
        std::vector<ShapeKey>                          MorphTargets;
        std::vector<glm::mat4>                         BindPaletteData, RestPaletteData;
        uint32_t                                       VertexCount     = 0;
        bool                                           HasSkeletonSkin = false;
        uint32_t         IndexCount = 0;
        AssetID          Material;
        AssetID          AuthoredMaterial;
        Bounds           LocalBounds; // In mesh space.
        float                                          UvSpan = 0.f;
        std::vector<MeshSection>                       Sections;
        struct Lod
        {
            std::vector<MeshIndexRange> Sections;
            float                       ScreenSize;
            std::vector<float>          SectionScreenSizes;
        };
        std::vector<Lod>    Lods;
        std::vector<Bounds> BakedLodBounds;
        MeshIndexRange      IndexRange(uint32_t section, uint32_t lod) const
        {
            if (lod && lod <= Lods.size())
                return Lods[lod - 1].Sections[section];
            const auto& range = Sections[section];
            return {range.FirstIndex, range.IndexCount};
        }
        std::vector<MeshMaterialSlot>                  MaterialSlots;
        std::shared_ptr<StaticGeometry>                Geometry;
        bool                                           TriedGeometryUpload = false;
    };

    struct GpuMaterial
    {
        AssetID Shader;
    };

    struct BindlessMaterial
    {
        uint8_t Features = 31;
        bool UsesSurfaceMaps = true, Transmission = false;
        uint32_t BaseColorTexture = 0, EmissionTexture = 0;
        float AlphaFactor = 1;
        uint32_t                                                       Index = 0;
        std::array<RenderHardware::Handle<RenderHardware::Texture>, 13> Images;
        RenderHardware::Handle<RenderHardware::BindGroup>              ClassicGroup;
        std::shared_ptr<void>                                          Slots;
    };
    class BindlessMaterialTable;

    // Material data packed for its Shader: set-1 uniform blocks and textures.
    struct GpuMaterialBindings
    {
        mutable RenderHardware::Handle<RenderHardware::BindGroup>            Group;
        mutable std::vector<RenderHardware::Handle<RenderHardware::Texture>> Images;
        struct BiasedGroup
        {
            RenderHardware::Handle<RenderHardware::BindGroup>            Group;
            std::vector<RenderHardware::Handle<RenderHardware::Texture>> Images;
            std::vector<RenderHardware::Handle<RenderHardware::Sampler>> Samplers;
        };
        mutable std::map<float, BiasedGroup> BiasedGroups;
        mutable std::map<float, std::shared_ptr<BindlessMaterial>> Bindless;
        struct PreparedGroup
        {
            std::weak_ptr<const int>                                                         Owner;
            uint64_t                                                                         Assets = 0, Samplers = 0;
            float                                                                            MipBias = 0;
            RenderHardware::Handle<RenderHardware::BindGroupLayout>                          Layout;
            std::vector<std::pair<uint32_t, RenderHardware::Handle<RenderHardware::Buffer>>> Blocks;
            std::vector<std::pair<uint32_t, AssetID>>                                        Textures;
            std::vector<RenderHardware::Handle<RenderHardware::Texture>>                     Images;
            RenderHardware::Handle<RenderHardware::BindGroup>                                Group;
        };
        mutable PreparedGroup Prepared;
        // Replaced descriptor snapshots may still belong to unsubmitted command lists.
        mutable std::vector<std::weak_ptr<RenderHardware::BindGroup>> RetiredGroups;
        uint64_t                                                      SnapshotFrame = UINT64_MAX;
        AssetID Shader; // Actual program, including Standard while a custom Shader is unavailable.
        MaterialRenderState Render;
        std::vector<std::string> DisabledPasses;
        bool                     PassEnabled(const std::string& name) const
        {
            return std::find(DisabledPasses.begin(), DisabledPasses.end(), name) == DisabledPasses.end();
        }
        std::vector<std::pair<uint32_t, GpuUniformBuffer>> Blocks;
        std::vector<std::pair<uint32_t, AssetID>>          Textures;
        std::array<AssetID, 4> TileSheets {};
        struct ParameterSlot
        {
            std::string Name;
            size_t      Block = 0, Offset = 0;
            uint32_t    Components = 0;
        };
        std::vector<MaterialUniformBlock>                  Defaults;
        std::vector<ParameterSlot>                         ParameterSlots;
        uint8_t StandardFeatures(const InstanceMaterialParameters* drivers = nullptr) const;
        bool UsesSurfaceMaps() const;
        bool UsesTransmission() const;
        GpuMaterialBindings                                Snapshot() const
        {
            GpuMaterialBindings copy;
            copy.Group    = Group;
            copy.Images   = Images;
            copy.Shader   = Shader;
            copy.Render   = Render;
            copy.DisabledPasses = DisabledPasses;
            copy.Textures = Textures;
            copy.TileSheets = TileSheets;
            copy.Defaults       = Defaults;
            copy.ParameterSlots = ParameterSlots;
            for (const auto& block : Blocks)
                copy.Blocks.emplace_back(block.first, block.second.Snapshot());
            return copy;
        }
    };

    struct ModelInstance
    {
        AssetID   Mesh;
        glm::mat4 Transform {1.0f}; // Model-space transform of the node.
        uint32_t  Section = 0;
        AssetID   Part;                // Stable pre-section part identity for scene/editor overrides.
        bool      AllSections = false; // Unmapped/procedural models draw all mesh sections.
    };

    // Flattened node hierarchy of a Model asset.
    struct ModelInstances
    {
        std::vector<ModelInstance> Instances;
    };

    // Render-thread cache from runtime CPU assets to GPU resources.
    //
    // Assets are requested from the AssetManager without blocking. While a newer
    // version of an asset is loading, the last uploaded resource stays in use.
    // Resources are rebuilt when the AssetManager returns a different CPU object.
    struct DeformationCache;
    class RenderAssetCache
    {
        // Hold the device until the last cached resource has been released.
        std::shared_ptr<RenderHardware::Device> m_Device;

    public:
        explicit RenderAssetCache(AssetManager& assets, std::shared_ptr<RenderHardware::Device> device = {}) :
            m_Device(std::move(device)), m_Assets(assets)
        {
            if (m_Device)
            {
                m_SpriteDemand =
                    std::make_shared<AssetManager::TextureDemand>([this](AssetID id) { return bool(GetTexture(id)); });
                assets.SpriteTextures = m_SpriteDemand;
            }
        }
        KANS_API std::shared_ptr<RenderHardware::Device> GetDevice();
        KANS_API RenderHardware::Handle<RenderHardware::Texture> GetTextureResource(AssetID id,
                                                                                    bool    projectedDemand = false);
        // Observe the published stream image without queuing demand or submitting work.
        RenderHardware::Handle<RenderHardware::Texture> GetStreamedTextureResource(AssetID id) const
        {
            auto texture = m_TextureStreaming.Get(id);
            return texture ? texture->GetResource() : nullptr;
        }
        // Drain only textures reached by consumers in this view. The token is shared across views of a frame.
        RenderHardware::Handle<RenderHardware::Buffer>
                 GetMaterialParameterBuffer(const std::shared_ptr<const MaterialParameterUniforms>& parameters = {});
        KANS_API bool UpdateRenderTextures(Renderer&,
                                           uint64_t                                                frame,
                                           double                                                  time,
                                           const std::shared_ptr<const MaterialParameterUniforms>& parameters = {});
        void     SetCameraDemand(AssetID id, bool visible)
        {
            if (visible)
                m_CameraDemand.insert(id);
            else
                m_CameraDemand.erase(id);
        }
        bool     CameraDue(AssetID id, uint64_t frame, double time, glm::uvec2& size, uint64_t& requests);
        void     ReleaseRuntimeTexture(AssetID id);
        void     CameraComplete(AssetID id, uint64_t frame, double time, uint64_t requests);
        uint64_t GetRenderTextureUpdateCount(AssetID id) const;
        void     BeginVideoTextures();
        void     PresentVideoTexture(AssetID,
                                     uint64_t owner,
                                     uint64_t stream,
                                     bool     clear,
                                     const VideoClipInfo*,
                                     const VideoFrame*,
                                     double& uploadMilliseconds);
        void     EndVideoTextures();
        std::weak_ptr<struct CameraWork>  CameraBatch;
        std::shared_ptr<DeformationCache> Deformations;
        // Sampling belongs to an independent RHI sampler, never mutable native image state.
        void SetTextureSampler(AssetID id, const RenderHardware::SamplerDesc& desc);
        KANS_API RenderHardware::Handle<RenderHardware::BindGroup>
                 GetMaterialGroup(const GpuShader&               shader,
                                  const GpuMaterialBindings&     bindings,
                                  bool*                          complete         = nullptr,
                                  float                          mipBias          = 0,
                                  RenderHardware::BindGroupDesc* resolved         = nullptr,
                                  bool                           reusePreparation = false);
        std::shared_ptr<BindlessMaterial>
        GetBindlessMaterial(const GpuShader&, const GpuMaterialBindings&, float mipBias);
        RenderHardware::Handle<RenderHardware::BindGroup>       GetBindlessMaterialGroup() const;
        RenderHardware::Handle<RenderHardware::BindGroupLayout> GetBindlessMaterialLayout() const;
        RenderHardware::Handle<RenderHardware::Shader>          GetBindlessShadowProgram(const ShaderData&);

        const GpuMaterialBindings* GetInstanceMaterialBindings(const GpuMaterialBindings&                   base,
                                                               const Ref<const InstanceMaterialParameters>& parameters);

        const RenderHardware::Handle<RenderHardware::Shader>&
        GetInstancedProgram(const RenderHardware::Handle<RenderHardware::Shader>& program);

        // Evicts resources not used for `unusedFrames` frames.
        void BeginFrame(uint64_t unusedFrames = 600);
        void BeginTextureStreaming(bool lowQuality);
        bool IsStreamingTextures() const { return m_TextureStreaming.Active(); }
        bool ForceStandardUber = false;
        struct StandardUsage
        {
            uint32_t Requested = 0, Specialized = 0, Fallback = 0;
        } StandardVariants;
        uint64_t DeferredMaterialDraws = 0;
        bool AsyncMaterialPipelines() const { return m_AsyncMaterialPipelines || !m_Preparing.expired(); }
        // Concurrent views keep preparation enabled until the last view finishes.
        std::shared_ptr<void> PrepareAsyncMaterials()
        {
            auto lease = m_Preparing.lock();
            if (!lease)
                m_Preparing = lease = std::make_shared<bool>(true);
            return lease;
        }
        void                  SetAsyncMaterialPipelines(bool value) { m_AsyncMaterialPipelines = value; }
        void                  SetHeadlessTextureWarmup(bool value) { m_HeadlessTextureWarmup = value; }
        void WantMaterialTextures(const GpuMaterialBindings& bindings, float projectedPixels, float uvSpan);
        void WantTexture(AssetID id, float projectedPixels, float uvSpan);
        KANS_API TextureStreamingStats GetTextureStreamingStats() const;
        void KeepShadersResident(const std::shared_ptr<const std::set<AssetID>>& shaders);

        void Clear();
        std::shared_ptr<ShadowResources> GetShadowFallback();
        RenderHardware::Handle<RenderHardware::Buffer>  GetEmptyClusterLights();
        RenderHardware::Handle<RenderHardware::Texture> GetWhiteAO();
        RenderHardware::Handle<RenderHardware::Texture> GetEmptyVolume();
        std::shared_ptr<AreaLightResources> GetAreaLightFallback();

        const ModelInstances* GetModel(AssetID id);
        KANS_API const GpuMesh*         GetMesh(const MeshKey& id, bool requireBuffers = true);
        std::shared_ptr<StaticGeometry> GetStaticGeometry(const MeshKey&, const GpuMesh&);
        // Exact CPU image of Main's palette, or the rest-pose cancellation palette when Main is unskinned.
        const std::vector<glm::mat4>& GetSkinningPaletteData(const Ref<const SkinningPose>&, const GpuMesh*);
        RenderHardware::Handle<RenderHardware::Buffer> GetSkinningPalette(const Ref<const SkinningPose>&,
                                                                          const GpuMesh* mesh = nullptr);
        const GpuMaterial*    GetMaterial(AssetID id);
        KANS_API Ref<Texture2D>   GetTexture(AssetID id, bool projectedDemand = false);
        KANS_API bool             PrepareStandardShader();
        KANS_API const GpuShader* GetShader(AssetID id);
        // Model-space bounds of a model's meshes; empty until the model and its
        // meshes are uploaded.
        KANS_API Bounds GetModelBounds(AssetID model);
        // Packed material parameters, using Standard for missing/pending/failed
        // custom Shaders. `standard` forces Standard for viewport debug views.
        KANS_API const GpuMaterialBindings* GetMaterialBindings(AssetID material, bool standard = false);

        struct EditableMeshStatistics
        {
            uint64_t Uploads = 0, Releases = 0;
            double   LastUploadMilliseconds = 0;
        };
        const EditableMeshStatistics& GetEditableMeshStatistics() const { return m_EditableStats; }
        size_t                        GetEditableMeshCount() const { return m_EditableMeshes.size(); }
        void                          WarnMaterialDomain(AssetID id, bool postList);
        AssetManager& GetAssetManager() { return m_Assets; }
        uint64_t                      GetMaterialSamplerRevision() const { return m_MaterialSamplerRevision; }

    private:
        void InvalidateTextureBindings();
        friend struct RenderAssetCacheProbe;
        template<typename T, typename Resource>
        struct Entry
        {
            Ref<const T>              Source;
            Ref<const T>              FailedSource;
            uint64_t                  Uploaded       = 0;
            uint64_t                  BuildAttempts = 0;
            uint64_t                  FailedRevision = 0;
            Scope<Resource>           Value;
            std::conditional_t<std::is_same_v<T, MeshAsset>, std::vector<Scope<Resource>>, std::monostate> Retired;
            uint64_t                  LastUsedFrame = 0;
            std::optional<AssetError> ReportedError;
        };
        template<typename T, typename Resource, typename Build>
        Resource* Resolve(std::unordered_map<AssetID, Entry<T, Resource>>& entries, AssetID id, Build&& build);

        struct RenderTextureState
        {
            // Detail used by the last one-shot draw, including nested producers.
            std::map<AssetID, uint32_t> StreamedExtents;
            bool DetailChanged = false;
            RenderTextureSchedule                            Schedule;
            std::weak_ptr<const MaterialParameterUniforms>   LastMaterialParameters;
            std::shared_ptr<const ShaderData>                Source, FailedSource;
            Scope<GpuShader>                                 Shader;
            RenderHardware::Handle<RenderHardware::Pipeline> Pipeline;
        };
        std::unordered_map<AssetID, RenderTextureState> m_RenderTextures;
        struct VideoTextureState
        {
            struct Staging
            {
                RenderHardware::Handle<RenderHardware::Buffer> Buffer;
                std::weak_ptr<RenderHardware::CommandList>     InFlight;
            };
            std::vector<Staging>                              Uploads;
            RenderHardware::Handle<RenderHardware::Texture>   Y, UV;
            RenderHardware::Handle<RenderHardware::BindGroup> Planes;
            RenderHardware::RenderingDesc                     Output;
            uint64_t                                          Pass = 0, Owner = 0, Stream = 0, Serial = 0;
        };
        std::unordered_map<AssetID, VideoTextureState>          m_VideoTextures;
        uint64_t                                                m_VideoPass = 0;
        RenderHardware::Handle<RenderHardware::Pipeline>        m_VideoPipeline;
        RenderHardware::Handle<RenderHardware::BindGroupLayout> m_VideoLayout;
        RenderHardware::Handle<RenderHardware::Sampler>         m_VideoSampler;
        void                                                    CreateVideoPipeline();
        void                                                    ClearVideoTexture(VideoTextureState&);
        std::map<std::weak_ptr<const MaterialParameterUniforms>,
                 RenderHardware::Handle<RenderHardware::Buffer>,
                 std::owner_less<>>
                                                        m_MaterialParameterBuffers;
        RenderHardware::Handle<RenderHardware::Buffer>  m_EmptyMaterialParameters;
        RenderHardware::Handle<RenderHardware::Buffer>  m_EmptyClusterLights;
        RenderHardware::Handle<RenderHardware::Texture> m_EmptyVolume;
        std::unordered_set<AssetID>                     m_PendingRenderTextures;
        std::unordered_set<AssetID>                     m_CameraDemand;
        std::unordered_set<AssetID> m_WarnedPost, m_WarnedMesh, m_WarnedNormalMaps;
        struct BindingsEntry
        {
            Ref<const MaterialDataAsset>  Material;
            Ref<const ShaderDataAsset>    Shader;
            Scope<GpuMaterialBindings>    Value;
            uint64_t                      LastUsedFrame = 0;
        };

        const GpuMaterialBindings* ResolveBindings(AssetID                      materialID,
                                                   Ref<const MaterialDataAsset> materialSource,
                                                   Ref<const ShaderDataAsset>   shaderSource,
                                                   bool                         standard);

        RenderHardware::Handle<RenderHardware::Sampler>                              m_MaterialSampler;
        std::unordered_map<AssetID, RenderHardware::Handle<RenderHardware::Sampler>> m_TextureSamplers;
        std::map<std::pair<RenderHardware::Filter, RenderHardware::AddressMode>,
                 RenderHardware::Handle<RenderHardware::Sampler>>
                                                                                     m_ProductSamplers;
        std::map<RenderHardware::Filter, RenderHardware::Handle<RenderHardware::Sampler>> m_TileSamplers;
        std::map<std::pair<RenderHardware::Handle<RenderHardware::Sampler>, float>,
                 RenderHardware::Handle<RenderHardware::Sampler>>
                                                                                     m_BiasedSamplers;
        std::array<Ref<Texture2D>, 3>                                      m_FallbackTextures;
        AssetManager&                                                                m_Assets;
        std::shared_ptr<AssetManager::TextureDemand>                                 m_SpriteDemand;
        std::shared_ptr<const int> m_MaterialPreparationOwner = std::make_shared<const int>(0);
        uint64_t                   m_MaterialSamplerRevision  = 0;
        std::shared_ptr<ShadowResources>                                             m_ShadowFallback;
        RenderHardware::Handle<RenderHardware::Texture>                              m_WhiteAO;
        std::shared_ptr<AreaLightResources>                                          m_AreaLightFallback;
        struct EditableEntry
        {
            std::weak_ptr<const RuntimeMesh> Source;
            Scope<GpuMesh>                   Value;
            std::optional<AssetError>        ReportedError;
        };
        struct StreamEntry
        {
            std::weak_ptr<const DynamicVertexStream> Source;
            std::vector<Scope<GpuMesh>>              Pool;
            GpuMesh*                                 Current = nullptr;
            uint64_t                                 Version = UINT64_MAX;
            std::vector<float>                       Lines;
            std::shared_ptr<struct PostSkinCache> Post;
        };
        std::map<const DynamicVertexStream*, StreamEntry>                  m_Streams;
        std::unordered_map<uint64_t, EditableEntry>                        m_EditableMeshes;
        EditableMeshStatistics                                             m_EditableStats;
        struct PaletteEntry
        {
            std::weak_ptr<const SkinningPose>                           Source;
            std::weak_ptr<RenderHardware::Buffer>                       MeshSource;
            std::vector<glm::mat4>                                      Packed;
            std::vector<float> MorphWeights;
            std::vector<int32_t>                                        ShapeIndices;
            uint64_t                                                    Version = UINT64_MAX, Frame = 0;
            RenderHardware::Handle<RenderHardware::Buffer>              Current;
            std::vector<RenderHardware::Handle<RenderHardware::Buffer>> Pool;
        };
        std::map<std::pair<const SkinningPose*, const GpuMesh*>, PaletteEntry> m_Palettes;
        struct InstanceBindingsEntry
        {
            std::weak_ptr<const InstanceMaterialParameters> Source;
            std::weak_ptr<RenderHardware::Buffer>           Base;
            std::vector<Scope<GpuMaterialBindings>>         Pool;
            std::vector<MaterialUniformBlock>               Scratch;
            uint64_t                                        LastUsedFrame = 0;
        };
        std::map<std::pair<const InstanceMaterialParameters*, const RenderHardware::Buffer*>, InstanceBindingsEntry>
                                                                           m_InstanceBindings;
        struct InstancedProgram
        {
            std::weak_ptr<RenderHardware::Shader>          Source;
            RenderHardware::Handle<RenderHardware::Shader> Variant;
        };
        std::unordered_map<const RenderHardware::Shader*, InstancedProgram> m_InstancedPrograms;
        std::shared_ptr<BindlessMaterialTable>                              m_BindlessMaterials;
        uint64_t                                                           m_Frame = 0;
        std::unordered_map<AssetID, Entry<ModelAsset, ModelInstances>>     m_Models;
        std::unordered_map<AssetID, Entry<MeshAsset, GpuMesh>>             m_Meshes;
        std::shared_ptr<StaticGeometryPool>                                 m_StaticGeometry;
        std::unordered_map<AssetID, Entry<MaterialDataAsset, GpuMaterial>> m_Materials;
        std::unordered_map<AssetID, Entry<TextureAsset, Ref<Texture2D>>>   m_Textures;
        std::vector<RenderHardware::Handle<RenderHardware::Buffer>>         m_PictureUploads;
        std::vector<std::byte>                                              m_PictureRows;
        TextureStreaming                                                    m_TextureStreaming;
        std::weak_ptr<void>                                                 m_Preparing;
        bool                                                                m_AsyncMaterialPipelines        = false;
        bool                                                                m_HeadlessTextureWarmup         = false;
        uint64_t                                                            m_AutomaticTextureBudget        = 0;
        uint64_t                                                            m_TextureBudgetFrame            = 0;
        double                                                              m_FullTextureUploadMilliseconds = 0;
        std::vector<std::weak_ptr<const std::set<AssetID>>>                 m_ResidentShaderSets;
        std::future<InstancedProgram>                                       m_StandardInstances;
        std::future<std::variant<GpuShader, AssetError>>                    m_StandardProgram;
        std::unordered_map<AssetID, Entry<ShaderDataAsset, GpuShader>>     m_Shaders;
        std::unordered_map<AssetID, BindingsEntry>                         m_Bindings;
        std::unordered_map<AssetID, BindingsEntry>                         m_StandardBindings;
    };

    // Uploads CPU mesh data to RHI buffers.
    [[nodiscard]] KANS_API std::variant<GpuMesh, AssetError>
                           UploadMesh(const MeshData& data, std::shared_ptr<RenderHardware::Device> device = {});
    // Converts a Model hierarchy to per-mesh model-space transforms.
    [[nodiscard]] std::variant<ModelInstances, AssetError> FlattenModel(const ModelData& data);
    // Maps imported material parameters and texture semantics to the engine PBR material.
    GpuMaterial MakeGpuMaterial(const MaterialData& data);
    // Packs a material into RHI uniform buffers; group 1 is resolved lazily with its textures.
    [[nodiscard]] KANS_API std::variant<GpuMaterialBindings, AssetError>
                           MakeGpuMaterialBindings(const MaterialData&                     material,
                                                   const ShaderData&                       shader,
                                                   std::shared_ptr<RenderHardware::Device> device = {});
} // namespace Kans
