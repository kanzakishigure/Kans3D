#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <exception>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>
#include "Kans3D/RHI/RHI.h"
#include "Kans3D/Renderer/RenderStatistics.h"

namespace Kans
{
    using GraphTexture = uint32_t;
    using GraphPass    = uint32_t;
    struct GraphBuffer
    {
        uint32_t              Index = uint32_t(-1);
        friend constexpr bool operator==(GraphBuffer a, GraphBuffer b) { return a.Index == b.Index; }
        friend constexpr bool operator!=(GraphBuffer a, GraphBuffer b) { return !(a == b); }
    };
    enum class GraphAccess
    {
        SampledRead,
        ColorWrite,
        ColorReadWrite,
        DepthWrite,
        DepthReadWrite,
        TransferRead,
        TransferWrite,
        StorageRead,
        StorageWrite,
        StorageReadWrite,
        IndirectRead,
        VertexRead,
        IndexRead,
        UniformRead
    };
    struct GraphUse
    {
        GraphTexture Texture  = uint32_t(-1);
        GraphAccess  Access   = GraphAccess::SampledRead;
        bool         IsBuffer = false;
        GraphUse()            = default;
        GraphUse(GraphTexture texture, GraphAccess access) : Texture(texture), Access(access) {}
        GraphUse(GraphBuffer buffer, GraphAccess access) : Texture(buffer.Index), Access(access), IsBuffer(true) {}
        bool operator==(const GraphUse& other) const
        {
            return Texture == other.Texture && Access == other.Access && IsBuffer == other.IsBuffer;
        }
    };
    struct CompiledResourceAccess
    {
        GraphPass   Pass;
        uint32_t    ExecutionIndex;
        GraphAccess Access;
    };
    struct CompiledGraphResource
    {
        std::string                         Name;
        RenderHardware::TextureDesc         Description;
        bool                                Imported;
        uint32_t                            PhysicalSlot = uint32_t(-1);
        std::vector<CompiledResourceAccess> Accesses; // Executed access sequence (used for allocation).
        GraphDebugID                        ID = 0;
        std::vector<CompiledResourceAccess> DeclaredAccesses; // Also includes culled passes, index == -1.
        bool                                IsBuffer = false;
        RenderHardware::BufferDesc          BufferDescription;
    };
    struct CompiledGraphPass
    {
        GraphDebugID           ID = 0;
        std::string            Name;
        uint32_t               ExecutionIndex = uint32_t(-1);
        bool                   Culled         = true;
        std::vector<GraphPass> Dependencies; // Includes RAW, WAR, WAW and explicit scheduling edges.
        std::vector<GraphUse>  Uses;
        GraphPassKind          Kind = GraphPassKind::Graphics;
    };
    class GraphCapture;
    // Retain one allocation per compatible physical slot, across graph instances/frames.
    // Release unmatched descriptions after allocation (submitted commands retain old images).
    class TransientTexturePool
    {
    public:
        using Factory =
            std::function<RenderHardware::Handle<RenderHardware::Texture>(const RenderHardware::TextureDesc&)>;
        std::vector<RenderHardware::Handle<RenderHardware::Texture>>
               Acquire(const std::vector<RenderHardware::TextureDesc>& descriptions, const Factory& create);
        size_t Size() const { return m_Textures.size(); }
        void   DiscardMultisampled();

    private:
        std::vector<RenderHardware::Handle<RenderHardware::Texture>> m_Textures;
    };
    class TransientBufferPool
    {
    public:
        using Factory =
            std::function<RenderHardware::Handle<RenderHardware::Buffer>(const RenderHardware::BufferDesc&)>;
        std::vector<RenderHardware::Handle<RenderHardware::Buffer>>
               Acquire(const std::vector<RenderHardware::BufferDesc>& descriptions, const Factory& create);
        size_t Size() const { return m_Buffers.size(); }

    private:
        std::vector<RenderHardware::Handle<RenderHardware::Buffer>> m_Buffers;
    };
    class RenderGraph;
    struct RenderGraphContext
    {
        RenderHardware::Device&                         Device;
        RenderHardware::CommandList&                    Commands;
        const RenderGraph&                              Graph;
        KANS_API RenderHardware::Handle<RenderHardware::Texture> Texture(GraphTexture texture) const;
        KANS_API RenderHardware::Handle<RenderHardware::Buffer> Buffer(GraphBuffer buffer) const;
    };
    class RenderGraph
    {
        struct CompiledPlan;

    public:
        class CompileCache
        {
        public:
            uint64_t FullCompiles() const { return m_FullCompiles; }
            uint64_t Reuses() const { return m_Reuses; }
            void     Invalidate() { m_Plans.clear(); }

        private:
            friend class RenderGraph;
            std::vector<std::shared_ptr<const CompiledPlan>> m_Plans;
            uint64_t                            m_FullCompiles = 0, m_Reuses = 0;
            size_t                              m_TextureImports = 0, m_BufferImports = 0;
        };
        using Record = std::function<void(RenderGraphContext&)>;
        using Prepare        = std::function<void(RenderHardware::Device&)>;
        using PrepareInOrder = std::function<Record(RenderHardware::Device&, const RenderGraph&)>;
        // A worker recorder and its preparation must be independent of other callbacks and safe
        // to run speculatively. Skip decisions and feature failure callbacks run in graph order.
        enum class Recording : uint8_t
        {
            Owner,
            Parallel
        };
        KANS_API GraphBuffer  ImportBuffer(std::string name, RenderHardware::Handle<RenderHardware::Buffer> buffer);
        KANS_API GraphBuffer  CreateBuffer(std::string name, RenderHardware::BufferDesc description);
        KANS_API void         ExportBuffer(GraphBuffer buffer);
        KANS_API GraphTexture ImportTexture(std::string name, RenderHardware::Handle<RenderHardware::Texture> texture);
        KANS_API GraphTexture CreateTexture(std::string name, RenderHardware::TextureDesc description);
        KANS_API GraphPass    AddPass(std::string           name,
                                      std::vector<GraphUse> uses,
                                      Record                record,
                                      bool                  sideEffect = false,
                                      GraphPassKind         kind       = GraphPassKind::Graphics,
                                      Recording             recording  = Recording::Owner);
        GraphPass    AddPass(std::string           name,
                             GraphPassKind         kind,
                             std::vector<GraphUse> uses,
                             Record                record,
                             bool                  sideEffect = false,
                             Recording             recording  = Recording::Owner)
        {
            return AddPass(std::move(name), std::move(uses), std::move(record), sideEffect, kind, recording);
        }
        KANS_API GraphPass AddRecordedPass(std::string                                         name,
                                           std::vector<GraphUse>                               uses,
                                           RenderHardware::Handle<RenderHardware::CommandList> commands,
                                           std::optional<double> cpuRecordMilliseconds = {},
                                           GraphPassKind         kind                  = GraphPassKind::Graphics);
        KANS_API void      DependsOn(GraphPass pass, GraphPass prerequisite);
        KANS_API void      AddUse(GraphPass pass, GraphUse use);
        // A single scheduling predecessor, without keeping its output alive. Replaces the previous one.
        KANS_API void OrderAfter(GraphPass pass, GraphPass predecessor);
        KANS_API void ExportTexture(GraphTexture texture);
        // Throws invalid_argument for invalid use or a cycle, including in culled passes.
        // No device calls: scheduling, culling, access sequences and alias plan are CPU only.
        KANS_API void ReserveDeclarations(const CompileCache& cache);
        KANS_API void Compile(CompileCache* cache = nullptr);
        KANS_API void Allocate(TransientTexturePool& pool, const TransientTexturePool::Factory& create);
        KANS_API void AllocateBuffers(TransientBufferPool& pool, const TransientBufferPool::Factory& create);
        KANS_API void Execute(RenderHardware::Device& device,
                              TransientTexturePool&   textures,
                              TransientBufferPool&    buffers,
                              FrameProfiler*          profiler = nullptr,
                              uint64_t                frame    = 0,
                              GraphCapture*           capture  = nullptr);
        // Install before pipeline construction to cover ExecuteImportedPrefix as well. Borrowed until ReleaseRecorders.
        void SetExecutionDebug(FrameProfiler* profiler, uint64_t frame, GraphCapture* capture = nullptr)
        {
            m_Profiler = profiler;
            m_Frame    = frame;
            m_Capture  = capture;
        }
        KANS_API void Execute(RenderHardware::Device& device,
                              TransientTexturePool&   pool,
                              FrameProfiler*          profiler = nullptr,
                              uint64_t                frame    = 0,
                              GraphCapture*           capture  = nullptr);
        // Run an imported-resource prefix without touching transient allocations.
        // Its access history survives subsequent pass additions and compilation.
        KANS_API void ExecuteImportedPrefix(RenderHardware::Device& device);
        // Zero uses KANS_RENDER_RECORD_WORKERS or defaults to one. More workers are capped by hardware.
        void SetRecordingWorkers(unsigned workers) { m_RecordingWorkers = workers; }
        // Estimate the number of draw commands before recording. Each indirect call counts once.
        void SetPassEstimatedDraws(GraphPass pass, uint64_t draws) { m_Passes.at(pass).EstimatedDraws = draws; }
        void                                      ReleaseRecorders()
        {
            for (auto& pass : m_Passes)
            {
                pass.Recorder = {};
                pass.PrepareRecording   = {};
                pass.OrderedPreparation = {};
                pass.PipelineFailure = {};
                pass.Skip            = {};
            }
            m_Profiler = nullptr;
            m_Capture  = nullptr;
        }
        std::weak_ptr<const void>                       Lifetime() const { return m_Lifetime; }
        KANS_API void GuardPipelineFailures(size_t                                  first,
                                            std::function<void(const std::string&)> failure,
                                            std::function<bool()>                   skip = {});
        // Prepare immutable inputs on the owner before running a recorder. Preparation may
        // allocate resources, but must be independent of the other passes' recording callbacks.
        void SetPassPreparation(GraphPass pass, Prepare prepare)
        {
            m_Passes.at(pass).PrepareRecording = std::move(prepare);
        }
        void SetOrderedPassPreparation(GraphPass pass, PrepareInOrder prepare)
        {
            m_Passes.at(pass).OrderedPreparation = std::move(prepare);
        }
        void SetPassPreparationMilliseconds(GraphPass pass, double milliseconds)
        {
            auto& entry                   = m_Passes.at(pass);
            entry.PreparationMilliseconds = milliseconds;
            entry.CpuRecordMilliseconds   = milliseconds;
        }
#ifndef KS_DIST
        // Apply a category to passes whose commands have no explicit category.
        void SetPassDrawCategory(GraphPass pass, RenderHardware::DrawCategory category)
        {
            m_Passes.at(pass).DrawCategory = category;
        }
#endif
        // Only for indirect arguments authored by the CPU. The RHI counts the submission.
        void SetPassIndirectGeometry(GraphPass pass, uint64_t triangles, uint64_t instances)
        {
            auto& recorded             = m_Passes.at(pass);
            recorded.IndirectTriangles = triangles;
            recorded.IndirectInstances = instances;
        }

        size_t                                    PassCount() const { return m_Passes.size(); }
        const std::vector<GraphPass>&                   ExecutionOrder() const { return Plan().Order; }
        const std::vector<CompiledGraphResource>&       Resources() const { return Plan().Resources; }
        const std::vector<CompiledGraphPass>&           Passes() const { return Plan().Passes; }
        const std::vector<PassStatistics>&              Statistics() const { return m_Statistics; }
        KANS_API double                                 PassRecordMilliseconds() const;
        const std::string&                        PassName(GraphPass pass) const { return m_Passes.at(pass).Name; }
        KANS_API RenderHardware::Handle<RenderHardware::Texture> Texture(GraphTexture texture) const;
        KANS_API RenderHardware::Handle<RenderHardware::Buffer> Buffer(GraphBuffer buffer) const;

    private:
        struct Resource
        {
            std::string                                     Name;
            RenderHardware::TextureDesc                     Description;
            RenderHardware::Handle<RenderHardware::Texture> Image;
            bool                                            Imported = false, Exported = false;
            bool                                            IsBuffer = false;
            RenderHardware::BufferDesc                      BufferDescription;
            RenderHardware::Handle<RenderHardware::Buffer>  Data;
        };
        struct Pass
        {
            std::string                                         Name;
            std::vector<GraphUse>                               Uses;
            Record                                              Recorder;
            bool                                                SideEffect;
            std::vector<GraphPass>                              Dependencies;
            RenderHardware::Handle<RenderHardware::CommandList> Commands;
            bool                                                Submitted = false;
            GraphPass                                           OrderPredecessor = GraphPass(-1);
            std::optional<double>                               CpuRecordMilliseconds;
            std::optional<RenderHardware::CommandStatistics>    Draws;
#ifndef KS_DIST
            RenderHardware::DrawCategory DrawCategory = RenderHardware::DrawCategory::Auxiliary;
#endif
            GraphPassKind                                       Kind = GraphPassKind::Graphics;
            Recording                                           RecordingMode = Recording::Owner;
            Prepare                                             PrepareRecording;
            PrepareInOrder                                      OrderedPreparation;
            double                                              PreparationMilliseconds = 0;
            std::function<void(const std::string&)>             PipelineFailure;
            std::function<bool()>                               Skip;
            uint64_t                                            IndirectTriangles = 0, IndirectInstances = 0;
            uint64_t                                            EstimatedDraws = 0;
        };
        struct CompiledPlan
        {
            struct PassKey
            {
                std::vector<GraphPass> Dependencies;
                GraphPass              OrderPredecessor;
                Recording              RecordingMode;
                bool                   SideEffect, Recorded;
            };
            // Pass and resource metadata are also part of the structural key.
            std::vector<PassKey>                     PassKeys;
            std::vector<bool>                        Exports;
            std::vector<GraphPass>                   Order;
            std::vector<CompiledGraphResource>       Resources;
            std::vector<CompiledGraphPass>           Passes;
            std::vector<RenderHardware::TextureDesc> TextureSlots;
            std::vector<RenderHardware::BufferDesc>  BufferSlots;
        };
        KANS_API const CompiledPlan&             Plan() const;
        KANS_API bool                            Matches(const CompiledPlan& plan) const;
        void                                     CompilePlan(CompiledPlan& plan) const;
        void                                     BindPlan(std::shared_ptr<const CompiledPlan> plan);
        std::vector<Resource>                    m_Resources;
        std::unordered_map<const RenderHardware::Buffer*, GraphBuffer>   m_ImportedBuffers;
        std::unordered_map<const RenderHardware::Texture*, GraphTexture> m_ImportedTextures;
        std::vector<Pass>                        m_Passes;
        std::shared_ptr<const CompiledPlan>                              m_Plan;
        TransientBufferPool                                        m_BufferPool;
        std::vector<GraphPass>                   m_Submitted;
        std::vector<PassStatistics>                                m_Statistics;
        RenderHardware::Handle<RenderHardware::TimestampQueryPool> m_Queries;
        KANS_API RenderHardware::Handle<RenderHardware::CommandList>
                 RecordPass(RenderHardware::Device& device, GraphPass pass, const Record* prepared = nullptr);
        KANS_API RenderHardware::Handle<RenderHardware::CommandList>
                 PrepareSubmission(RenderHardware::Device&                             device,
                                   GraphPass                                           pass,
                                   RenderHardware::Handle<RenderHardware::CommandList> commands,
                                   std::exception_ptr                                  recordingError);
        void     ExecuteOrder(RenderHardware::Device& device, bool importedPrefix);
        unsigned m_RecordingWorkers                          = 0;
        double   m_ParallelRecordAdjustment                  = 0;
        FrameProfiler*                           m_Profiler  = nullptr;
        GraphCapture*                            m_Capture   = nullptr;
        uint64_t                                 m_Frame     = 0;
        uint32_t                                 m_QueryBase = 0;
        void                                     BeginQueries(RenderHardware::Device& device);
        std::shared_ptr<const void>              m_Lifetime = std::make_shared<char>();
        bool                                     m_Compiled = false;
    };
} // namespace Kans
