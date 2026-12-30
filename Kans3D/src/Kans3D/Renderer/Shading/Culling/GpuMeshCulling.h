#pragma once

#include "Kans3D/Renderer/Graph/RenderGraph.h"
#include "Kans3D/Renderer/Passes/HiZ.h"
#include "Kans3D/Renderer/Shading/Pipeline/MeshInstances.h"

namespace Kans
{
    struct Bounds;
    struct ShadowClusterInput
    {
        const struct GpuMesh* Mesh;
        uint32_t Slot, Section, Lod, VertexOffset;
        bool Cone;
        RenderHardware::Handle<RenderHardware::Buffer> Positions;
        uint32_t Stride = 0;
    };

    struct GpuMeshInstance
    {
        InstanceMatrices Matrices {};
        glm::vec4        Lower {0}; // Lower.w marks valid bounds.
        glm::vec3        Upper {0};
        uint32_t         Sections = 0;

        static GpuMeshInstance Make(const glm::mat4&       transform,
                                    const Bounds&          bounds,
                                    uint32_t               sections,
                                    const GpuMeshInstance* previous = nullptr);
    };

    // One device-local source per view and candidate list. The mirror identifies dirty slots.
    class GpuMeshSource
    {
    public:
        GraphBuffer            Update(RenderGraph&, RenderHardware::Device&, std::vector<GpuMeshInstance>);
        const GpuMeshInstance* Previous(size_t index) const
        {
            return index < m_Mirror.size() ? &m_Mirror[index] : nullptr;
        }
        size_t UploadedSlots() const { return m_UploadedSlots; }
        void   Begin() { m_UploadedSlots = 0; }
        void   Invalidate() { m_Mirror.clear(); }

    private:
        RenderHardware::Handle<RenderHardware::Buffer> m_Buffer;
        std::vector<GpuMeshInstance>                   m_Mirror;
        size_t                                         m_UploadedSlots = 0;
    };

    struct GpuMeshCullPassStats
    {
        std::string                  Name;
        uint64_t                     Tested = 0, InFrustum = 0, Visible = 0;
        uint64_t                     TestedSections = 0, InFrustumSections = 0, VisibleSections = 0;
        uint64_t                     Draws = 0, Triangles = 0, RecordedDraws = 0;
        RenderHardware::DrawCategory Category = RenderHardware::DrawCategory::Auxiliary;
        uint64_t VisibleMeshlets = 0;
        std::array<uint64_t, 4>      TrianglesByLod {};
    };

    struct GpuMeshCullFrameStats
    {
        uint64_t                                         Frame = 0;
        CullingStatistics                                Camera;
        std::optional<RenderHardware::CommandStatistics> Draws;
        RenderHardware::DrawCategoryTotals               DrawCategories {};
        std::vector<ShadowPassStatistics>                Shadows;
        std::vector<GpuMeshCullPassStats>                Passes;
        bool                                             Detailed = false;
    };

    class GpuMeshCullPass
    {
    public:
        struct Draw
        {
            UniformRange                                   Instances;
            RenderHardware::Handle<RenderHardware::Buffer> Arguments;
            size_t                                         ArgumentOffset = 0, CountOffset = 0;
            uint32_t                                       Commands = 1, Stride = 0;
        };
        explicit GpuMeshCullPass(size_t capacity = 0, bool reuseBatchTable = false);

        template<class GetSlot>
        Draw Add(const MeshInstanceBatches::Batch& group,
                 GetSlot                           slot,
                 uint32_t                          firstIndex,
                 uint32_t                          indexCount,
                 bool                              split = false,
                 uint8_t                           lod   = 0, uint32_t meshlets = 0)
        {
            auto draw = BeginDraw();
            Append(draw, group, slot, firstIndex, indexCount, 0, split, lod, meshlets);
            return EndDraw(draw);
        }

        Draw     BeginDraw() const;
        Draw     EndDraw(Draw);
        uint32_t MaxDrawCount() const { return m_MaxDrawCount; }

        template<class GetSlot>
        void Append(Draw&                             draw,
                    const MeshInstanceBatches::Batch& group,
                    GetSlot                           slot,
                    uint32_t                          firstIndex,
                    uint32_t                          indexCount,
                    int32_t                           vertexOffset,
                    bool                              split = false,
                    uint8_t                           lod   = 0, uint32_t meshlets = 0)
        {
            const auto start = m_Instances;
            m_Instances += group.Count();
            if (!m_ReusesBatchTable)
            {
                m_Slots.push_back(uint32_t(slot(group.First)));
                for (auto index : group.Rest)
                    m_Slots.push_back(uint32_t(slot(index)));
            }
            if (meshlets && m_CommandMeshlets.empty())
                m_CommandMeshlets.resize(m_Batches.size());
            AppendCommands(draw, start, group.Count(), firstIndex, indexCount, vertexOffset, split, lod);
            if (meshlets || !m_CommandMeshlets.empty())
                m_CommandMeshlets.resize(m_Batches.size(), meshlets);
        }
        bool Empty() const { return m_Batches.empty(); }

    private:
        struct Batch
        {
            uint32_t Start, Count, FirstIndex, IndexCount, FirstInstance;
            int32_t  VertexOffset;
            uint32_t SubmissionCount;
        };

    public:
        class BatchTable
        {
            std::vector<Batch>                             Batches;
            std::vector<uint32_t>                          Slots;
            RenderHardware::Handle<RenderHardware::Buffer> Buffer;
            friend class GpuMeshCulling;
        };

    private:
        void AppendCommands(Draw&,
                            uint32_t start,
                            uint32_t count,
                            uint32_t firstIndex,
                            uint32_t indexCount,
                            int32_t  vertexOffset,
                            bool     split,
                            uint8_t  lod);

        RenderHardware::Handle<RenderHardware::Buffer> m_Compacted, m_Arguments;
        std::vector<Batch>                             m_Batches;
        std::vector<uint32_t>                          m_Slots;
        std::vector<std::pair<uint32_t, uint32_t>>     m_MultiDraws;
        std::vector<uint8_t>                           m_CommandLods;
        std::vector<uint32_t>                          m_CommandMeshlets;
        uint32_t                                       m_Instances        = 0;
        uint32_t                                       m_InstanceBase = 0, m_CommandBase = 0;
        uint32_t                                       m_MaxDrawCount     = 1;
        bool                                           m_ReusesBatchTable = false;
        friend class GpuMeshCulling;
    };

    struct ShadowClusterDraw
    {
        GpuMeshCullPass::Draw Draw;
        RenderHardware::Handle<RenderHardware::Buffer> Indices;
    };
    inline constexpr uint32_t ClusterFeedbackSamples = 3;
    void PollShadowClusters(struct RenderFrame&, const std::shared_ptr<struct ShadowClusterStorage>&);
    ShadowClusterDraw CullShadowClusters(RenderGraph&, struct RenderFrame&, std::shared_ptr<struct ShadowClusterStorage>&,
                                         GraphBuffer, const std::vector<ShadowClusterInput>&, glm::mat4, glm::vec4,
                                         unsigned, std::vector<GraphUse>&, const std::shared_ptr<uint32_t>&);

    class GpuMeshCulling
    {
    public:
        struct ShadowBatch;
        static bool                  Fits(RenderHardware::Device&, size_t instances);
        void            Begin(uint64_t frame);
        void            Finish(FrameStatistics& statistics, bool detailed);
        void            Invalidate();
        GpuMeshCullPass Prepare(RenderHardware::Device&, size_t capacity, bool reuseBatchTable = false);
        void                         Schedule(RenderGraph&,
                                              RenderHardware::Device&,
                                              GpuMeshCullPass,
                                              GraphBuffer            source,
                                              const glm::mat4&       frustum,
                                              std::vector<GraphUse>& drawUses,
                                              std::string            name,
                                              RenderHardware::DrawCategory,
                                              GraphTexture                                    depthPyramid = GraphTexture(-1),
                                              const glm::mat4&                                projection = glm::mat4(1),
                                              RenderHardware::Handle<RenderHardware::Buffer>* sharedBatches = nullptr,
                                              GpuMeshCullPass::BatchTable*                    cameraTable   = nullptr,
                                              std::shared_ptr<FrameUniforms>                  storage       = {});
        std::shared_ptr<ShadowBatch> BeginShadowBatch(RenderGraph&,
                                                      RenderHardware::Device&,
                                                      GraphBuffer source,
                                                      size_t      casters,
                                                      size_t      views,
                                                      bool        cache);
        GpuMeshCullPass PrepareShadowView(RenderHardware::Device&, size_t capacity, const ShadowBatch&, bool reuse);
        void            AddShadowView(ShadowBatch&,
                                      GpuMeshCullPass,
                                      const glm::mat4&         frustum,
                                      std::vector<GraphUse>&   drawUses,
                                      std::string              name,
                                      std::optional<uint32_t>& tableOffset);
        void            ScheduleShadowBatch(RenderGraph&, RenderHardware::Device&, ShadowBatch&);
        uint64_t        Frame() const { return m_Current.Frame; }
        const std::shared_ptr<const GpuMeshCullFrameStats>& Latest() const { return m_Latest; }

        GpuMeshSource                                   Camera, Shadows;
        HiZState                                        OcclusionHiZ;
        RenderHardware::Handle<RenderHardware::Texture> SeedDepth, SeedColor;

    private:
        struct Outputs
        {
            RenderHardware::Handle<RenderHardware::Buffer> Instances, Arguments;
        };
        struct Sample
        {
            GpuMeshCullPassStats                           Stats;
            RenderHardware::Handle<RenderHardware::Buffer> Readback;
            uint32_t                                       Commands = 0;
            std::vector<std::pair<uint32_t, uint32_t>>     MultiDraws;
            size_t                                         ReadbackOffset = 0;
            std::vector<uint8_t>                           CommandLods;
            std::vector<uint32_t>                          CommandMeshlets;
        };
        struct PendingFrame
        {
            uint64_t                                         Frame = 0;
            CullingStatistics                                Camera;
            std::optional<RenderHardware::CommandStatistics> Draws;
            RenderHardware::DrawCategoryTotals               DrawCategories {};
            std::vector<ShadowPassStatistics>                Shadows;
            std::vector<Sample>                              Samples;
            bool                                             Detailed = false;
        };
        Outputs                                                                m_Outputs;
        Outputs                                                                m_ShadowOutputs;
        std::vector<PendingFrame>                                              m_Pending;
        PendingFrame                                                           m_Current;
        std::shared_ptr<const GpuMeshCullFrameStats>                           m_Latest;
        std::array<RenderHardware::Handle<RenderHardware::ComputePipeline>, 2> m_Pipelines;
        RenderHardware::Handle<RenderHardware::ComputePipeline>                m_ShadowPipeline;
        RenderHardware::Handle<RenderHardware::Sampler>                        m_Point;
    };
} // namespace Kans
