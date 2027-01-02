#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <future>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
#include <variant>

namespace Kans
{
    struct ShaderData;
    struct ShaderProgramCode;
}

namespace Kans::RenderHardware
{
    template<class T>
    using Handle = std::shared_ptr<T>;

    enum class BufferUsage : uint32_t
    {
        Vertex          = 1,
        Index           = 2,
        Uniform         = 4,
        Storage         = 8,
        CopySource      = 16,
        CopyDestination = 32,
        Indirect        = 64,
        AccelerationStructureInput = 128
    };
    enum class TextureUsage : uint32_t
    {
        Sampled         = 1,
        RenderTarget    = 2,
        DepthStencil    = 4,
        CopySource      = 8,
        CopyDestination = 16,
        Storage         = 32
    };
    constexpr BufferUsage  operator|(BufferUsage a, BufferUsage b) { return BufferUsage(uint32_t(a) | uint32_t(b)); }
    constexpr TextureUsage operator|(TextureUsage a, TextureUsage b) { return TextureUsage(uint32_t(a) | uint32_t(b)); }
    enum class MemoryUsage
    {
        DeviceLocal,
        Upload,
        Readback
    };
    enum class Format
    {
        RGBA8Unorm,
        RGBA8Srgb,
        RGBA16Float,
        RGBA32Float,
        RG8Unorm,
        R32Uint,
        R8Unorm,
        Depth32Float,
        Depth24Stencil8,
        R32Float,
        RG16Float,
        R16Float,
        BC1Unorm,
        BC1Srgb,
        BC4Unorm,
        BC5Unorm,
        BC3Unorm,
        BC3Srgb,
        BC7Unorm,
        BC7Srgb,
        BC6HUfloat
    };
    constexpr uint32_t TextureBlockExtent(Format format)
    {
        return format >= Format::BC1Unorm && format <= Format::BC6HUfloat ? 4u : 1u;
    }
    constexpr uint32_t TextureBlockCount(uint32_t texels, uint32_t blockExtent)
    {
        return texels / blockExtent + (texels % blockExtent != 0);
    }
    enum class TextureDimension
    {
        Texture2D,
        Cube,
        Texture3D,
        CubeArray,
        Texture2DArray
    };
    enum class Filter
    {
        Nearest,
        Linear
    };
    enum class AddressMode
    {
        Repeat,
        ClampToEdge,
        MirrorRepeat
    };
    enum class BindingType
    {
        UniformBuffer,
        SampledTexture,
        Sampler,
        CombinedTextureSampler,
        StorageBuffer,
        ReadOnlyStorageBuffer,
        StorageTexture,
        AccelerationStructure
    };
    enum class VertexFormat
    {
        Float,
        Float2,
        Float3,
        Float4,
        Uint,
        Uint2,
        Uint3,
        Uint4,
        Unorm8x4
    };
    enum class Topology
    {
        TriangleList,
        TriangleStrip,
        LineList,
        PointList
    };
    enum class CullMode
    {
        None,
        Front,
        Back
    };
    enum class FrontFace
    {
        CounterClockwise,
        Clockwise
    };
    enum class PolygonMode
    {
        Fill,
        Line
    };
    enum class CompareOp
    {
        Never,
        Less,
        Equal,
        LessEqual,
        Greater,
        NotEqual,
        GreaterEqual,
        Always
    };
    enum class StencilOp
    {
        Keep,
        Zero,
        Replace,
        IncrementClamp,
        DecrementClamp,
        Invert,
        IncrementWrap,
        DecrementWrap
    };
    enum class BlendFactor
    {
        Zero,
        One,
        SourceColor,
        OneMinusSourceColor,
        SourceAlpha,
        OneMinusSourceAlpha,
        DestinationColor,
        OneMinusDestinationColor,
        DestinationAlpha,
        OneMinusDestinationAlpha
    };
    enum class BlendOp
    {
        Add,
        Subtract,
        ReverseSubtract,
        Min,
        Max
    };
    enum class LoadOp
    {
        Load,
        Clear,
        Discard
    };
    enum class StoreOp
    {
        Store,
        Discard
    };
    enum class IndexType
    {
        Uint16,
        Uint32
    };
    enum class ClipYDirection
    {
        Up,
        Down
    };
    enum class DepthRange
    {
        MinusOneToOne,
        ZeroToOne
    };
    enum class FramebufferOrigin
    {
        LowerLeft,
        UpperLeft
    };

    struct CoordinateConventions
    {
        ClipYDirection ClipY;
        DepthRange     Depth;
        // Viewport, scissor and tightly packed texture-copy row zero use this origin.
        FramebufferOrigin Origin;
    };
    struct DeviceDesc
    {
        uint32_t FramesInFlight = 2;
    };
    struct HeapMemoryStatistics
    {
        uint64_t BudgetBytes = 0, UsageBytes = 0, AllocationBytes = 0;
        bool     DeviceLocal = false;
    };
    struct DeviceFrameCounters
    {
        uint64_t            PipelineBinds = 0, DescriptorSetBinds = 0, PipelineCompiles = 0;
        uint64_t            BufferUploads = 0, BufferUploadBytes = 0, TextureUploads = 0, TextureUploadBytes = 0;
        uint64_t            FenceWaitNanoseconds = 0, AcquireWaitNanoseconds = 0, PresentWaitNanoseconds = 0;
        uint64_t            ImGuiDrawCalls = 0, ImGuiTriangles = 0;
        uint64_t Builds = 0, Updates = 0, Compactions = 0, TrianglesBuilt = 0;
        DeviceFrameCounters Since(const DeviceFrameCounters& earlier) const
        {
            return {PipelineBinds - earlier.PipelineBinds,
                    DescriptorSetBinds - earlier.DescriptorSetBinds,
                    PipelineCompiles - earlier.PipelineCompiles,
                    BufferUploads - earlier.BufferUploads,
                    BufferUploadBytes - earlier.BufferUploadBytes,
                    TextureUploads - earlier.TextureUploads,
                    TextureUploadBytes - earlier.TextureUploadBytes,
                    FenceWaitNanoseconds - earlier.FenceWaitNanoseconds,
                    AcquireWaitNanoseconds - earlier.AcquireWaitNanoseconds,
                    PresentWaitNanoseconds - earlier.PresentWaitNanoseconds,
                    ImGuiDrawCalls - earlier.ImGuiDrawCalls,
                    ImGuiTriangles - earlier.ImGuiTriangles,
                    Builds - earlier.Builds, Updates - earlier.Updates, Compactions - earlier.Compactions,
                    TrianglesBuilt - earlier.TrianglesBuilt};
        }
    };
    struct DeviceMemoryProfile
    {
        // Vulkan exposes at most 16 heaps. Only the first HeapCount entries are populated.
        std::array<HeapMemoryStatistics, 16> Heaps {};
        uint32_t                             HeapCount         = 0;
        bool                                 DriverBudget      = false;
        uint64_t                             RenderTargetBytes = 0;
        uint64_t                             ProductTextureBytes = 0, MeshBytes = 0;
    };
    struct DeviceStats
    {
        // Native allocations, including allocations awaiting safe destruction.
        uint64_t LiveResources = 0, PendingDestructions = 0;
        // Actual allocator allocation sizes, including deferred frees; not heap budgets.
        std::optional<uint64_t> TextureBytes, BufferBytes;
    };
    struct BufferDesc
    {
        size_t      Bytes  = 0;
        BufferUsage Usage  = BufferUsage::Vertex;
        MemoryUsage Memory = MemoryUsage::DeviceLocal;
        std::string DebugName {};
        bool        MeshBuffer = false;
    };
    struct TextureDesc
    {
        uint32_t         Width = 1, Height = 1, MipLevels = 1;
        TextureDimension Dimension   = TextureDimension::Texture2D;
        Format           PixelFormat = Format::RGBA8Unorm;
        TextureUsage     Usage       = TextureUsage::Sampled;
        uint32_t         ArrayLayers = 1; // Cube uses 1. CubeArray counts faces (6 * slice + face).
        uint32_t         Samples     = 1; // 1, 2, 4 or 8. Multisampled images have one mip and are 2D.
        uint32_t         Depth       = 1; // 3D extent; array layers must be one for Texture3D.
        std::string      DebugName {};
        bool             ProductTexture = false;
    };
    struct SamplerDesc
    {
        Filter      Min = Filter::Linear, Mag = Filter::Linear, Mip = Filter::Linear;
        AddressMode U = AddressMode::Repeat, V = AddressMode::Repeat, W = AddressMode::Repeat;
        float       MinLod = 0, MaxLod = 1000;
        bool        CompareEnabled = false;
        CompareOp   Compare        = CompareOp::LessEqual;
        float       MipLodBias     = 0;
    };
    class Resource
    {
    public:
        virtual ~Resource() = default;
    };
    class Buffer : public Resource
    {
    public:
        // Shader buffer reference for acceleration structure inputs. Zero when unavailable.
        virtual uint64_t GetDeviceAddress() const { return 0; }
        virtual const BufferDesc& GetDesc() const = 0;
        // Upload buffers only. The caller must not overwrite a recorded or in-flight range.
        virtual void Write(size_t offset, const void* data, size_t bytes) = 0;
        // Readback buffers only, after WaitIdle or retirement of the frame using it.
        // Read returns owned bytes, rather than a pointer with backend-specific map lifetime.
        virtual std::vector<uint8_t> Read(size_t offset, size_t bytes) const = 0;
        virtual bool IsReadbackReady() const { return false; } // Nonblocking; false on unsupported backends.
    };
    struct RayTracingCapabilities
    {
        bool AccelerationStructures = false, RayQuery = false;
        uint64_t MaxInstances = 0, MaxPrimitives = 0, MaxGeometries = 0;
        uint32_t ScratchAlignment = 0;
        bool RayTracingPipeline = false, PipelineLibrary = false, TraceRaysIndirect = false;
        uint32_t ShaderGroupHandleSize = 0, ShaderGroupHandleAlignment = 0, ShaderGroupBaseAlignment = 0;
        bool InvocationReorderNV = false;
        uint32_t MaxRecursionDepth = 0, MaxRayHitAttributeSize = 0, MaxShaderGroupStride = 0, MaxRayDispatchInvocationCount = 0;
    };
    struct RayTracingGeometryDesc
    {
        Handle<Buffer> Vertices;
        size_t VertexOffset = 0;
        uint32_t VertexStride = 0, VertexCount = 0;
        Handle<Buffer> Indices;
        size_t IndexOffset = 0;
        IndexType Type = IndexType::Uint32;
        uint32_t IndexCount = 0;
        bool Opaque = true;
    };
    struct BottomLevelDesc
    {
        std::vector<RayTracingGeometryDesc> Geometries;
        bool AllowUpdate = false, AllowCompaction = false, PreferFastTrace = true;
        std::string DebugName;
    };
    struct TopLevelDesc
    {
        uint32_t MaxInstances = 0;
        bool AllowUpdate = false;
        std::string DebugName;
    };
    using AccelerationStructureDesc = std::variant<BottomLevelDesc, TopLevelDesc>;
    class AccelerationStructure : public Resource
    {
    public:
        virtual const AccelerationStructureDesc& GetDesc() const = 0;
        virtual uint64_t GetAllocationBytes() const = 0;
        virtual std::optional<uint64_t> GetCompactedBytes() const = 0;
    };
    struct RayTracingInstance
    {
        float Transform[3][4] {{1,0,0,0},{0,1,0,0},{0,0,1,0}};
        uint32_t CustomIndex = 0;
        uint8_t Mask = 0xff;
        bool DisableTriangleCull = false, FlipFacing = false, ForceOpaque = false, ForceNoOpaque = false;
        Handle<AccelerationStructure> BottomLevel;
        // Vulkan instanceShaderBindingTableRecordOffset (24 bits). Hit record index =
        // this base + gl_GeometryIndexEXT * traceRayEXT sbtRecordStride + sbtRecordOffset.
        // All three are in records. The hit region's byte stride converts the result to bytes.
        uint32_t ShaderBindingTableRecordOffset = 0;
    };
    class Texture : public Resource
    {
    public:
        virtual const TextureDesc& GetDesc() const = 0;
        virtual uint64_t           GetAllocationBytes() const { return 0; }
    };
    class Sampler : public Resource
    {
    public:
        virtual const SamplerDesc& GetDesc() const = 0;
    };
    class KANS_TYPE_API PipelineCreationError : public std::runtime_error
    {
    public:
        using std::runtime_error::runtime_error;
    };
    class Shader : public Resource
    {
    public:
        std::string                     DebugName {};
        virtual uint32_t GetPushConstantBytes() const = 0;
        virtual const ShaderProgramCode* GetProgramCode() const { return nullptr; }
        virtual std::array<uint32_t, 3> GetWorkgroupSize() const { return {0, 0, 0}; }
    };
    struct BindGroupLayoutEntry
    {
        uint32_t    Slot = 0;
        BindingType Type = BindingType::UniformBuffer;
        // Nonzero for a partially bound array of combined 2D image samplers.
        uint32_t BindlessCount = 0;
        // An unused combined sampler may be empty when descriptor indexing is enabled.
        // The shader must not dynamically access the missing descriptor.
        bool PartiallyBound = false;
    };
    struct BindGroupLayoutDesc
    {
        uint32_t                          Group = 0;
        std::vector<BindGroupLayoutEntry> Entries;
    };
    class BindGroupLayout : public Resource
    {
    public:
        virtual const BindGroupLayoutDesc& GetDesc() const = 0;
    };
    struct TextureSubresource
    {
        uint32_t Mip = 0, Face = 0; // Face is the array layer for 2D arrays.
    };
    struct TextureCopyRegion
    {
        uint32_t SourceX = 0, SourceY = 0, DestinationX = 0, DestinationY = 0, Width = 0, Height = 0;
    };
    enum class TextureAspect
    {
        Default,
        Stencil
    };
    struct BindGroupEntry
    {
        uint32_t        Slot = 0;
        Handle<Buffer>  BufferResource;
        size_t          Offset = 0, Bytes = 0; // Bytes == 0 means the remainder of the buffer.
        Handle<Texture> TextureResource;
        Handle<Sampler> SamplerResource;
        // Optional single mip/layer 2D view, including cube faces.
        std::optional<TextureSubresource> Subresource;
        TextureAspect                     Aspect = TextureAspect::Default;
        Handle<AccelerationStructure> Structure;
        bool As2DArray = false;
        bool AsCubeArray = false; // Expose an existing cube as a single-slice array.
    };
    struct BindGroupDesc
    {
        Handle<BindGroupLayout>     Layout;
        std::vector<BindGroupEntry> Entries;
    };
    class BindGroup : public Resource
    {};
    struct VertexBinding
    {
        uint32_t Slot = 0, Stride = 0;
        bool     PerInstance = false;
    };
    struct VertexAttribute
    {
        uint32_t     Location = 0, BufferSlot = 0, Offset = 0;
        VertexFormat Type = VertexFormat::Float3;
    };
    struct RasterizerState
    {
        CullMode    Cull              = CullMode::Back;
        FrontFace   Front             = FrontFace::CounterClockwise;
        PolygonMode Polygon           = PolygonMode::Fill;
        float       DepthBiasConstant = 0, DepthBiasSlope = 0;
    };
    struct StencilFaceState
    {
        CompareOp Compare = CompareOp::Always;
        StencilOp Fail = StencilOp::Keep, DepthFail = StencilOp::Keep, Pass = StencilOp::Keep;
        uint32_t  Reference = 0, ReadMask = 255, WriteMask = 255;
    };
    struct DepthStencilState
    {
        bool             DepthTest = false, DepthWrite = false;
        CompareOp        DepthCompare = CompareOp::Less;
        bool             StencilTest  = false;
        StencilFaceState Front, Back;
    };
    struct BlendState
    {
        bool        Enabled     = false;
        BlendFactor SourceColor = BlendFactor::One, DestinationColor = BlendFactor::Zero;
        BlendOp     ColorOp     = BlendOp::Add;
        BlendFactor SourceAlpha = BlendFactor::One, DestinationAlpha = BlendFactor::Zero;
        BlendOp     AlphaOp   = BlendOp::Add;
        uint8_t     WriteMask = 15; // R=1, G=2, B=4, A=8.
    };
    struct PipelineDesc
    {
        Handle<Shader>                       Program;
        std::vector<Handle<BindGroupLayout>> GroupLayouts;
        uint32_t                   PushConstantBytes = 0; // One byte range shared by the graphics stages; maximum 128.
        std::vector<VertexBinding> VertexBindings;
        std::vector<VertexAttribute> Attributes;
        Topology                     Primitive = Topology::TriangleList;
        RasterizerState              Rasterizer;
        DepthStencilState            DepthStencil;
        std::vector<BlendState>      Blends;
        std::vector<Format>          ColorFormats;
        // Ignored when HasDepthStencil is false.
        bool   HasDepthStencil    = false;
        Format DepthStencilFormat = Format::Depth32Float;
        uint32_t Samples            = 1;
        bool     AlphaToCoverage    = false;
        // Optional fragment specialization constant 0. UINT32_MAX uses the module default.
        uint32_t FragmentConstant = UINT32_MAX;
        std::string DebugName {};
    };
    class Pipeline : public Resource
    {
    public:
        virtual const PipelineDesc& GetDesc() const = 0;
    };
    struct ComputePipelineDesc
    {
        Handle<Shader>                       Program;
        std::vector<Handle<BindGroupLayout>> GroupLayouts;
        uint32_t                             PushConstantBytes = 0;
        std::string                          DebugName {};
    };
    class ComputePipeline : public Resource
    {
    public:
        virtual const ComputePipelineDesc& GetDesc() const = 0;
    };
    struct RayTracingHitGroup
    {
        Handle<Shader> ClosestHit, AnyHit, Intersection; // Intersection selects procedural geometry.
    };
    class RayTracingPipeline;
    struct RayTracingPipelineDesc
    {
        // Each shader is one stage. Native group order is raygen, misses, hits, callables,
        // then each linked hit library in order. Libraries contain only hit groups.
        Handle<Shader> RayGeneration;
        std::vector<Handle<Shader>> Miss;
        std::vector<RayTracingHitGroup> HitGroups;
        std::vector<Handle<Shader>> Callable;
        std::vector<Handle<RayTracingPipeline>> Libraries;
        std::vector<Handle<BindGroupLayout>> GroupLayouts;
        uint32_t PushConstantBytes = 0, MaxRecursionDepth = 1, PayloadBytes = 0, AttributeBytes = 8;
        bool Library = false;
        std::string DebugName;
    };
    class RayTracingPipeline : public Resource
    {
    public:
        virtual const RayTracingPipelineDesc& GetDesc() const = 0;
    };
    struct ShaderRecord
    {
        uint32_t Group = 0; // Absolute pipeline group index
        std::vector<uint8_t> Data;
    };
    struct ShaderBindingTableDesc
    {
        ShaderRecord RayGeneration;
        std::vector<ShaderRecord> Miss, Hit, Callable;
    };
    struct ShaderTableRegion
    {
        uint64_t Offset = 0, Stride = 0, Size = 0;
    };
    class ShaderBindingTable : public Resource
    {
    public:
        // Byte offsets from the backing buffer's device address, in trace command order.
        virtual const std::array<ShaderTableRegion, 4>& GetRegions() const = 0;
    };
    struct ComputeLimits
    {
        std::array<uint32_t, 3> MaxGroupCount {}, MaxGroupSize {};
        uint32_t                MaxInvocations = 0, SharedMemoryBytes = 0;
    };
    struct IndirectCapabilities
    {
        bool     MultiDraw = false, DrawCount = false;
        uint32_t MaxDrawCount = 1;
        bool     FirstInstance = false;
    };
    struct BufferLimits
    {
        uint64_t MaxBufferBytes       = 128ull * 1024 * 1024;
        uint64_t MaxStorageBytes      = 128ull * 1024 * 1024;
        size_t   NonCoherentAtomBytes = 256;
    };
    struct ColorAttachment
    {
        Handle<Texture>      Target;
        TextureSubresource   Subresource;
        LoadOp               Load  = LoadOp::Clear;
        StoreOp              Store = StoreOp::Store;
        std::array<float, 4> ClearColor {0, 0, 0, 0};
        uint32_t             ClearUint = 0; // R32Uint only.
        Handle<Texture>      ResolveTarget; // Same format/extent, one sample; average resolve at EndRendering.
        TextureSubresource   ResolveSubresource;
    };
    struct DepthAttachment
    {
        Handle<Texture>    Target;
        TextureSubresource Subresource;
        LoadOp             Load         = LoadOp::Clear;
        StoreOp            Store        = StoreOp::Store;
        float              ClearDepth   = 1;
        uint32_t           ClearStencil = 0;
        Handle<Texture>    ResolveTarget; // Same format/extent, one sample; sample 0 for BOTH depth and stencil.
        TextureSubresource ResolveSubresource;
    };
    struct RenderingDesc
    {
        std::vector<ColorAttachment> Colors;
        DepthAttachment              Depth;
    };
    struct Viewport
    {
        float X = 0, Y = 0, Width = 0, Height = 0, MinDepth = 0, MaxDepth = 1;
    };
    struct Scissor
    {
        int32_t  X = 0, Y = 0;
        uint32_t Width = 0, Height = 0;
    };
    struct VertexBufferView
    {
        uint32_t       Slot = 0;
        Handle<Buffer> Resource;
        size_t         Offset = 0;
    };
    enum class DrawCategory : uint8_t
    {
        Auxiliary,
        Opaque,
        Transparent,
        Shadow,
        Post,
        UI,
        Count
    };
    struct CategoryDrawStatistics
    {
        uint64_t                DrawCalls = 0, Instances = 0, Triangles = 0, IndirectDraws = 0;
        CategoryDrawStatistics& operator+=(const CategoryDrawStatistics& other)
        {
            DrawCalls += other.DrawCalls;
            Instances += other.Instances;
            Triangles += other.Triangles;
            IndirectDraws += other.IndirectDraws;
            return *this;
        }
    };
    using DrawCategoryTotals = std::array<CategoryDrawStatistics, size_t(DrawCategory::Count)>;
    struct CommandStatistics
    {
        uint64_t DrawCalls = 0, Triangles = 0,
                 IndirectDraws = 0; // Indirect arguments are GPU data; triangles cover direct draws only.
#ifndef KS_DIST
        uint64_t ShadowRenderingEnds = 0;
        DrawCategoryTotals Categories {};
#endif
    };
    class TimestampQueryPool : public Resource
    {
    public:
        // Nanoseconds per tick and number of valid bits (for wrap-safe differences).
        virtual double   GetTimestampPeriod() const = 0;
        virtual uint32_t GetValidBits() const       = 0;
        // No wait. Empty until ALL queries in this pool have completed.
        virtual std::optional<std::vector<uint64_t>> TryGetResults() const = 0;
    };
    class CommandList : public Resource
    {
    public:
        virtual std::optional<CommandStatistics> GetStatistics() const { return {}; }
        virtual void                             SetDrawCategory(DrawCategory) {}
        // Outside rendering. Empty geometry overrides use the creation description.
        // Build inputs, scratch reuse and shader visibility are synchronized by the device.
        virtual void BuildBottomLevel(const Handle<AccelerationStructure>&, bool update = false,
                                      const std::vector<RayTracingGeometryDesc>& geometries = {})
        { throw std::runtime_error("Acceleration structures unavailable"); }
        virtual void BuildTopLevel(const Handle<AccelerationStructure>&, const std::vector<RayTracingInstance>&,
                                   bool update = false)
        { throw std::runtime_error("Acceleration structures unavailable"); }
        virtual Handle<AccelerationStructure> Compact(const Handle<AccelerationStructure>&)
        { throw std::runtime_error("Acceleration structures unavailable"); }
        // Outside rendering. Beginning inserts before previously recorded commands. Each index
        // must be written once per submission, and a pool reused only after completion.
        virtual void WriteTimestamp(const Handle<TimestampQueryPool>&, uint32_t, bool beginning = false)
        {
            throw std::runtime_error("Timestamp queries unavailable");
        }
        // Exact, same-format copy of a complete subresource, including depth and stencil.
        virtual void
        CopyTexture(const Handle<Texture>&, TextureSubresource, const Handle<Texture>&, TextureSubresource = {})
        {
            throw std::runtime_error("Texture copy unavailable");
        }
        // Exact rectangular 2D copy; also supports atlas tiles into cube faces.
        virtual void CopyTextureRegion(const Handle<Texture>&,
                                       TextureSubresource,
                                       const Handle<Texture>&,
                                       TextureSubresource,
                                       TextureCopyRegion)
        {
            throw std::runtime_error("Texture region copy unavailable");
        }
        // One texel, no synchronous depth/stencil repacking. D24S8 returns a native
        // depth uint32 (low 24 bits), followed by a stencil byte at offset+4 (8 bytes reserved).
        virtual void CopyTextureTexelToBuffer(const Handle<Texture>&,
                                              TextureSubresource,
                                              uint32_t,
                                              uint32_t,
                                              const Handle<Buffer>&,
                                              size_t = 0)
        {
            throw std::runtime_error("Texel readback unavailable");
        }
        virtual void BindRayTracingPipeline(const Handle<RayTracingPipeline>&)
        { throw std::runtime_error("Ray tracing pipeline unavailable"); }
        virtual void TraceRays(const Handle<ShaderBindingTable>&, uint32_t, uint32_t, uint32_t = 1)
        { throw std::runtime_error("Trace rays unavailable"); }
        virtual void TraceRaysIndirect(const Handle<ShaderBindingTable>&, const Handle<Buffer>&, size_t = 0)
        { throw std::runtime_error("Indirect trace unavailable"); }
        virtual void BindComputePipeline(const Handle<ComputePipeline>&)
        {
            throw std::runtime_error("Compute unavailable");
        }
        virtual void Dispatch(uint32_t, uint32_t = 1, uint32_t = 1) { throw std::runtime_error("Compute unavailable"); }
        virtual void DispatchIndirect(const Handle<Buffer>&, size_t = 0)
        {
            throw std::runtime_error("Compute unavailable");
        }
        virtual void DrawIndirect(const Handle<Buffer>&, size_t = 0, uint32_t = 1, uint32_t = 16)
        {
            throw std::runtime_error("Indirect draw unavailable");
        }
        virtual void DrawIndexedIndirect(const Handle<Buffer>&, size_t = 0, uint32_t = 1, uint32_t = 20)
        {
            throw std::runtime_error("Indirect draw unavailable");
        }
        virtual void
        DrawIndirectCount(const Handle<Buffer>&, size_t, const Handle<Buffer>&, size_t, uint32_t, uint32_t = 16)
        {
            throw std::runtime_error("Indirect count unavailable");
        }
        virtual void
        DrawIndexedIndirectCount(const Handle<Buffer>&, size_t, const Handle<Buffer>&, size_t, uint32_t, uint32_t = 20)
        {
            throw std::runtime_error("Indirect count unavailable");
        }
        virtual void FillBuffer(const Handle<Buffer>&, size_t, size_t, uint32_t)
        {
            throw std::runtime_error("Buffer fill unavailable");
        }
        virtual void UpdateBuffer(const Handle<Buffer>&, size_t, const void*, size_t)
        {
            throw std::runtime_error("Buffer update unavailable");
        }
        // Clear all mips/layers of a colour storage image; integer formats use ClearUint.
        virtual void ClearStorageTexture(const Handle<Texture>&, const std::array<float, 4>& = {}, uint32_t = 0)
        {
            throw std::runtime_error("Storage clear unavailable");
        }
        virtual void BeginRendering(const RenderingDesc& desc)                                        = 0;
        virtual void EndRendering()                                                                   = 0;
        virtual void SetViewport(const Viewport& viewport)                                            = 0;
        virtual void SetScissor(const Scissor& scissor)                                               = 0;
        virtual void BindPipeline(const Handle<Pipeline>& pipeline)                                   = 0;
        virtual void BindGroup(const Handle<BindGroup>& group)                                        = 0;
        // Offsets in ascending buffer-binding order for the dynamic engine set (set 0).
        virtual void BindGroup(const Handle<RenderHardware::BindGroup>& group, const uint32_t* offsets, size_t count)
        {
            if (count)
                throw std::runtime_error("Dynamic bind offsets unavailable");
            BindGroup(group);
        }
        void BindGroup(const Handle<RenderHardware::BindGroup>& group, std::initializer_list<uint32_t> offsets)
        {
            BindGroup(group, offsets.begin(), offsets.size());
        }
        void BindGroup(const Handle<RenderHardware::BindGroup>& group, const std::vector<uint32_t>& offsets)
        {
            BindGroup(group, offsets.data(), offsets.size());
        }
        // CPU ownership associated with this submission, released at command retirement.
        virtual void Retain(const std::shared_ptr<void>&)
        {
            throw std::runtime_error("Submission ownership unavailable");
        }
        virtual void UseBindlessTexture(const Handle<Texture>&) {}
        virtual void PushConstants(uint32_t offset, const void* data, uint32_t bytes)                 = 0;
        virtual void BindVertexBuffers(const VertexBufferView* buffers, size_t count)                 = 0;
        void         BindVertexBuffers(const std::vector<VertexBufferView>& buffers)
        {
            BindVertexBuffers(buffers.data(), buffers.size());
        }
        void BindVertexBuffers(std::initializer_list<VertexBufferView> buffers)
        {
            BindVertexBuffers(buffers.begin(), buffers.size());
        }
        virtual void BindIndexBuffer(const Handle<Buffer>& buffer, IndexType type, size_t offset = 0) = 0;
        virtual void
        Draw(uint32_t vertices, uint32_t instances = 1, uint32_t firstVertex = 0, uint32_t firstInstance = 0) = 0;
        virtual void DrawIndexed(uint32_t indices,
                                 uint32_t instances     = 1,
                                 uint32_t firstIndex    = 0,
                                 int32_t  baseVertex    = 0,
                                 uint32_t firstInstance = 0)                                                  = 0;
        struct CopyRegion { size_t From, To, Bytes; };
        virtual void CopyBufferRegions(const Handle<Buffer>& source, const Handle<Buffer>& destination,
                                       const std::vector<CopyRegion>& regions)
        {
            for (const auto& r : regions)
                CopyBuffer(source, r.From, destination, r.To, r.Bytes);
        }
        virtual void CopyBuffer(const Handle<Buffer>& source,
                                size_t                sourceOffset,
                                const Handle<Buffer>& destination,
                                size_t                destinationOffset,
                                size_t                bytes)                                                  = 0;
        // Full mip/face, tightly packed rows; buffer offsets are aligned to bytes/pixel.
        // RGBA16Float uses IEEE half (8 bytes/pixel).
        // Depth32Float uses float; Depth24Stencil8 uses native uint32 words:
        // depth occupies bits 31..8 and stencil bits 7..0.
        virtual void CopyBufferToTexture(const Handle<Buffer>&  source,
                                         size_t                 offset,
                                         const Handle<Texture>& destination,
                                         TextureSubresource     subresource = {}) = 0;
        // Tightly packed color rectangle. Bounds, offset alignment and source length
        // are validated before recording. Depth/stencil partial uploads are unsupported.
        virtual void CopyBufferToTextureRegion(const Handle<Buffer>&,
                                               size_t,
                                               const Handle<Texture>&,
                                               uint32_t,
                                               uint32_t,
                                               uint32_t,
                                               uint32_t,
                                               TextureSubresource = {})
        {
            throw std::runtime_error("Partial texture upload unavailable");
        }
        virtual void CopyTextureToBuffer(const Handle<Texture>& source,
                                         TextureSubresource     subresource,
                                         const Handle<Buffer>&  destination,
                                         size_t                 offset = 0)       = 0;
        virtual void GenerateMips(const Handle<Texture>& texture)                 = 0;
    };
    class Device
    {
    public:
        virtual bool SupportsCubeArrays() const { return false; }
        virtual RayTracingCapabilities GetRayTracingCapabilities() const { return {}; }
        virtual Handle<AccelerationStructure> CreateBottomLevel(const BottomLevelDesc&)
        { throw std::runtime_error("Acceleration structures unavailable"); }
        virtual Handle<AccelerationStructure> CreateTopLevel(const TopLevelDesc&)
        { throw std::runtime_error("Acceleration structures unavailable"); }
        virtual uint64_t GetRayTracingScratchBytes() const { return 0; }
        virtual ~Device()                                              = default;
        virtual const DeviceDesc&     GetDesc() const                  = 0;
        virtual CoordinateConventions GetCoordinateConventions() const = 0;
        virtual DeviceStats           GetStats() const                 = 0;
        virtual bool                  IsFrameProfilingEnabled() const { return false; }
        virtual void                  SetFrameProfilingEnabled(bool) {}
        // Monotonic counters on the device thread. Consumers subtract their frame-start sample.
        virtual DeviceFrameCounters GetFrameCounters() const { return {}; }
        virtual DeviceMemoryProfile GetMemoryProfile() const { return {}; }
        // All scene views submitted before the same present share a serial.
        virtual std::pair<uint64_t, uint64_t> GetFrameSerials() const { return {}; }
        // Called after all views of each device frame. Return false to unsubscribe.
        virtual void ObserveFrameEnd(std::function<bool()>)
        { throw std::runtime_error("Frame observation unavailable"); }
        // Bit mask of supported sample counts (bits 1/2/4/8), for this format, usage and dimension.
        // Samples is ignored. Unsupported backends report single-sample only.
        virtual uint32_t GetSupportedSampleCounts(const TextureDesc&) const { return 1; }
        virtual bool     SupportsBlockCompressedTextures() const { return false; }
        virtual ComputeLimits           GetComputeLimits() const { return {}; }
        virtual BufferLimits            GetBufferLimits() const { return {}; }
        virtual IndirectCapabilities    GetIndirectCapabilities() const { return {}; }
        virtual uint32_t                GetBindlessTextureLimit() const { return 0; }
        virtual bool                    SupportsVertexStorageWrites() const { return false; }
        virtual bool                    SupportsFragmentStorageWrites() const { return false; }
        // Runs on the pipeline compiler pool. Only shader and ray pipeline creation
        // may be called from this callback. Device shutdown joins the pool.
        virtual void QueueRayCompilation(std::function<void()>)
        { throw std::runtime_error("Ray tracing compiler unavailable"); }
        virtual Handle<RayTracingPipeline> CreateRayTracingPipeline(const RayTracingPipelineDesc&)
        { throw std::runtime_error("Ray tracing pipeline unavailable"); }
        virtual Handle<ShaderBindingTable> CreateShaderBindingTable(const Handle<RayTracingPipeline>&,
                                                                    const ShaderBindingTableDesc&)
        { throw std::runtime_error("Shader binding tables unavailable"); }
        virtual Handle<ComputePipeline> CreateComputePipeline(const ComputePipelineDesc&)
        {
            throw std::runtime_error("Compute unavailable");
        }
        virtual bool     SupportsSampleRateShading() const { return false; }
        // Required byte alignment for uniform/storage buffer binding offsets.
        virtual size_t                  GetBufferBindingAlignment(BindingType type) const      = 0;
        virtual Handle<TimestampQueryPool> CreateTimestampQueryPool(uint32_t count) { return {}; }
        virtual Handle<Buffer>          CreateBuffer(const BufferDesc& desc)                   = 0;
        virtual Handle<Texture>         CreateTexture(const TextureDesc& desc)                 = 0;
        virtual Handle<Sampler>         CreateSampler(const SamplerDesc& desc = {})            = 0;
        virtual Handle<Shader>          CreateShader(const Kans::ShaderData& data)             = 0;
        virtual Handle<BindGroupLayout> CreateBindGroupLayout(const BindGroupLayoutDesc& desc) = 0;
        virtual Handle<BindGroup>       CreateBindGroup(const BindGroupDesc& desc)             = 0;
        // The caller retains both resources until all commands using this element retire.
        virtual void WriteBindlessTexture(const Handle<BindGroup>&,
                                          uint32_t,
                                          uint32_t,
                                          const Handle<Texture>&,
                                          const Handle<Sampler>&)
        {
            throw std::runtime_error("Bindless textures unavailable");
        }
        // Equal descriptions share an immutable object. Cache entries are weak and collision checked.
        virtual Handle<Pipeline>    CreatePipeline(const PipelineDesc& desc) = 0;
        virtual std::shared_future<Handle<Pipeline>> CompilePipeline(const PipelineDesc& desc)
        {
            std::promise<Handle<Pipeline>> result;
            result.set_value(CreatePipeline(desc));
            return result.get_future().share();
        }
        virtual Handle<CommandList> CreateCommandList()                      = 0;
        virtual void                BeginFrame()                             = 0;
        // Submit seals a list, inside or outside a frame. Resources remain retained
        // until frame retirement or WaitIdle. Window frames retire at slot reuse;
        // standalone work must eventually call WaitIdle.
        virtual void      Submit(const Handle<CommandList>& commands)             = 0;
        virtual void      EndFrame()                                              = 0;
        virtual void      WaitIdle()                                              = 0;
        // Optional sampling configures the UI texture view; ordinary RHI draws use independent samplers.
        // Exports during an ImGui frame retain the image through all platform draws
        // and presentation; asynchronous window frames keep it through GPU completion.
        virtual uintptr_t GetImGuiTextureID(const Handle<Texture>& texture,
                                            const SamplerDesc*     sampling = nullptr) const = 0;
    };
    // Objects belong to one device. All calls require its owning thread. Resource
    // handles must be released before the device, and its context must outlive it.
    // Released native resources are deferred until no recorded/submitted GPU use
    // remains. EndFrame may block to retire a frame; WaitIdle retires all submitted
    // work and makes its readback buffers readable. Unsubmitted lists retain their
    // resources but do not participate in WaitIdle. No caller barriers are needed.
} // namespace Kans::RenderHardware
