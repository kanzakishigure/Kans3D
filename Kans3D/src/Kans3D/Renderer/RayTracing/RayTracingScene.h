#pragma once
#include <map>
#include <tuple>
#include "Kans3D/Renderer/Graph/RenderGraph.h"

namespace Kans
{
    class RenderWorld;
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
        };
        struct MaterialHit
        {
            std::shared_ptr<const ShaderData> Program;
            uint32_t                          Index;
            bool                              Standard, NonCaster;
            uint32_t                          Dither;
            std::string                       Parameters;
            bool                              operator==(const MaterialHit& rhs) const
            {
                return Program == rhs.Program && Index == rhs.Index && Standard == rhs.Standard && NonCaster == rhs.NonCaster &&
                       Dither == rhs.Dither && Parameters == rhs.Parameters;
            }
        };
        struct TraceCache;
        struct TextureRows;
        uint64_t   ShaderTableBuilds() const { return m_TableBuilds; }
        uint64_t   ProxyWarnings() const { return m_ProxyWarnings; }
        TraceState Trace(const RenderHardware::Handle<RenderHardware::ComputePipeline>& compute,
                         TraceKind                                                      kind,
                         const std::function<std::string()>&                            source);
        struct SectionInfo
        {
            glm::mat4 Transform;
            glm::uvec4 Data; // material row, triangle count, first emitter, reserved
        };
        std::vector<SectionInfo> Surfaces;
        const auto& MaterialGroup() const { return m_Materials; }
        struct Record
        {
            uint32_t EntityLow, EntityHigh, Geometry, FirstMaterialSlot;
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
        };
        static_assert(sizeof(GeometryRecord) == 112);
        static bool          Available(const RenderHardware::Device&, const RenderWorld&);
        static bool          Declare(RenderGraph&,
                                     RenderWorld&,
                                     const RenderView&,
                                     ViewTarget&,
                                     const std::shared_ptr<RenderHardware::Device>&,
                                     RayTracingStatistics&, bool shadows = false);
        RayTracingStatistics Statistics() const;
        const auto&          Records() const { return m_Records; }
        const auto&          AlphaImages() const { return m_Images; }
        const auto&          Geometries() const { return m_Geometries; }
        const auto&          GeometryBuffer() const { return m_Sections; }
        const auto&          Instances() const { return m_Instances; }
        const auto&          InstanceBuffer() const { return m_Table; }
        const auto&          TopLevel() const { return m_Top; }

    private:
        uint64_t m_TableBuilds = 0, m_ProxyWarnings = 0;
        // Destroy all cached shader tables and libraries before the last device reference.
        std::shared_ptr<RenderHardware::Device> m_Device;
        bool                                    m_UsePipeline = false;
        std::vector<MaterialHit>                m_Hits;
        std::shared_ptr<TextureRows>            m_TextureRows;
        std::map<RenderHardware::Handle<RenderHardware::ComputePipeline>, std::shared_ptr<TraceCache>> m_TraceCache;
        struct Bottom
        {
            RenderHardware::Handle<RenderHardware::AccelerationStructure> Structure;
            std::shared_ptr<void>                                         PoolLease;
            uint64_t                                                      LastUse = 0, Credit = 0;
            uint64_t                                                      Version = 0, StreamVersion = 0;
            uint32_t                                                      Refits      = 0;
            float                                                         BuildVolume = 0;
            std::weak_ptr<const void>                                     Pose, Stream;
            std::vector<float>                                            Weights;
            std::vector<GeometryRecord>                                   Records;
            std::vector<std::shared_ptr<BindlessMaterial>>                Materials;
            RenderHardware::Handle<RenderHardware::Buffer>                Original, Indices;
            uint8_t                                                       Mask      = 0;
            uint32_t                                                      FirstSlot = 0;
            bool                                                          Compacted = false;
        };
        void                                    Prepare(RenderGraph&, RenderWorld&, const RenderView&, uint64_t serial);
        void                                    Debug(RenderGraph&, const RenderView&, ViewTarget&, GraphBuffer);
        bool                                    m_Consumed = false;
        uint64_t                                m_Serial = 0, m_Preparation = 0;
        RayTracingStatistics                    m_Stats;
        std::weak_ptr<DeformationCache>         m_Deformations;
        using RigidKey = std::pair<std::shared_ptr<const void>, std::vector<uint32_t>>;
        std::map<RigidKey, Bottom>                                    m_Bottoms;
        std::map<std::tuple<uint64_t, uint64_t, uint32_t>, Bottom>    m_Dynamic;
        std::vector<GeometryRecord>                                   m_Geometries;
        std::vector<RenderHardware::Handle<RenderHardware::Texture>>  m_Images;
        RenderHardware::Handle<RenderHardware::BindGroup>             m_Materials;
        std::vector<Record>                                           m_Records;
        std::vector<RenderHardware::RayTracingInstance>               m_Instances;
        RenderHardware::Handle<RenderHardware::AccelerationStructure> m_Top;
        std::vector<RenderHardware::Handle<RenderHardware::Buffer>>   m_InstanceUploads, m_SectionUploads, m_NormalUploads;
        RenderHardware::Handle<RenderHardware::Buffer>                m_Table, m_Sections, m_Normals;
        RenderHardware::Handle<RenderHardware::ComputePipeline>       m_Pipeline, m_AlphaPipeline;
    };
} // namespace Kans
