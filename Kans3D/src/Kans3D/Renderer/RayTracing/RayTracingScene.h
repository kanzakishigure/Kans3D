#pragma once
#include "Kans3D/Renderer/Graph/RenderGraph.h"

namespace Kans
{
    class RenderWorld;
    struct RenderView;
    class ViewTarget;

    // Vulkan tests any shared bit. Non-casters use only bit 2 so 0x03 excludes them.
    // Bit 0 is opaque, bit 1 reserved for alpha testing. Use 0xff for all instances.
    class RayTracingScene
    {
    public:
        struct Record
        {
            uint32_t EntityLow, EntityHigh, Geometry, FirstMaterialSlot;
        };
        static bool Available(const RenderHardware::Device&, const RenderWorld&);
        static bool Declare(RenderGraph&,
                            RenderWorld&,
                            const RenderView&,
                            ViewTarget&,
                            const std::shared_ptr<RenderHardware::Device>&,
                            RayTracingStatistics&);
        const auto& Statistics() const { return m_Stats; }
        const auto& Records() const { return m_Records; }
        const auto& Instances() const { return m_Instances; }
        const auto& InstanceBuffer() const { return m_Table; }
        const auto& TopLevel() const { return m_Top; }

    private:
        struct Bottom
        {
            RenderHardware::Handle<RenderHardware::AccelerationStructure> Structure;
            std::shared_ptr<void>                                         PoolLease;
            uint64_t                                                      LastUse = 0, Credit = 0;
            uint32_t                                                      Geometry  = 0;
            bool                                                          Compacted = false;
        };
        void                                    Prepare(RenderGraph&, RenderWorld&, const RenderView&, uint64_t serial);
        void                                    Debug(RenderGraph&, const RenderView&, ViewTarget&, GraphBuffer);
        std::shared_ptr<RenderHardware::Device> m_Device;
        bool                                    m_Consumed = false;
        uint64_t                                m_Serial = 0, m_Preparation = 0;
        RayTracingStatistics                    m_Stats;
        std::unordered_map<std::shared_ptr<const void>, Bottom>       m_Bottoms;
        std::vector<Record>                                           m_Records;
        std::vector<RenderHardware::RayTracingInstance>               m_Instances;
        RenderHardware::Handle<RenderHardware::AccelerationStructure> m_Top;
        RenderHardware::Handle<RenderHardware::Buffer>                m_Table, m_Sections, m_Normals;
        RenderHardware::Handle<RenderHardware::ComputePipeline>       m_Pipeline;
    };
} // namespace Kans
