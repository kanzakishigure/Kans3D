#pragma once
#include <vulkan/vulkan.h>
#include <deque>
#include <filesystem>
#include <functional>
#include "Kans3D/RHI/RHI.h"
namespace Kans::RenderHardware::VulkanTestProbes
{
    struct Diagnostics
    {
        VkPhysicalDeviceType Type;
        uint32_t             ApiVersion;
        bool                 Validation, SynchronizationValidation;
        uint64_t             PipelineCreations, DescriptorAllocations, DescriptorPools, GroupCreationNanoseconds;
        uint64_t             WaitIdleCalls;
        // Monotonic native buffer allocation count, including buffers already retired.
        uint64_t BufferCreations, TextureCreations;
        uint64_t PipelineAttempts, InlinePipelineAttempts;
        uint64_t GroupCreations;
        uint64_t CommandBufferAllocations;
        uint64_t FrameSlotWaits;
        uint64_t RayLibraryCompiles, RayCacheHits, LiveRayPipelines, LiveShaderTables;
        uint64_t ModuleCreations, ModuleValidations;
    };
    using BuildBarrierObserver = std::function<void(const VkMemoryBarrier2&)>;
    void SetBuildBarrierObserver(const Device&, BuildBarrierObserver);
    void OverrideRayPipeline(const Device&, bool enabled);
    void ReportEqualCompactSize(const Device&, bool enabled);
    using BarrierObserver =
        std::function<void(const std::vector<VkBufferMemoryBarrier2>&, const std::vector<VkImageMemoryBarrier2>&)>;
    struct DebugLabelCounts
    {
        uint64_t Begins = 0, Ends = 0;
    };
    DebugLabelCounts InspectDebugLabels(const Device& device);
    void             SetBarrierObserver(const Device& device, BarrierObserver observer);
    using UploadObserver = std::function<void(uint32_t, uint32_t, const VkSubmitInfo2&)>;
    void SetUploadObserver(const Device& device, UploadObserver observer);
    // Observes host Buffer::Write and recorded CommandList::UpdateBuffer payloads.
    using BufferWriteObserver = std::function<void(const BufferDesc&, size_t, const void*, size_t)>;
    void        SetBufferWriteObserver(const Device& device, BufferWriteObserver observer);
    Diagnostics Inspect(const Device& device);
#ifdef TRACY_ENABLE
    struct TracyDiagnostics
    {
        std::optional<int32_t> ContextId;
        uint64_t               PassZones   = 0;
        uint64_t               Collections = 0;
    };
    // Exercise native timestamps and query resets under validation without a Tracy server.
    void             ForceTracyRecording(const Device& device);
    TracyDiagnostics InspectTracy(const Device& device);
#endif
    struct PipelineCacheInfo
    {
        std::filesystem::path File;
        size_t                LoadedBytes = 0;
    };
    PipelineCacheInfo                InspectPipelineCache(const Device&);
    VkPhysicalDeviceDriverProperties DriverProperties(const Device& device);
    void                             ReportDeviceOnce(const Device& device);
    // Test-only injection at the native pipeline creation boundary; empty disables it.
    void SetPipelineFailure(const Device& device, std::string nameSubstring);
    void FailNextQueueSubmit(const Device& device, VkResult result);
    enum class Allocation
    {
        Buffer,
        Texture,
        TopLevel
    };
    // Fail once on the requested occurrence. Zero cancels an outstanding injection.
    void FailAllocation(const Device& device, Allocation kind, uint32_t occurrence = 1);
    // Results the next native calls report, in order. An acquire that reports no image does not reach the driver, so
    // nothing signals its semaphore; a present reaches the driver, which consumes its semaphore whatever it reports.
    struct PresentationResults
    {
        std::deque<VkResult> FenceWaits, Acquires, Presents;
        uint32_t PresentFenceTimeouts = 0;
        uint32_t             SwapchainCreations = 0, RecreationWaits = 0;
    };
    PresentationResults& InjectPresentation(const Device& device);
    void EmitValidationError(const Device& device, const char* message);
} // namespace Kans::RenderHardware::VulkanTestProbes
