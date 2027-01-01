#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <optional>
#include <atomic>
#include "Kans3D/Renderer/Resource/MeshKey.h"
#include <map>
#include <tuple>
#include <unordered_set>
#include "Kans3D/Asset/Asset.h"
#include "Kans3D/Core/UUID.h"
#include "Kans3D/Renderer/Graph/RenderGraph.h"

namespace Kans
{
    class RenderWorld;
    struct PendingRayMaterials;
    struct RayMaterialPrewarm
    {
        using Key = std::tuple<std::string, uint32_t, unsigned>;
        std::map<Key, RenderHardware::RayTracingHitGroup> Groups;
        std::map<AssetID, std::shared_ptr<const ShaderData>> Programs;
        std::atomic<size_t> Pending {0};
        // Written by independent workers and read after Pending reaches zero.
        std::map<Key, double> StageMilliseconds;
        std::weak_ptr<RenderHardware::Device> Device;
    };
    struct RenderView;
    struct BindlessMaterial;
    struct DeformationCache;
    class ViewTarget;

    // Vulkan accepts any shared bit. Bit 0 marks opaque geometry, bit 1 alpha-tested
    // geometry and bit 2 non-casters. Mixed instances set both geometry bits.
    class RayTracingScene
    {
    friend struct RenderFrame;
    public:
        enum class TraceKind
        {
            Shadow,
            AO,
            Reflection,
            Probe,
            Path
        };
        struct TraceState
        {
            RenderHardware::Handle<RenderHardware::RayTracingPipeline> Pipeline;
            RenderHardware::Handle<RenderHardware::ShaderBindingTable> Table;
            bool Provisional = false;
        };
        struct MaterialHit
        {
            std::shared_ptr<const ShaderData> Program;
            uint32_t                          Index;
            bool                              Standard, NonCaster;
            uint32_t                          Dither;
            std::string                       Parameters;
            // These identify provisional surfaces, independent of SBT layout and row contents.
            uint64_t Entity = 0, Root = 0;
            AssetID Material {};
            uint32_t Section = 0;
            bool MissingTexture = false, Caster = true, TestsOpacity = false;
            bool                              operator==(const MaterialHit& rhs) const
            {
                return Program == rhs.Program && Index == rhs.Index && Standard == rhs.Standard && NonCaster == rhs.NonCaster &&
                       Dither == rhs.Dither && Parameters == rhs.Parameters;
            }
        };
        // Shared pass caches also hold compute filters. Trace slots only need
        // layout metadata and are never submitted as compute pipelines.
        struct TraceLayout final : RenderHardware::ComputePipeline
        {
            RenderHardware::ComputePipelineDesc Desc;
            const RenderHardware::ComputePipelineDesc& GetDesc() const override { return Desc; }
        };
        static auto Layout(RenderHardware::ComputePipelineDesc desc)
        {
            auto result = std::make_shared<TraceLayout>();
            result->Desc = std::move(desc);
            return result;
        }
        static void Prewarm(RenderHardware::Device&, const std::vector<MaterialHit>&,
                            const std::shared_ptr<RayMaterialPrewarm>&);
        struct TraceCache;
        static KANS_API std::string HitStatus(const ShaderData&);
        static KANS_API std::string     HitSummary();
        KANS_API bool                   Compiling() const;
        const std::vector<MaterialHit>& MaterialHits() const { return m_Hits; }
        uint64_t MaterialHash() const { return m_MaterialHash; }
        using Pending = std::shared_ptr<PendingRayMaterials>;
        bool MaterialsPublished(Pending& pending, TraceKind kind);
        Pending ProvisionalMaterials(const RenderHardware::Handle<RenderHardware::ComputePipeline>& pipeline,
                                     TraceKind kind, const TraceState& state) const;
        uint64_t ShaderRowUpdates() const { return m_RowUpdates; }
        uint64_t CompileWaits() const { return m_CompileWaits; }
        struct CompilationStatistics
        {
            uint64_t Count = 0;
            double TotalMs = 0, LongestMs = 0;
        };
        CompilationStatistics CompilationStats() const { return m_CompileStats; }
        struct TextureRows;
        uint64_t   ShaderTableBuilds() const { return m_TableBuilds; }
        uint64_t   ProxyWarnings() const { return m_ProxyWarnings; }
        TraceState Trace(const RenderHardware::Handle<RenderHardware::ComputePipeline>& compute,
                         TraceKind                                                      kind,
                         std::optional<uint32_t> flags);
        struct SectionInfo
        {
            glm::mat4 Transform;
            glm::uvec4 Data; // material row, triangle count, first emitter, reserved
        };
        std::vector<SectionInfo> Surfaces;
        const auto& MaterialGroup() const { return m_Materials; }
        struct Record
        {
            uint32_t EntityLow, EntityHigh, Geometry, RenderLayers;
        };
        struct GeometryRecord
        {
            uint64_t Indices, Vertices;
            uint32_t IndexBytes, FirstIndex, UvOffset, VertexStride;
            uint32_t AlphaMaterial;
            float    AlphaFactor, Cutoff;
            uint32_t SurfaceIndex = UINT32_MAX;
            glm::vec4 Base {1}, Emission {0};
            uint32_t EmissionTexture = UINT32_MAX, NormalStride = 0;
            uint64_t  Normals = 0, Positions = 0;
            float     Time = 0, Wetness = 0;
            glm::vec4 SpriteRect {0}, SpriteColor {1}, SpriteRepeat {0}, SpriteNormal {0};
        };
        static_assert(sizeof(GeometryRecord) == 176);
        static bool          Available(const RenderHardware::Device&, const RenderWorld&);
        static bool          Declare(RenderGraph&,
                                     RenderWorld&,
                                     const RenderView&,
                                     ViewTarget&,
                                     const std::shared_ptr<RenderHardware::Device>&,
                                     RayTracingStatistics&, bool shadows = false);
        RayTracingStatistics Statistics() const;
        uint64_t ViewAllocations() const { return m_Allocations; }
        uint64_t RetainedBlasBytes() const { return m_RetainedBytes; }
        const auto&          Records() const { return m_Records; }
        const auto&          AlphaImages() const { return m_Images; }
        const auto&          Geometries() const { return m_Geometries; }
        const auto&          GeometryBuffer() const { return m_Sections; }
        const auto&          Instances() const { return m_Instances; }
        const auto&          InstanceBuffer() const { return m_Table; }
        const auto&          TopLevel() const { return m_Top; }

    private:
        uint64_t m_MaterialHash = 0;
        bool m_RequireRayMaterials = false;
        uint64_t m_RowUpdates = 0, m_CompileWaits = 0;
        CompilationStatistics m_CompileStats;
        std::shared_ptr<RayMaterialPrewarm> m_Prepared;
        uint64_t m_TableBuilds = 0, m_ProxyWarnings = 0;
        // Destroy all cached shader tables and libraries before the last device reference.
        std::shared_ptr<RenderHardware::Device> m_Device;
        std::vector<MaterialHit>                m_Hits;
        std::shared_ptr<TextureRows>            m_TextureRows;
        std::map<RenderHardware::Handle<RenderHardware::ComputePipeline>, std::shared_ptr<TraceCache>> m_TraceCache;
        struct Bottom
        {
            RenderHardware::Handle<RenderHardware::AccelerationStructure> Structure;
            std::shared_ptr<void>                                         PoolLease;
            std::shared_ptr<class FrameUniforms>                          AttributeLease;
            std::vector<uint32_t>                                         Connectivity;
            uint64_t                                                      WaitingSince = 0, PendingTriangles = 0;
            uint64_t                                                      LastUse = 0, LastFrame = 0, Credit = 0;
            uint64_t                                                      Version = 0, StreamVersion = 0;
            uint32_t                                                      Refits      = 0;
            float                                                         BuildVolume = 0;
            std::weak_ptr<const void>                                     Pose, Stream;
            std::vector<float>                                            Weights;
            std::vector<GeometryRecord>                                   Records;
            std::vector<std::shared_ptr<BindlessMaterial>>                Materials;
            RenderHardware::Handle<RenderHardware::Buffer>                Original, Indices;
            uint8_t                                                       Mask      = 0;
            bool                                                          Compacted = false;
        };
        void                                    Prepare(RenderGraph&, RenderWorld&, const RenderView&, uint64_t serial);
        void                                    Debug(RenderGraph&, const RenderView&, ViewTarget&, GraphBuffer);
        bool                                    m_Consumed = false;
        bool                                    m_BlasPending = false;
        using Selection = std::tuple<uint64_t, uint64_t, MeshKey, std::array<float, 16>, uint8_t>;
        std::vector<Selection> m_Selection;
        std::unordered_set<UUID> m_HiddenHierarchy;
        bool                     m_LayerLights = false;
        uint64_t                                m_Serial = 0, m_Preparation = 0;
        RayTracingStatistics                    m_Stats;
        std::weak_ptr<DeformationCache>         m_Deformations;
        using RigidKey = std::pair<std::shared_ptr<const void>, std::vector<uint32_t>>;
        struct Levels
        {
            uint64_t Seen = 0;
            std::map<uint8_t, Bottom> Items;
        };
        using DynamicKey = std::tuple<uint64_t, uint64_t, uint32_t, std::shared_ptr<const void>, std::vector<uint32_t>>;
        std::map<RigidKey, Levels> m_Bottoms;
        std::map<DynamicKey, Levels> m_Dynamic;
        std::vector<GeometryRecord>                                   m_Geometries;
        std::vector<RenderHardware::Handle<RenderHardware::Texture>>  m_Images;
        RenderHardware::Handle<RenderHardware::BindGroup>             m_Materials;
        std::vector<glm::mat4> m_PreviousTransforms, m_NormalMatrices;
        std::vector<Record>                                           m_Records;
        std::vector<RenderHardware::RayTracingInstance>               m_Instances;
        RenderHardware::Handle<RenderHardware::AccelerationStructure> m_Top;
        struct ViewResources
        {
            RenderHardware::Handle<RenderHardware::AccelerationStructure> Top;
            RenderHardware::Handle<RenderHardware::Buffer> Instances, Sections, Normals;
        };
        std::vector<std::vector<ViewResources>> m_Frames;
        size_t m_ViewIndex = 0;
        uint64_t m_Allocations = 0, m_RetainedBytes = 0;
        RenderHardware::Handle<RenderHardware::Buffer>                m_Table, m_Sections, m_Normals;
        RenderHardware::Handle<RenderHardware::ComputePipeline>       m_Pipeline, m_AlphaPipeline;
    };
} // namespace Kans
