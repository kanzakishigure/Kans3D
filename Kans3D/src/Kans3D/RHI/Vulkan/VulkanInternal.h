#pragma once
#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>
#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include "Kans3D/Core/Debug/Profiler.h"
#include "Kans3D/RHI/DeviceLost.h"
#include "VulkanDevice.h"
#include "VulkanTestProbes.h"
#ifdef TRACY_ENABLE
#include <tracy/TracyVulkan.hpp>
#endif

namespace Kans::RenderHardware::VulkanDetail
{
    inline void Require(bool condition, const char* message)
    {
        if (!condition)
            throw std::invalid_argument(message);
    }
    inline void Check(VkResult result)
    {
        if (result == VK_ERROR_DEVICE_LOST)
            throw DeviceLost("VK_ERROR_DEVICE_LOST");
        if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY ||
            result == VK_ERROR_OUT_OF_POOL_MEMORY || result == VK_ERROR_FRAGMENTED_POOL)
            throw AllocationFailure("Vulkan allocation failed: " + std::to_string(result));
        if (result != VK_SUCCESS)
            throw std::runtime_error("Vulkan operation failed: " + std::to_string(result));
    }
    template<class E>
    bool Has(E value, E flag)
    {
        return (uint32_t(value) & uint32_t(flag)) == uint32_t(flag);
    }
    inline void Range(size_t capacity, size_t offset, size_t bytes)
    {
        Require(offset <= capacity && bytes <= capacity - offset, "Buffer range exceeds allocation");
    }
#ifdef TRACY_ENABLE
    // Tracy identifies named memory pools by the address of their name.
    inline constexpr char VmaProfilerPool[] = "VMA";
#endif
    struct Context
    {
        RayTracingCapabilities Rays;
        bool CaptureRayStats = false;
        bool CubeArrays = false;
        bool                       ExtendedStorageFormats = false;
        mutable VkSurfaceKHR       Surface   = VK_NULL_HANDLE;
        VkInstance                 Instance  = VK_NULL_HANDLE;
        VkDebugUtilsMessengerEXT   Messenger = VK_NULL_HANDLE;
#ifndef KS_DIST
        PFN_vkSetDebugUtilsObjectNameEXT SetObjectName = nullptr;
        PFN_vkCmdBeginDebugUtilsLabelEXT BeginLabel    = nullptr;
        PFN_vkCmdEndDebugUtilsLabelEXT   EndLabel      = nullptr;
#endif
        VkPhysicalDevice           Physical  = VK_NULL_HANDLE;
        VkPhysicalDeviceProperties Properties {};
        std::string                SelectionReason;
        VkDeviceSize               MaxBufferBytes        = 0;
        bool                       IndirectFirstInstance = false;
        bool                       MultiDrawIndirect = false, DrawIndirectCount = false;
        uint32_t                   BindlessTextureLimit   = 0;
        VkDevice                   Logical     = VK_NULL_HANDLE;
        VkQueue                    Queue       = VK_NULL_HANDLE;
        uint32_t                   QueueFamily = 0;
        VkQueue                    TransferQueue = VK_NULL_HANDLE;
        uint32_t                   TransferFamily = 0;
        uint32_t                   TimestampValidBits     = 0;
        VmaAllocator               Allocator   = VK_NULL_HANDLE;
        mutable uint64_t           QueueSubmits           = 0;
        mutable uint64_t           TextureAllocationBytes = 0, BufferAllocationBytes = 0;
        bool                       DriverMemoryBudget          = false;
        uint64_t                   RenderTargetAllocationBytes = 0, ProductTextureAllocationBytes = 0;
        uint64_t                   MeshAllocationBytes = 0;
#ifndef KS_DIST
        bool                        ProfileFrames = true;
        mutable DeviceFrameCounters FrameCounters;
        template<class Call>
        VkResult MeasureWait(uint64_t DeviceFrameCounters::* field, Call&& call) const
        {
            if (!ProfileFrames)
                return call();
            const auto start  = std::chrono::steady_clock::now();
            const auto result = call();
            FrameCounters.*field += uint64_t(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
            return result;
        }
#endif
        // A submission the queue accepted and no wait has confirmed yet, kept for the report of a wait that stalls.
        struct PendingSubmit
        {
            VkFence     Fence     = VK_NULL_HANDLE;
            VkSemaphore Wait      = VK_NULL_HANDLE;
            uint64_t    WaitValue = 0; // Of a timeline semaphore; 0 for the image semaphore of a swapchain.
            std::string Work;
        };
        mutable std::deque<PendingSubmit> PendingSubmits;
        // Describes every window with a swapchain; the owner of the entry removes it.
        mutable std::map<const void*, std::function<std::string()>> PresentationWindows;
        // A stalled compositor may still own these until device teardown.
        struct PendingPresent
        {
            VkSemaphore Semaphore;
            VkFence     Fence;
        };
        mutable std::vector<PendingPresent> StalledPresents;
        mutable std::vector<VkSwapchainKHR> StalledChains;
        mutable std::vector<VkSurfaceKHR>   StalledSurfaces;
        // Longest silent wait for a frame; the stall is logged once and the wait goes on.
        uint64_t StallNanoseconds = 5'000'000'000;
        mutable VulkanTestProbes::PresentationResults Injected;
        // VK_EXT_swapchain_maintenance1: a present reports when its semaphore and its swapchain are free again.
        bool PresentFences = false;

        void TrackSubmit(PendingSubmit submit) const;
        // The fence signalled: its submission and all earlier ones are done.
        void CompleteSubmits(VkFence fence) const;
        void ReportStall(const char* wait) const;
        // Library users and tests may run without a logger.
        static void LogError(const std::string& message);
        VkResult WaitFenceFor(VkFence fence, uint64_t nanoseconds) const;
        void WaitFence(VkFence fence) const
        {
            KANS_PROFILE_SCOPE("Vulkan fence wait");
            auto wait = [&] {
                auto result = WaitFenceFor(fence, StallNanoseconds);
                if (result == VK_TIMEOUT)
                {
                    ReportStall("a frame");
                    result = WaitFenceFor(fence, UINT64_MAX);
                }
                if (result == VK_SUCCESS)
                    CompleteSubmits(fence);
                return result;
            };
#ifndef KS_DIST
            Check(MeasureWait(&DeviceFrameCounters::FenceWaitNanoseconds, wait));
#else
            Check(wait());
#endif
        }
        VulkanDeviceOptions        Options;
        bool                       BresenhamLines = false;
        bool                       BlockCompression = false;
#ifdef TRACY_ENABLE
        TracyVkCtx                                         TracyQueue              = nullptr;
        PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsEXT GetTimeDomains          = nullptr;
        PFN_vkGetCalibratedTimestampsEXT                   GetCalibratedTimestamps = nullptr;
        bool PrepareProfiler(bool forceRecording, const std::function<void()>& flush);
        void                                               DestroyProfiler();
        uint64_t                                           TracyConnection       = 0;
        bool                                               TracyQueriesAbandoned = false;
#endif
        explicit Context(const VulkanDeviceOptions& options);
        ~Context();
        void Destroy();
    };
    // Kept backend-private so selection can be tested against synthetic properties
    // without enumerating or ever opening a hardware device.
    bool ResolveCpuRequirement(bool requested, const char* forceCpu);
    struct AdapterCandidate
    {
        std::string          Name;
        VkPhysicalDeviceType Type;
        bool                 Rays;
        uint64_t             LocalBytes;
        bool Vulkan13, DynamicRendering, Synchronization2, GraphicsQueue, IndependentBlend, FillModeNonSolid;
        bool Swapchain = true;
    };
    size_t SelectAdapter(const std::vector<AdapterCandidate>& candidates, bool cpu, const char* requested);
    bool AcceptDeviceType(VkPhysicalDeviceType type, bool requireCpu);
    struct Access
    {
        VkPipelineStageFlags2 Stage  = VK_PIPELINE_STAGE_2_NONE;
        VkAccessFlags2        Mask   = VK_ACCESS_2_NONE;
        VkImageLayout         Layout = VK_IMAGE_LAYOUT_UNDEFINED;
    };
    struct FormatInfo
    {
        VkFormat           Native;
        uint32_t           Bytes;
        VkImageAspectFlags Aspects = VK_IMAGE_ASPECT_COLOR_BIT;
        bool               Depth() const { return (Aspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0; }
        bool               Stencil() const { return (Aspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0; }
    };
    FormatInfo Info(Format format);
} // namespace Kans::RenderHardware::VulkanDetail
