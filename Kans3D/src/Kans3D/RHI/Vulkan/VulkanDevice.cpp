#include "kspch.h"
#include <imgui.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <utility>
#include <backends/imgui_impl_vulkan.h>
#include <spirv-tools/libspirv.hpp>
#include <spirv-tools/optimizer.hpp>
#include <spirv_cross/spirv_cross.hpp>
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/RHI/PipelineDiagnostics.h"
#include "Kans3D/Asset/Runtime/ShaderData.h"
#include "Kans3D/Core/Debug/ApplicationFrameProfile.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/FileSystem/UserCache.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Core/ParallelFor.h"
#include "Kans3D/Core/Window.h"
#include "Kans3D/Core/WindowStartup.h"
#include "Kans3D/ImGui/OffscreenSession.h"
#include "Kans3D/RHI/DeferredDestruction.h"
#include "Kans3D/RHI/LoadCounters.h"
#include "Kans3D/RHI/PipelineKey.h"
#include "Kans3D/RHI/ProfileSubmission.h"
#include "Kans3D/RHI/RayTracing.h"
#include "PipelineShard.h"
#include "VulkanInternal.h"
#include "VulkanPresentation.h"
#include "VulkanTestProbes.h"

// Read the immediate Device caller here, before entering any engine helper or worker.
#ifdef _MSC_VER
#include <intrin.h>
#define KANS_PIPELINE_CALLER _ReturnAddress()
#else
#define KANS_PIPELINE_CALLER __builtin_extract_return_addr(__builtin_return_address(0))
#endif

namespace Kans::RenderHardware
{
    namespace
    {
        using namespace VulkanDetail;
        struct Commands;
        struct VKSet;
        struct VKTexture;
        struct State;
        struct StageMetadata;
        struct BuildArena;
        thread_local const State* s_RecordingDevice = nullptr;
        thread_local const State* s_PipelineDevice  = nullptr;
        thread_local unsigned     s_RecordingLane   = 0;
        void NameObject(const State&, VkObjectType, uint64_t, const std::string&);
        std::filesystem::path     PlayerDirectory;
        std::string               PlayerIdentity;
        constexpr size_t   PipelineCacheMaximumBytes = 32 * 1024 * 1024;
        constexpr uint32_t PipelineCacheFormat       = 1;
        constexpr size_t   PipelineCachePrefixBytes  = 2 * sizeof(uint32_t);
        constexpr size_t   VulkanCacheHeaderBytes    = 4 * sizeof(uint32_t) + VK_UUID_SIZE;

        uint32_t CacheWord(const std::byte* data)
        {
            return std::to_integer<uint32_t>(data[0]) | (std::to_integer<uint32_t>(data[1]) << 8) |
                   (std::to_integer<uint32_t>(data[2]) << 16) | (std::to_integer<uint32_t>(data[3]) << 24);
        }

        bool MatchesVulkanCache(const std::byte* data, const VkPhysicalDeviceProperties& properties)
        {
            return CacheWord(data) == VulkanCacheHeaderBytes &&
                   CacheWord(data + 4) == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
                   CacheWord(data + 8) == properties.vendorID && CacheWord(data + 12) == properties.deviceID &&
                   std::memcmp(data + 16, properties.pipelineCacheUUID, VK_UUID_SIZE) == 0;
        }

        struct State
        {
            Context         Native;
            std::weak_ptr<BuildArena> Arena;
            VkDescriptorSetLayout                                   UITextureLayout = VK_NULL_HANDLE;
            VkDescriptorSetLayout                                   UISamplerLayout = VK_NULL_HANDLE;
            std::unordered_map<uintptr_t, std::weak_ptr<VKTexture>> UITextures;
            VkPipelineCache                                       PipelineCache = VK_NULL_HANDLE;
            std::filesystem::path                                   PipelineCacheFile;
            uint64_t                                                SavedPipelineCreations   = 0;
            size_t                                                  LoadedPipelineCacheBytes = 0;
            bool                                                    CacheWriteFailed = false;
            size_t CacheLimit() const { return CacheIdentity.empty() ? PipelineCacheMaximumBytes : 256u << 20; }
            struct Descriptors
            {
                std::vector<VkDescriptorPool>                         Pools;
                std::unordered_map<std::string, std::weak_ptr<VKSet>> Cache;
                uint64_t Allocations = 0, Creations = 0, CreationNanoseconds = 0;
            };
            std::array<Descriptors, MaxGraphRecordingWorkers + 1> DescriptorLanes;
            std::atomic<uint64_t> PipelineCreations {0}, PipelineAttempts {0}, InlinePipelineAttempts {0};
            std::mutex                                            PipelineDiagnostics;
            std::string     FailPipeline;
            uint64_t        WaitIdleCalls = 0;
            uint64_t        BufferCreations = 0, TextureCreations = 0;
            std::atomic<uint64_t>                                 CommandBufferAllocations {0};
            VulkanTestProbes::BufferWriteObserver BufferWrites;
            VulkanTestProbes::BuildBarrierObserver BuildBarriers;
            bool ReportEqualCompactSize = false;
            std::vector<std::function<bool()>> FrameObservers;
            void NotifyFrameEnd()
            {
                FrameObservers.erase(std::remove_if(FrameObservers.begin(), FrameObservers.end(),
                                                    [](auto& observe) { return !observe(); }),
                                     FrameObservers.end());
            }
            VulkanTestProbes::BarrierObserver     Barriers;
            VulkanTestProbes::UploadObserver                      UploadObserver;
#ifdef TRACY_ENABLE
            bool     ForceTracyRecording = false;
            uint64_t TracyPassZones = 0, TracyCollections = 0;
#endif
#ifndef KS_DIST
            std::atomic<uint64_t> LabelBegins {0}, LabelEnds {0};
#endif
            uint32_t MemoryBudgetFrame = 0;
            void     UpdateMemoryBudget()
            {
                if (Native.DriverMemoryBudget)
                    vmaSetCurrentFrameIndex(Native.Allocator, ++MemoryBudgetFrame);
            }
            std::atomic<uint64_t> LiveResources {0}, PendingDestructions {0};
            bool            InFrame = false, Alive = true;
            bool            FrameSlotReady = false;
            uint64_t        FrameSlotWaits = 0;
            std::atomic<uint64_t> RayLibraryCompiles{0}, RayCacheHits{0}, LiveRayPipelines{0}, LiveShaderTables{0};
            std::thread::id Thread = std::this_thread::get_id();
            struct CommandPool
            {
                VkCommandPool                Pool = VK_NULL_HANDLE;
                std::vector<VkCommandBuffer> CommandBuffers;
                size_t                       NextCommandBuffer = 0;
            };
            struct Frame
            {
                uint64_t                               Serial = 0;
                VkFence       Fence = VK_NULL_HANDLE;
                std::vector<std::shared_ptr<Commands>> Lists;
                std::vector<Handle<Texture>>           UIImages;
                std::array<CommandPool, MaxGraphRecordingWorkers + 1> Pools;
            };
            std::vector<Frame>                     Frames;
            Frame                                  Standalone;
            size_t                                 FrameIndex = 0;
            DeferredDestruction                    Deletions;
            std::mutex                             RecordingDeletions;
            std::vector<std::function<void()>>     PipelineDeletions;
            uint64_t                               NextSerial = 1, CompletedSerial = 0;
            bool                                   Retiring = false;
            // Submitted also owns the lists whose native buffers are still pending.
            std::vector<std::shared_ptr<Commands>> Submitted;
            std::vector<VkCommandBufferSubmitInfo> PendingCommands;
            VkCommandPool                          UploadPool     = VK_NULL_HANDLE;
            VkSemaphore                            UploadTimeline = VK_NULL_HANDLE;
            uint64_t                               UploadValue = 0, UploadWait = 0;
            struct PendingUpload
            {
                uint64_t                  Value;
                VkCommandBuffer           Buffer;
                std::shared_ptr<Commands> Resources;
            };
            std::deque<PendingUpload>              SubmittedUploads;
            std::string                            PendingPassNames;
            VkResult                               InjectedSubmitFailure = VK_SUCCESS;
            VulkanTestProbes::Allocation           AllocationKind {};
            uint32_t                               AllocationCountdown = 0;
            void CheckAllocation(VulkanTestProbes::Allocation kind)
            {
                if (AllocationCountdown && kind == AllocationKind && !--AllocationCountdown)
                    throw AllocationFailure("Injected Vulkan allocation failure");
            }
            std::string                            SubmitError;
            bool                                   LostOnSubmit = false;
            State(const DeviceDesc& desc, const VulkanDeviceOptions& options) :
                Native(options), Frames(desc.FramesInFlight)
            {
                try
                {
                    for (auto& frame : Frames)
                        CreateFrame(frame);
                    CreateFrame(Standalone);
                    VkDescriptorSetLayoutBinding binding {
                        0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
                    VkDescriptorSetLayoutCreateInfo layout {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
                    layout.bindingCount = 1;
                    layout.pBindings    = &binding;
                    Check(vkCreateDescriptorSetLayout(Native.Logical, &layout, nullptr, &UITextureLayout));
                    binding.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
                    Check(vkCreateDescriptorSetLayout(Native.Logical, &layout, nullptr, &UISamplerLayout));
                    CreatePipelineCache();
                }
                catch (...)
                {
                    DestroyFrames();
                    throw;
                }
            }
            const std::string CacheIdentity = PlayerIdentity;
            void CreatePipelineCache()
            {
                const size_t prefix     = PipelineCachePrefixBytes + CacheIdentity.size();
                const auto& properties = Native.Properties;
                if (!PlayerDirectory.empty())
                {
                    const auto key = CacheIdentity + ComputeContentDigest(properties.pipelineCacheUUID, VK_UUID_SIZE);
                    PipelineCacheFile = PlayerDirectory / (ComputeContentDigest(key.data(), key.size()) + ".bin");
                }
                else if (const auto directory = GetUserCacheDirectory(); !directory.empty())
                    PipelineCacheFile = directory / "vulkan" /
                                        fmt::format("{:08x}-{:08x}.bin", properties.vendorID, properties.deviceID);
                VkPipelineCacheCreateInfo cache {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
                const auto                bytes = ReadUserCacheEntry(PipelineCacheFile, CacheLimit());
                if (bytes && bytes->size() >= prefix + VulkanCacheHeaderBytes &&
                    CacheWord(bytes->data()) == PipelineCacheFormat &&
                    CacheWord(bytes->data() + 4) == properties.driverVersion &&
                    (CacheIdentity.empty() || std::memcmp(bytes->data() + PipelineCachePrefixBytes,
                                                          CacheIdentity.data(),
                                                          CacheIdentity.size()) == 0) &&
                    MatchesVulkanCache(bytes->data() + prefix, properties))
                {
                    cache.initialDataSize = bytes->size() - prefix;
                    cache.pInitialData    = bytes->data() + prefix;
                    if (vkCreatePipelineCache(Native.Logical, &cache, nullptr, &PipelineCache) == VK_SUCCESS)
                    {
                        LoadedPipelineCacheBytes = cache.initialDataSize;
                        return;
                    }
                    cache.initialDataSize = 0;
                    cache.pInitialData    = nullptr;
                }
                Check(vkCreatePipelineCache(Native.Logical, &cache, nullptr, &PipelineCache));
            }

            void WarnCache(const char* reason)
            {
                if (!CacheIdentity.empty() && !std::exchange(CacheWriteFailed, true) && Log::GetCoreLogger())
                    CORE_WARN("Cannot save pipeline cache {} ({}). Keeping pipelines in memory.",
                              PipelineCacheFile.u8string(), reason);
            }
            void SavePipelineCache()
            {
                CheckThread();
                const size_t prefix    = PipelineCachePrefixBytes + CacheIdentity.size();
                const auto creations = PipelineCreations.load();
                if (PipelineCacheFile.empty() || SavedPipelineCreations == creations || CacheWriteFailed)
                    return;
                size_t bytes = 0;
                if (vkGetPipelineCacheData(Native.Logical, PipelineCache, &bytes, nullptr) != VK_SUCCESS ||
                    bytes < VulkanCacheHeaderBytes)
                    return;
                if (bytes > CacheLimit() - prefix - 64)
                {
                    WarnCache("size limit exceeded");
                    return;
                }
                std::vector<std::byte> entry(prefix + bytes);
                if (vkGetPipelineCacheData(Native.Logical, PipelineCache, &bytes, entry.data() + prefix) !=
                        VK_SUCCESS ||
                    bytes < VulkanCacheHeaderBytes)
                    return;
                entry.resize(prefix + bytes);
                for (size_t i = 0; i < sizeof(uint32_t); ++i)
                {
                    entry[i]                    = std::byte((PipelineCacheFormat >> (i * 8)) & 0xff);
                    entry[sizeof(uint32_t) + i] = std::byte((Native.Properties.driverVersion >> (i * 8)) & 0xff);
                }
                if (!CacheIdentity.empty())
                    std::memcpy(entry.data() + PipelineCachePrefixBytes, CacheIdentity.data(), CacheIdentity.size());
                // Vulkan owns the snapshot above. Only the file encoding and write can leave this thread.
                if (RunStartupWork(StartupEvents::Current(),
                                   [&] { return WriteUserCacheEntry(PipelineCacheFile, entry); }))
                    SavedPipelineCreations = creations;
                else
                    WarnCache("disk full or not writable");
            }
            void CheckThread() const
            {
                Require(std::this_thread::get_id() == Thread, "Device requires its owning thread");
            }
            unsigned RecordingLane() const
            {
                if (s_RecordingDevice == this)
                    return s_RecordingLane;
                CheckThread();
                return 0;
            }
            Descriptors& RecordingDescriptors() { return DescriptorLanes[RecordingLane()]; }
            void         PruneDescriptors()
            {
                for (auto& lane : DescriptorLanes)
                    for (auto it = lane.Cache.begin(); it != lane.Cache.end();)
                        it = it->second.expired() ? lane.Cache.erase(it) : std::next(it);
            }
            void CheckQueue() const
            {
                if (LostOnSubmit)
                    throw DeviceLost(SubmitError);
                if (!SubmitError.empty())
                    throw std::runtime_error(SubmitError);
            }
            void QueueCommand(VkCommandBuffer buffer, std::string_view name)
            {
                // Reserve before adding the buffer so name allocation cannot leave half an entry.
                if (!name.empty())
                    PendingPassNames.reserve(PendingPassNames.size() + name.size() + 2);
                VkCommandBufferSubmitInfo info {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
                info.commandBuffer = buffer;
                PendingCommands.push_back(info);
                if (!name.empty())
                {
                    if (!PendingPassNames.empty())
                        PendingPassNames += ", ";
                    PendingPassNames += name;
                }
            }
            void SubmitPending(VkFence fence = VK_NULL_HANDLE)
            {
                CheckQueue();
                if (PendingCommands.empty() && !fence)
                    return;

                VkSubmitInfo2 submit {VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
                submit.commandBufferInfoCount = uint32_t(PendingCommands.size());
                submit.pCommandBufferInfos    = PendingCommands.data();
                VkSemaphoreSubmitInfo wait {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
                if (UploadWait)
                {
                    wait.semaphore                = UploadTimeline;
                    wait.value                    = std::exchange(UploadWait, 0);
                    wait.stageMask                = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                    submit.waitSemaphoreInfoCount = 1;
                    submit.pWaitSemaphoreInfos    = &wait;
                    if (UploadObserver)
                        UploadObserver(Native.QueueFamily, Native.QueueFamily, submit);
                }
                VkResult result;
                {
                    KANS_PROFILE_SCOPE("Vulkan queue submit");
                    if (InjectedSubmitFailure == VK_SUCCESS)
                    {
                        ++Native.QueueSubmits;
                        result = vkQueueSubmit2(Native.Queue, 1, &submit, fence);
                    }
                    else
                        result = std::exchange(InjectedSubmitFailure, VK_SUCCESS);
                }
                if (result == VK_SUCCESS)
                    Native.TrackSubmit({fence, wait.semaphore, wait.value, fence ? "frame: " + PendingPassNames : PendingPassNames});
                else
                {
                    LostOnSubmit = result == VK_ERROR_DEVICE_LOST;
                    SubmitError = fmt::format("Vulkan queue submit failed{} ({})",
                                              LostOnSubmit ? " with VK_ERROR_DEVICE_LOST" : "",
                                              int(result));
                    if (!PendingPassNames.empty())
                        SubmitError += ". Batch passes: " + PendingPassNames;
                }
                PendingCommands.clear();
                PendingPassNames.clear();
                CheckQueue();
            }
            void CreateCommandPool(CommandPool& commands)
            {
                VkCommandPoolCreateInfo pool {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
                pool.queueFamilyIndex = Native.QueueFamily;
                Check(vkCreateCommandPool(Native.Logical, &pool, nullptr, &commands.Pool));
            }
            void CreateFrame(Frame& frame)
            {
                CreateCommandPool(frame.Pools[0]);
                VkFenceCreateInfo fence {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
                fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
                Check(vkCreateFence(Native.Logical, &fence, nullptr, &frame.Fence));
            }
            void ResetCommandPool(Frame& frame)
            {
                Require(frame.Serial <= CompletedSerial, "Command pools require a retired frame slot");
                for (auto& commands : frame.Pools)
                    if (commands.NextCommandBuffer)
                    {
                        Check(vkResetCommandPool(Native.Logical, commands.Pool, 0));
                        commands.NextCommandBuffer = 0;
                    }
            }
            void DestroyFrames()
            {
                auto destroy = [this](Frame& frame) {
                    if (frame.Fence)
                        vkDestroyFence(Native.Logical, frame.Fence, nullptr);
                    for (auto& commands : frame.Pools)
                        if (commands.Pool)
                            vkDestroyCommandPool(Native.Logical, commands.Pool, nullptr);
                    frame = {};
                };
                for (auto& frame : Frames)
                    destroy(frame);
                destroy(Standalone);
            }
            struct ModuleCache
            {
                std::mutex                                            Mutex;
                std::map<std::string, std::shared_ptr<StageMetadata>> Reflection;
                std::map<std::string, VkShaderModule>                 Modules;
            };
            std::array<ModuleCache, 64> PackagedModules;
            std::atomic<uint64_t>       ModuleCreations {0}, ModuleValidations {0};
            ~State()
            {
                DestroyFrames();
                for (const auto& cache : PackagedModules)
                    for (const auto& item : cache.Modules)
                        vkDestroyShaderModule(Native.Logical, item.second, nullptr);
                if (UploadPool)
                    vkDestroyCommandPool(Native.Logical, UploadPool, nullptr);
                if (UploadTimeline)
                    vkDestroySemaphore(Native.Logical, UploadTimeline, nullptr);
                vkDestroyDescriptorSetLayout(Native.Logical, UITextureLayout, nullptr);
                vkDestroyDescriptorSetLayout(Native.Logical, UISamplerLayout, nullptr);
                for (auto& lane : DescriptorLanes)
                    for (auto pool : lane.Pools)
                        vkDestroyDescriptorPool(Native.Logical, pool, nullptr);
                if (PipelineCache)
                    vkDestroyPipelineCache(Native.Logical, PipelineCache, nullptr);
            }
            std::pair<VkDescriptorPool, VkDescriptorSet> AllocateSet(VkDescriptorSetLayout layout)
            {
                auto& lane = RecordingDescriptors();
                for (auto pool : lane.Pools)
                {
                    VkDescriptorSetAllocateInfo allocation {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
                    allocation.descriptorPool     = pool;
                    allocation.descriptorSetCount = 1;
                    allocation.pSetLayouts        = &layout;
                    VkDescriptorSet set;
                    auto            result = vkAllocateDescriptorSets(Native.Logical, &allocation, &set);
                    if (result == VK_SUCCESS)
                    {
                        ++lane.Allocations;
                        return {pool, set};
                    }
                    if (result != VK_ERROR_OUT_OF_POOL_MEMORY && result != VK_ERROR_FRAGMENTED_POOL)
                        Check(result);
                }
                VkDescriptorPoolSize       sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4096},
                                                      {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 4096},
                                                      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 4096},
                                                      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4096},
                                                      {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4096},
                                                      {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 4096},
                                                      {VK_DESCRIPTOR_TYPE_SAMPLER, 4096},
                                                      {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4096}};
                VkDescriptorPoolCreateInfo pool {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
                pool.flags         = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
                pool.maxSets       = 1024;
                pool.poolSizeCount = 8;
                pool.pPoolSizes    = sizes;
                VkDescriptorPool native;
                Check(vkCreateDescriptorPool(Native.Logical, &pool, nullptr, &native));
                lane.Pools.push_back(native);
                return AllocateSet(layout);
            }
            Frame& Current()
            {
                CheckQueue();
                // Startup uploads and previews can submit before the application's
                // window begin. Retire/reset the slot before its first native command.
                if (UsesFrameSlots() && !FrameSlotReady)
                    PrepareFrameSlot();
                return (InFrame || UsesFrameSlots()) ? Frames[FrameIndex] : Standalone;
            }
            void   Drain()
            {
                if (!SubmittedUploads.empty())
                {
                    uint64_t completed = 0;
                    if (vkGetSemaphoreCounterValue(Native.Logical, UploadTimeline, &completed) == VK_SUCCESS)
                        while (!SubmittedUploads.empty() && SubmittedUploads.front().Value <= completed)
                        {
                            auto command = SubmittedUploads.front().Buffer;
                            vkFreeCommandBuffers(Native.Logical, UploadPool, 1, &command);
                            SubmittedUploads.pop_front();
                        }
                }
                // Destructors may enqueue more work while retained command captures
                // are being released. Drain only after queue/fence completion.
                std::vector<std::function<void()>> compiled;
                {
                    std::lock_guard lock(RecordingDeletions);
                    compiled.swap(PipelineDeletions);
                }
                for (auto& dispose : compiled)
                    Deletions.Enqueue(Retiring ? CompletedSerial : NextSerial, std::move(dispose));
                const auto count = Deletions.Retire(CompletedSerial);
                LiveResources.fetch_sub(count, std::memory_order_relaxed);
                PendingDestructions.fetch_sub(count, std::memory_order_relaxed);
            }
            void   Retire(bool resetPools = true);
            double PrepareFrameSlot(bool measureFence = false);
            bool   UsesFrameSlots() const
            {
                return Native.Options.AsynchronousWindowFrames || Native.Options.AsynchronousHeadlessFrames;
            }
            void FinishFrameSlot(const std::shared_ptr<State>& owner);
#ifdef TRACY_ENABLE
            void CollectProfiler(const std::shared_ptr<State>& owner);
#endif
        };
        struct Allocation
        {
            std::shared_ptr<State> Owner;
            std::function<void()>  Delete;
            explicit Allocation(std::shared_ptr<State> state) : Owner(std::move(state))
            {
                Owner->LiveResources.fetch_add(1, std::memory_order_relaxed);
            }
            ~Allocation()
            {
                if (Owner->Alive && Delete)
                {
                    std::unique_lock lock(Owner->RecordingDeletions, std::defer_lock);
                    if (s_RecordingDevice == Owner.get() || s_PipelineDevice == Owner.get())
                        lock.lock();
                    if (s_PipelineDevice == Owner.get())
                        Owner->PipelineDeletions.push_back(std::move(Delete));
                    else
                        Owner->Deletions.Enqueue(Owner->Retiring ? Owner->CompletedSerial : Owner->NextSerial,
                                                 std::move(Delete));
                    Owner->PendingDestructions.fetch_add(1, std::memory_order_relaxed);
                }
                else if (!Delete)
                    Owner->LiveResources.fetch_sub(1, std::memory_order_relaxed);
            }
        };
        struct VKBuffer final : Buffer
        {
            Allocation    Memory;
            BufferDesc    Desc;
            VkBuffer      Native = VK_NULL_HANDLE;
            VmaAllocation Alloc  = VK_NULL_HANDLE;
            void*         Mapped = nullptr;
            Access        Last, Writer, Visible;
            size_t        PendingWrites = 0;
            VKBuffer(std::shared_ptr<State> owner, BufferDesc desc, VkBufferUsageFlags extra = 0) :
                Memory(std::move(owner)), Desc(desc)
            {
                Require(desc.Bytes && uint32_t(desc.Usage) && !(uint32_t(desc.Usage) & ~255u),
                        "Invalid buffer description");
                VkBufferCreateInfo buffer {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
                buffer.size = desc.Bytes;
                if (Has(desc.Usage, BufferUsage::Indirect))
                    buffer.usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
                if (Has(desc.Usage, BufferUsage::Vertex))
                    buffer.usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
                if (Has(desc.Usage, BufferUsage::Index))
                    buffer.usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
                if (Has(desc.Usage, BufferUsage::Uniform))
                    buffer.usage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
                if (Has(desc.Usage, BufferUsage::Storage))
                    buffer.usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
                if (Has(desc.Usage, BufferUsage::CopySource))
                    buffer.usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
                if (Has(desc.Usage, BufferUsage::CopyDestination))
                    buffer.usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
                if (Has(desc.Usage, BufferUsage::Indirect) && Memory.Owner->Native.Rays.TraceRaysIndirect)
                    buffer.usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
                buffer.usage |= extra;
                if (Has(desc.Usage, BufferUsage::AccelerationStructureInput))
                {
                    Require(Memory.Owner->Native.Rays.AccelerationStructures, "Acceleration structures unavailable");
                    buffer.usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                    VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
                }
                VmaAllocationCreateInfo allocation {};
                allocation.usage = desc.Memory == MemoryUsage::DeviceLocal ? VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE :
                                                                             VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
                if (desc.Memory != MemoryUsage::DeviceLocal)
                    allocation.flags =
                        VMA_ALLOCATION_CREATE_MAPPED_BIT |
                        (desc.Memory == MemoryUsage::Upload ? VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT :
                                                              VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT);
                VmaAllocationInfo info {};
                auto              allocator = Memory.Owner->Native.Allocator;
                Check(vmaCreateBuffer(allocator, &buffer, &allocation, &Native, &Alloc, &info));
                VkMemoryPropertyFlags properties = 0;
                if (desc.MeshBuffer)
                    vmaGetMemoryTypeProperties(allocator, info.memoryType, &properties);
                const bool mesh = (properties & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0;
                try
                {
                    Memory.Delete = [allocator,
                                     mesh,
                                     buffer = Native,
                                     alloc  = Alloc,
                                     owner  = Memory.Owner.get(),
                                     bytes  = info.size] {
                        KANS_PROFILE_FREE(alloc, VmaProfilerPool);
                        vmaDestroyBuffer(allocator, buffer, alloc);
                        owner->Native.BufferAllocationBytes -= bytes;
                        if (mesh)
                            owner->Native.MeshAllocationBytes -= bytes;
                    };
                }
                catch (...)
                {
                    vmaDestroyBuffer(allocator, Native, Alloc);
                    throw;
                }
                if (Has(Desc.Usage, BufferUsage::AccelerationStructureInput))
                {
                    VkBufferDeviceAddressInfo address {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
                    address.buffer = Native;
                    DeviceAddress = vkGetBufferDeviceAddress(Memory.Owner->Native.Logical, &address);
                }
                NameObject(*Memory.Owner, VK_OBJECT_TYPE_BUFFER, (uint64_t)Native, Desc.DebugName);
                ++Memory.Owner->BufferCreations;
                Mapped = info.pMappedData;
                Memory.Owner->Native.BufferAllocationBytes += info.size;
                if (mesh)
                    Memory.Owner->Native.MeshAllocationBytes += info.size;
                KANS_PROFILE_ALLOC(Alloc, info.size, VmaProfilerPool);
            }
            uint64_t DeviceAddress = 0;
            uint64_t GetDeviceAddress() const override { return DeviceAddress; }
            const BufferDesc& GetDesc() const override { return Desc; }
            bool              IsReadbackReady() const override
            {
                Memory.Owner->CheckThread();
                return Desc.Memory == MemoryUsage::Readback && PendingWrites == 0;
            }
            void              Write(size_t offset, const void* data, size_t bytes) override
            {
                Memory.Owner->CheckThread();
                Require(Desc.Memory == MemoryUsage::Upload && (data || !bytes), "Write requires an upload buffer");
                Range(Desc.Bytes, offset, bytes);
                if (bytes)
                    std::memcpy(static_cast<uint8_t*>(Mapped) + offset, data, bytes);
                Check(vmaFlushAllocation(Memory.Owner->Native.Allocator, Alloc, offset, bytes));
                KANS_FRAME_STAT(if (bytes && Memory.Owner->Native.ProfileFrames) {
                    ++Memory.Owner->Native.FrameCounters.BufferUploads;
                    Memory.Owner->Native.FrameCounters.BufferUploadBytes += bytes;
                })
                // Host writes precede submission; the next inferred use includes
                // the host access in its dependency (also for noncoherent memory).
                Last = Writer = {VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_WRITE_BIT};
                Visible       = {};
                if (Memory.Owner->BufferWrites)
                    Memory.Owner->BufferWrites(Desc, offset, data, bytes);
            }
            std::vector<uint8_t> Read(size_t offset, size_t bytes) const override
            {
                Memory.Owner->CheckThread();
                Require(Desc.Memory == MemoryUsage::Readback && PendingWrites == 0,
                        "Readback requires frame retirement or WaitIdle");
                Range(Desc.Bytes, offset, bytes);
                Check(vmaInvalidateAllocation(Memory.Owner->Native.Allocator, Alloc, offset, bytes));
                const auto* start = static_cast<const uint8_t*>(Mapped) + offset;
                return {start, start + bytes};
            }
        };
        struct VKQueries final : TimestampQueryPool
        {
            Allocation  Memory;
            VkQueryPool Native = VK_NULL_HANDLE;
            uint32_t    Count;
            uint32_t    PendingWrites = 0;
            bool        HasWrites     = false;
            VKQueries(std::shared_ptr<State> owner, uint32_t count) : Memory(std::move(owner)), Count(count)
            {
                Require(count > 0, "Empty timestamp pool");
                VkQueryPoolCreateInfo desc {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
                desc.queryType  = VK_QUERY_TYPE_TIMESTAMP;
                desc.queryCount = count;
                Check(vkCreateQueryPool(Memory.Owner->Native.Logical, &desc, nullptr, &Native));
                Memory.Delete = [device = Memory.Owner->Native.Logical, pool = Native] {
                    vkDestroyQueryPool(device, pool, nullptr);
                };
            }
            double GetTimestampPeriod() const override
            {
                return Memory.Owner->Native.Properties.limits.timestampPeriod;
            }
            uint32_t GetValidBits() const override { return Memory.Owner->Native.TimestampValidBits; }
            std::optional<std::vector<uint64_t>> TryGetResults() const override
            {
                Memory.Owner->CheckThread();
                if (PendingWrites || !HasWrites)
                    return {};
                std::vector<std::array<uint64_t, 2>> data(Count);
                auto result = vkGetQueryPoolResults(Memory.Owner->Native.Logical,
                                                    Native,
                                                    0,
                                                    Count,
                                                    data.size() * sizeof(data[0]),
                                                    data.data(),
                                                    sizeof(data[0]),
                                                    VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
                if (result == VK_NOT_READY)
                    return {};
                Check(result);
                std::vector<uint64_t> ticks;
                for (auto entry : data)
                {
                    if (!entry[1])
                        return {};
                    ticks.push_back(entry[0]);
                }
                return ticks;
            }
        };
        uint32_t Width(const TextureDesc& d, uint32_t mip) { return std::max(1u, d.Width >> mip); }
        uint32_t Height(const TextureDesc& d, uint32_t mip) { return std::max(1u, d.Height >> mip); }
        uint32_t Depth(const TextureDesc& d, uint32_t mip) { return std::max(1u, d.Depth >> mip); }
        size_t   TextureBytes(const TextureDesc& d, TextureSubresource sub)
        {
            Require(sub.Mip < d.MipLevels && sub.Face < (d.Dimension == TextureDimension::Cube ? 6u : d.ArrayLayers),
                    "Invalid texture subresource");
            const auto block = TextureBlockExtent(d.PixelFormat);
            return size_t(TextureBlockCount(Width(d, sub.Mip), block)) * TextureBlockCount(Height(d, sub.Mip), block) *
                   Depth(d, sub.Mip) * Info(d.PixelFormat).Bytes;
        }
        uint32_t SupportedSamples(const Context& context, const TextureDesc& desc)
        {
            if (TextureBlockExtent(desc.PixelFormat) > 1 && !context.BlockCompression)
                return 0;
            auto              f     = Info(desc.PixelFormat);
            VkImageUsageFlags usage = 0;
            if (Has(desc.Usage, TextureUsage::Storage))
            {
                if (!context.ExtendedStorageFormats &&
                    (desc.PixelFormat == Format::RG16Float || desc.PixelFormat == Format::R16Float ||
                     desc.PixelFormat == Format::R8Unorm))
                    return 0;
                usage |= VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            }
            if (Has(desc.Usage, TextureUsage::Sampled))
                usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
            if (Has(desc.Usage, TextureUsage::RenderTarget))
                usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            if (Has(desc.Usage, TextureUsage::DepthStencil))
                usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
            if (Has(desc.Usage, TextureUsage::CopySource))
                usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            if (Has(desc.Usage, TextureUsage::CopyDestination))
                usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            if (!usage)
                return 0;
            VkImageFormatProperties properties {};
            if (vkGetPhysicalDeviceImageFormatProperties(
                    context.Physical,
                    f.Native,
                    desc.Dimension == TextureDimension::Texture3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D,
                    VK_IMAGE_TILING_OPTIMAL,
                    usage,
                    (desc.Dimension == TextureDimension::Cube || desc.Dimension == TextureDimension::CubeArray) ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0,
                    &properties) != VK_SUCCESS)
                return 0;
            uint32_t counts = properties.sampleCounts & (Has(desc.Usage, TextureUsage::Storage) ? 1u : 15u);
            if (desc.MipLevels != 1 || desc.Dimension != TextureDimension::Texture2D)
                return counts & 1u;
            const auto& limits = context.Properties.limits;
            if (Has(desc.Usage, TextureUsage::RenderTarget))
                counts &= limits.framebufferColorSampleCounts;
            if (Has(desc.Usage, TextureUsage::DepthStencil))
            {
                counts &= limits.framebufferDepthSampleCounts;
                if (f.Stencil())
                    counts &= limits.framebufferStencilSampleCounts;
            }
            if (Has(desc.Usage, TextureUsage::Sampled))
            {
                counts &= f.Depth()                           ? limits.sampledImageDepthSampleCounts :
                          desc.PixelFormat == Format::R32Uint ? limits.sampledImageIntegerSampleCounts :
                                                                limits.sampledImageColorSampleCounts;
            }
            if (Has(desc.Usage, TextureUsage::Sampled) && f.Stencil())
                counts &= limits.sampledImageStencilSampleCounts;
            return counts;
        }
        struct VKTexture final : Texture
        {
            struct UIView
            {
                SamplerDesc     Desc;
                Handle<Sampler> Sampling;
                VkDescriptorSet Set;
                VkDescriptorSet SamplerSet;
            };
            std::vector<UIView>      UIViews;
            Allocation               Memory;
            TextureDesc              Desc;
            VkImage                  Native = VK_NULL_HANDLE;
            VkImageView              SampledView = VK_NULL_HANDLE;
            VkImageView              ArrayView = VK_NULL_HANDLE;
            VmaAllocation            Alloc  = VK_NULL_HANDLE;
            uint64_t                 AllocationBytes = 0;
            std::vector<VkImageView> Views;
            struct SampleView
            {
                TextureSubresource Sub;
                TextureAspect      Aspect;
                VkImageView        Native;
            };
            std::shared_ptr<std::vector<SampleView>> SampleViews;
            std::mutex                               SampleViewsMutex;
            VkImageView                              SampleViewFor(TextureSubresource sub, TextureAspect aspect)
            {
                std::lock_guard lock(SampleViewsMutex);
                TextureBytes(Desc, sub);
                Require(aspect != TextureAspect::Stencil || Info(Desc.PixelFormat).Stencil(), "No stencil aspect");
                if (!SampleViews)
                {
                    SampleViews   = std::make_shared<std::vector<SampleView>>();
                    auto previous = std::move(Memory.Delete);
                    Memory.Delete =
                        [previous = std::move(previous), device = Memory.Owner->Native.Logical, views = SampleViews] {
                            for (auto& view : *views)
                                vkDestroyImageView(device, view.Native, nullptr);
                            previous();
                        };
                }
                for (auto& view : *SampleViews)
                    if (view.Sub.Mip == sub.Mip && view.Sub.Face == sub.Face && view.Aspect == aspect)
                        return view.Native;
                VkImageViewCreateInfo view {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
                view.image    = Native;
                view.viewType =
                    Desc.Dimension == TextureDimension::Texture3D ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
                view.format   = Info(Desc.PixelFormat).Native;
                auto mask =
                    aspect == TextureAspect::Stencil ?
                        VK_IMAGE_ASPECT_STENCIL_BIT :
                        (Info(Desc.PixelFormat).Depth() ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT);
                view.subresourceRange = {VkImageAspectFlags(mask), sub.Mip, 1, sub.Face, 1};
                VkImageView result;
                Check(vkCreateImageView(Memory.Owner->Native.Logical, &view, nullptr, &result));
                SampleViews->push_back({sub, aspect, result});
                return result;
            }
            std::vector<Access>      Last, Writer, Visible;
            size_t                   Index(TextureSubresource sub) const { return sub.Face * Desc.MipLevels + sub.Mip; }
            VKTexture(std::shared_ptr<State> owner, TextureDesc desc) : Memory(std::move(owner)), Desc(desc)
            {
                Require(desc.Width && desc.Height && desc.Depth && desc.MipLevels && desc.ArrayLayers &&
                            (desc.Dimension == TextureDimension::Texture3D ?
                                 (desc.ArrayLayers == 1 && desc.Samples == 1 &&
                                  !Has(desc.Usage, TextureUsage::RenderTarget) &&
                                  !Has(desc.Usage, TextureUsage::DepthStencil)) :
                                 desc.Depth == 1) &&
                            (desc.Dimension != TextureDimension::Cube || desc.ArrayLayers == 1) &&
                            (desc.Dimension != TextureDimension::CubeArray ||
                             (desc.ArrayLayers % 6 == 0 && desc.Width == desc.Height && desc.Samples == 1)) &&
                            uint32_t(desc.Usage) && !(uint32_t(desc.Usage) & ~63u),
                        "Invalid texture description");
                auto f = Info(desc.PixelFormat);
                if (Has(desc.Usage, TextureUsage::Storage))
                {
                    VkFormatProperties properties {};
                    vkGetPhysicalDeviceFormatProperties(Memory.Owner->Native.Physical, f.Native, &properties);
                    Require(!f.Depth() && desc.Samples == 1 &&
                                (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT),
                            "Storage texture format is unsupported by device");
                }
                Require((desc.Samples == 1 || desc.Samples == 2 || desc.Samples == 4 || desc.Samples == 8) &&
                            (SupportedSamples(Memory.Owner->Native, desc) & desc.Samples),
                        "Unsupported texture sample count");
                uint32_t maxMips = 1;
                for (uint32_t size = std::max({desc.Width, desc.Height, desc.Depth}); size > 1; size >>= 1)
                    ++maxMips;
                Require(desc.MipLevels <= maxMips &&
                            (desc.Dimension != TextureDimension::Cube || desc.Width == desc.Height),
                        "Invalid texture mip count or cube extent");
                Require((!Has(desc.Usage, TextureUsage::RenderTarget) || !f.Depth()) &&
                            (!Has(desc.Usage, TextureUsage::DepthStencil) || f.Depth()),
                        "Attachment format/usage mismatch");
                VkImageCreateInfo image {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
                image.flags       = (desc.Dimension == TextureDimension::Cube || desc.Dimension == TextureDimension::CubeArray) ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
                image.imageType   = desc.Dimension == TextureDimension::Texture3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
                image.format      = f.Native;
                image.extent      = {desc.Width, desc.Height, desc.Depth};
                image.mipLevels   = desc.MipLevels;
                image.arrayLayers = desc.Dimension == TextureDimension::Cube ? 6 : desc.ArrayLayers;
                image.samples     = VkSampleCountFlagBits(desc.Samples);
                image.tiling      = VK_IMAGE_TILING_OPTIMAL;
                if (Has(desc.Usage, TextureUsage::Storage))
                    image.usage |= VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
                if (Has(desc.Usage, TextureUsage::Sampled))
                    image.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
                if (Has(desc.Usage, TextureUsage::RenderTarget))
                    image.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
                if (Has(desc.Usage, TextureUsage::DepthStencil))
                    image.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
                if (Has(desc.Usage, TextureUsage::CopySource))
                    image.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
                if (Has(desc.Usage, TextureUsage::CopyDestination))
                    image.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
                VkImageFormatProperties properties;
                Check(vkGetPhysicalDeviceImageFormatProperties(Memory.Owner->Native.Physical,
                                                               image.format,
                                                               image.imageType,
                                                               image.tiling,
                                                               image.usage,
                                                               image.flags,
                                                               &properties));
                Require(desc.Width <= properties.maxExtent.width && desc.Height <= properties.maxExtent.height &&
                            desc.Depth <= properties.maxExtent.depth && desc.ArrayLayers <= properties.maxArrayLayers &&
                            desc.MipLevels <= properties.maxMipLevels,
                        "Texture dimensions exceed device format limits");
                VmaAllocationCreateInfo allocation {};
                allocation.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
                auto allocator   = Memory.Owner->Native.Allocator;
                auto device      = Memory.Owner->Native.Logical;
                VmaAllocationInfo allocationInfo {};
                Check(vmaCreateImage(allocator, &image, &allocation, &Native, &Alloc, &allocationInfo));
                try
                {
                    Last.resize(size_t(image.arrayLayers) * image.mipLevels);
                    Writer.resize(Last.size());
                    Visible.resize(Last.size());
                    if (image.usage & (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                       VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT))
                    {
                        Views.resize(Last.size(), VK_NULL_HANDLE);
                        for (uint32_t face = 0; face < image.arrayLayers; ++face)
                            for (uint32_t mip = 0; mip < image.mipLevels; ++mip)
                            {
                                VkImageViewCreateInfo view {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
                                view.image            = Native;
                                view.viewType = desc.Dimension == TextureDimension::Texture3D ? VK_IMAGE_VIEW_TYPE_3D :
                                                                                                VK_IMAGE_VIEW_TYPE_2D;
                                view.format           = f.Native;
                                view.subresourceRange = {f.Aspects, mip, 1, face, 1};
                                Check(vkCreateImageView(device, &view, nullptr, &Views[Index({mip, face})]));
                            }
                    }
                    if (Has(desc.Usage, TextureUsage::Sampled) ||
                        (desc.Dimension == TextureDimension::Texture2DArray && Has(desc.Usage, TextureUsage::Storage)))
                    {
                        VkImageViewCreateInfo view {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
                        view.image = Native;
                        view.viewType =
                            desc.Dimension == TextureDimension::Texture3D ?
                                VK_IMAGE_VIEW_TYPE_3D :
                            desc.Dimension == TextureDimension::Cube ?
                                VK_IMAGE_VIEW_TYPE_CUBE :
                            desc.Dimension == TextureDimension::CubeArray ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY :
                                (desc.ArrayLayers > 1 || desc.Dimension == TextureDimension::Texture2DArray ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D);
                        view.format           = f.Native;
                        view.subresourceRange = {f.Depth() ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT) : f.Aspects,
                                                 0,
                                                 desc.MipLevels,
                                                 0,
                                                 image.arrayLayers};
                        Check(vkCreateImageView(device, &view, nullptr, &SampledView));
                        if (desc.Dimension == TextureDimension::Texture2D && desc.Width == 1 && desc.Height == 1 && desc.ArrayLayers == 1)
                        {
                            view.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
                            Check(vkCreateImageView(device, &view, nullptr, &ArrayView));
                        }
                        if (desc.Dimension == TextureDimension::Cube && Memory.Owner->Native.CubeArrays)
                        {
                            view.viewType = VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
                            Check(vkCreateImageView(device, &view, nullptr, &ArrayView));
                        }
                    }
                    const bool renderTarget =
                        Has(Desc.Usage, TextureUsage::RenderTarget) || Has(Desc.Usage, TextureUsage::DepthStencil);
                    Memory.Delete = [allocator,
                                     renderTarget,
                                     product = Desc.ProductTexture,
                                     device,
                                     image   = Native,
                                     alloc   = Alloc,
                                     views   = Views,
                                     sampled = SampledView,
                                     arrayView = ArrayView,
                                     owner   = Memory.Owner.get(),
                                     bytes   = allocationInfo.size] {
                        owner->Native.TextureAllocationBytes -= bytes;
                        if (renderTarget)
                            owner->Native.RenderTargetAllocationBytes -= bytes;
                        if (product)
                            owner->Native.ProductTextureAllocationBytes -= bytes;
                        if (arrayView) vkDestroyImageView(device, arrayView, nullptr);
                        if (sampled)
                            vkDestroyImageView(device, sampled, nullptr);
                        for (auto view : views)
                            vkDestroyImageView(device, view, nullptr);
                        KANS_PROFILE_FREE(alloc, VmaProfilerPool);
                        vmaDestroyImage(allocator, image, alloc);
                    };
                    AllocationBytes = allocationInfo.size;
                    Memory.Owner->Native.TextureAllocationBytes += AllocationBytes;
                    if (renderTarget)
                        Memory.Owner->Native.RenderTargetAllocationBytes += AllocationBytes;
                    if (Desc.ProductTexture)
                        Memory.Owner->Native.ProductTextureAllocationBytes += AllocationBytes;
                    NameObject(*Memory.Owner, VK_OBJECT_TYPE_IMAGE, (uint64_t)Native, Desc.DebugName);
                    KANS_PROFILE_ALLOC(Alloc, allocationInfo.size, VmaProfilerPool);
                }
                catch (...)
                {
                    if (ArrayView) vkDestroyImageView(device, ArrayView, nullptr);
                    if (SampledView)
                        vkDestroyImageView(device, SampledView, nullptr);
                    for (auto view : Views)
                        if (view)
                            vkDestroyImageView(device, view, nullptr);
                    vmaDestroyImage(allocator, Native, Alloc);
                    throw;
                }
            }
            const TextureDesc& GetDesc() const override { return Desc; }
            uint64_t           GetAllocationBytes() const override { return AllocationBytes; }
        };
        struct VKSampler final : Sampler
        {
            SamplerDesc        Desc;
            const SamplerDesc& GetDesc() const override { return Desc; }
            Allocation Memory;
            VkSampler  Native = VK_NULL_HANDLE;
            bool       Comparison = false;
            VKSampler(std::shared_ptr<State> owner, const SamplerDesc& desc) : Desc(desc), Memory(std::move(owner))
            {
                Require(std::isfinite(desc.MinLod) && std::isfinite(desc.MaxLod) && desc.MinLod >= 0 &&
                            desc.MaxLod >= desc.MinLod,
                        "Invalid sampler LOD range");
                auto address = [](AddressMode value) {
                    switch (value)
                    {
                        case AddressMode::Repeat:
                            return VK_SAMPLER_ADDRESS_MODE_REPEAT;
                        case AddressMode::ClampToEdge:
                            return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
                        case AddressMode::MirrorRepeat:
                            return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
                    }
                    throw std::invalid_argument("Invalid sampler address mode");
                };
                VkSamplerCreateInfo sampler {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
                sampler.minFilter = desc.Min == Filter::Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
                sampler.magFilter = desc.Mag == Filter::Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
                sampler.mipmapMode =
                    desc.Mip == Filter::Linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
                sampler.addressModeU = address(desc.U);
                sampler.addressModeV = address(desc.V);
                sampler.addressModeW = address(desc.W);
                Require(uint32_t(desc.Compare) <= uint32_t(CompareOp::Always), "Invalid sampler comparison");
                Comparison            = desc.CompareEnabled;
                sampler.compareEnable = desc.CompareEnabled;
                sampler.compareOp     = static_cast<VkCompareOp>(uint32_t(desc.Compare));
                sampler.mipLodBias    = std::clamp(desc.MipLodBias,
                                                   -Memory.Owner->Native.Properties.limits.maxSamplerLodBias,
                                                   Memory.Owner->Native.Properties.limits.maxSamplerLodBias);
                sampler.minLod       = desc.MinLod;
                sampler.maxLod       = desc.MaxLod;
                auto device          = Memory.Owner->Native.Logical;
                Check(vkCreateSampler(device, &sampler, nullptr, &Native));
                Memory.Delete = [device, sampler = Native] { vkDestroySampler(device, sampler, nullptr); };
            }
        };
        template<class T, class U>
        std::shared_ptr<T> Cast(const Handle<U>& resource, const std::shared_ptr<State>& state)
        {
            auto value = std::dynamic_pointer_cast<T>(resource);
            Require(value && value->Memory.Owner == state, "Resource belongs to another device or backend");
            return value;
        }
#include "VulkanRayTracing.inl"
#include "VulkanGraphics.inl"
#include "VulkanRayPipeline.inl"
        constexpr Access TransferRead {VK_PIPELINE_STAGE_2_COPY_BIT,
                                       VK_ACCESS_2_TRANSFER_READ_BIT,
                                       VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
        constexpr Access TransferWrite {VK_PIPELINE_STAGE_2_COPY_BIT,
                                        VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL};
        // NV2: buffer fills/updates execute at CLEAR, but older validation layers
        // classify them at COPY (Khronos VVL #7406). Cover both in every dependency,
        // including the producer retained after a read and readback host exports.
        constexpr Access BufferClearWrite {VK_PIPELINE_STAGE_2_CLEAR_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,
                                           VK_ACCESS_2_TRANSFER_WRITE_BIT};
        bool             Writes(VkAccessFlags2 access)
        {
            return (access & (VK_ACCESS_2_HOST_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT |
                              VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_WRITE_BIT |
                              VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                              VK_ACCESS_2_MEMORY_WRITE_BIT)) != 0;
        }
        constexpr Access HostRead {VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT};
        struct NativeVertexView
        {
            VkBuffer     Buffer = VK_NULL_HANDLE;
            VkDeviceSize Offset = 0;

            bool operator!=(const NativeVertexView& other) const
            {
                return Buffer != other.Buffer || Offset != other.Offset;
            }
        };
        struct NativeIndexView
        {
            VkBuffer     Buffer = VK_NULL_HANDLE;
            VkDeviceSize Offset = 0;
            VkIndexType  Type   = VK_INDEX_TYPE_UINT32;

            bool operator!=(const NativeIndexView& other) const
            {
                return Buffer != other.Buffer || Offset != other.Offset || Type != other.Type;
            }
        };
        struct BarrierPlan
        {
            struct Batch
            {
                size_t Flush;
                size_t BufferEnd, ImageEnd;
            };
            std::vector<Batch>                  Batches;
            std::vector<VkBufferMemoryBarrier2> Buffers;
            std::vector<VkImageMemoryBarrier2>  Images;
            size_t                              Flushes = 0;
        };

        // Keep the resource history transactional until the command buffers can be queued.
        struct BarrierHistory
        {
            struct Entry
            {
                Access *Last, *Writer, *Visible;
                Access  PreviousLast, PreviousWriter, PreviousVisible;
            };
            std::vector<Entry> Entries;
            void               Remember(Access& last, Access& writer, Access& visible)
            {
                Entries.push_back({&last, &writer, &visible, last, writer, visible});
            }
            ~BarrierHistory()
            {
                for (auto it = Entries.rbegin(); it != Entries.rend(); ++it)
                {
                    *it->Last    = it->PreviousLast;
                    *it->Writer  = it->PreviousWriter;
                    *it->Visible = it->PreviousVisible;
                }
            }
        };

        struct Execution
        {
            std::shared_ptr<State>              Owner;
            State::CommandPool*                 Pool   = nullptr;
            VkCommandBuffer                     Native = VK_NULL_HANDLE;
            std::vector<Handle<Resource>>       Temporary;
            std::vector<VkBufferMemoryBarrier2> BufferBarriers;
            std::vector<VkImageMemoryBarrier2>  ImageBarriers;
            BarrierPlan*                        Planning   = nullptr;
            BarrierHistory*                     History    = nullptr;
            const BarrierPlan*                  Planned    = nullptr;
            size_t                              FlushIndex = 0, BatchIndex = 0;
            size_t                              BufferStart = 0, ImageStart = 0;
            KANS_FRAME_STAT(DeviceFrameCounters Counters {};)

            static void Emit(VkCommandBuffer               command,
                             const VkBufferMemoryBarrier2* buffers,
                             size_t                        bufferCount,
                             const VkImageMemoryBarrier2*  images,
                             size_t                        imageCount)
            {
                VkDependencyInfo dependency {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                dependency.bufferMemoryBarrierCount = uint32_t(bufferCount);
                dependency.pBufferMemoryBarriers    = buffers;
                dependency.imageMemoryBarrierCount  = uint32_t(imageCount);
                dependency.pImageMemoryBarriers     = images;
                vkCmdPipelineBarrier2(command, &dependency);
            }
            void FlushBarriers()
            {
                if (Planned)
                {
                    const auto flush = FlushIndex++;
                    if (BatchIndex == Planned->Batches.size() || Planned->Batches[BatchIndex].Flush != flush)
                        return;
                    const auto& batch = Planned->Batches[BatchIndex++];
                    Emit(Native,
                         BufferStart == batch.BufferEnd ? nullptr : Planned->Buffers.data() + BufferStart,
                         batch.BufferEnd - BufferStart,
                         ImageStart == batch.ImageEnd ? nullptr : Planned->Images.data() + ImageStart,
                         batch.ImageEnd - ImageStart);
                    BufferStart = batch.BufferEnd;
                    ImageStart  = batch.ImageEnd;
                    return;
                }
                const auto flush = FlushIndex++;
                if (BufferBarriers.empty() && ImageBarriers.empty())
                    return;
                if (Planning)
                {
                    Planning->Buffers.insert(Planning->Buffers.end(), BufferBarriers.begin(), BufferBarriers.end());
                    Planning->Images.insert(Planning->Images.end(), ImageBarriers.begin(), ImageBarriers.end());
                    Planning->Batches.push_back({flush, Planning->Buffers.size(), Planning->Images.size()});
                }
                else
                {
                    if (Owner->Barriers)
                        Owner->Barriers(BufferBarriers, ImageBarriers);
                    Emit(Native,
                         BufferBarriers.data(),
                         BufferBarriers.size(),
                         ImageBarriers.data(),
                         ImageBarriers.size());
                }
                BufferBarriers.clear();
                ImageBarriers.clear();
            }
            const VKPipeline* GraphicsPipeline = nullptr;
            struct GraphicsSet
            {
                const VKGroup*  Group   = nullptr;
                const uint32_t* Offsets = nullptr;
                size_t          Count   = 0;
            };
            std::array<GraphicsSet, 4>       GraphicsSets {};
            std::array<NativeVertexView, 16> GraphicsVertices {};
            NativeIndexView                  GraphicsIndex;
            std::array<uint8_t, 128>         GraphicsPush {};
            const char*                      Label = nullptr;
            explicit Execution(std::shared_ptr<State> state, const char* label = nullptr, unsigned lane = 0) :
                Execution(state, state->Current().Pools[lane], label)
            {}
            Execution(std::shared_ptr<State> state,
                      State::CommandPool&    pool,
                      const char*            label,
                      const BarrierPlan*     planned = nullptr) :
                Owner(std::move(state)), Pool(&pool), Planned(planned), Label(label)
            {
                if (!Pool->Pool)
                    Owner->CreateCommandPool(*Pool);
                Begin();
            }
            Execution(std::shared_ptr<State> state, BarrierPlan& plan, BarrierHistory& history) :
                Owner(std::move(state)), Planning(&plan), History(&history)
            {}
            void Begin()
            {
                auto& buffers = Pool->CommandBuffers;
                if (Pool->NextCommandBuffer == buffers.size())
                {
                    VkCommandBufferAllocateInfo allocation {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
                    allocation.commandPool        = Pool->Pool;
                    allocation.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                    allocation.commandBufferCount = 1;
                    auto&      command            = buffers.emplace_back();
                    const auto result = vkAllocateCommandBuffers(Owner->Native.Logical, &allocation, &command);
                    if (result != VK_SUCCESS)
                        buffers.pop_back();
                    Check(result);
                    ++Owner->CommandBufferAllocations;
                }
                Native           = buffers[Pool->NextCommandBuffer++];
                GraphicsPipeline = nullptr;
                GraphicsSets     = {};
                GraphicsVertices = {};
                GraphicsIndex    = {};
                VkCommandBufferBeginInfo begin {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                Check(vkBeginCommandBuffer(Native, &begin));
#ifndef KS_DIST
                if (Label && Owner->Native.BeginLabel && Owner->Native.EndLabel)
                {
                    VkDebugUtilsLabelEXT info {VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT};
                    info.pLabelName = Label;
                    Owner->Native.BeginLabel(Native, &info);
                    ++Owner->LabelBegins;
                }
#endif
            }
            void End()
            {
                FlushBarriers();
#ifndef KS_DIST
                if (Label && Owner->Native.BeginLabel && Owner->Native.EndLabel)
                {
                    Owner->Native.EndLabel(Native);
                    ++Owner->LabelEnds;
                }
#endif
                Check(vkEndCommandBuffer(Native));
            }
            void Queue()
            {
                End();
                Owner->QueueCommand(Native, Label ? Label : "");
            }
#ifndef KS_DIST
            void PublishCounters() const
            {
                auto& total = Owner->Native.FrameCounters;
                total.PipelineBinds += Counters.PipelineBinds;
                total.DescriptorSetBinds += Counters.DescriptorSetBinds;
                total.Builds += Counters.Builds;
                total.Updates += Counters.Updates;
                total.TrianglesBuilt += Counters.TrianglesBuilt;
                total.Compactions += Counters.Compactions;
                total.TextureUploads += Counters.TextureUploads;
                total.TextureUploadBytes += Counters.TextureUploadBytes;
            }
#endif
            void Submit()
            {
                Queue();
                Owner->SubmitPending();
            }
            void FlushAndWait()
            {
                // Packed depth/stencil requires CPU repacking between aspect copies.
                // Waiting here does NOT retire public readback tokens or lists.
                Submit();
                {
                    KANS_PROFILE_SCOPE("Vulkan queue idle wait");
                    Check(vkQueueWaitIdle(Owner->Native.Queue));
                }
                Begin();
            }
            std::shared_ptr<VKBuffer> Staging(size_t bytes, MemoryUsage memory)
            {
                auto value = std::make_shared<VKBuffer>(
                    Owner, BufferDesc {bytes, BufferUsage::CopySource | BufferUsage::CopyDestination, memory});
                Temporary.push_back(value);
                return value;
            }
            void Use(VKBuffer& buffer, Access next)
            {
                if (Planned)
                    return;
                // Keep the producer until the next write. Visibility at one consumer stage
                // does not publish its contents to a different stage or access class.
                const bool write = Writes(next.Mask);
                if (!write && (next.Stage & ~buffer.Visible.Stage) == 0 && (next.Mask & ~buffer.Visible.Mask) == 0)
                {
                    if ((next.Stage & ~buffer.Last.Stage) == 0 && (next.Mask & ~buffer.Last.Mask) == 0)
                        return;
                    if (History)
                        History->Remember(buffer.Last, buffer.Writer, buffer.Visible);
                    buffer.Last.Stage |= next.Stage;
                    buffer.Last.Mask |= next.Mask;
                    return;
                }
                if (History)
                    History->Remember(buffer.Last, buffer.Writer, buffer.Visible);
                auto barrierFrom = [&](Access source) {
                    if (!source.Stage)
                        return;
                    VkBufferMemoryBarrier2 barrier {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
                    barrier.srcStageMask        = source.Stage;
                    barrier.srcAccessMask       = source.Mask;
                    barrier.dstStageMask        = next.Stage;
                    barrier.dstAccessMask       = next.Mask;
                    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    barrier.buffer                                            = buffer.Native;
                    barrier.size                                              = VK_WHOLE_SIZE;
                    BufferBarriers.push_back(barrier);
                };
                // Separate WAR execution and WAW memory dependencies retain every reader
                // without discarding the original producer's availability dependency.
                if (write && !Writes(buffer.Last.Mask))
                    barrierFrom(buffer.Last);
                barrierFrom(buffer.Writer);
                if (write)
                {
                    buffer.Writer = buffer.Last = next;
                    buffer.Visible              = {};
                }
                else
                {
                    if (Writes(buffer.Last.Mask))
                        buffer.Last = {};
                    buffer.Last.Stage |= next.Stage;
                    buffer.Last.Mask |= next.Mask;
                    buffer.Visible.Stage |= next.Stage;
                    buffer.Visible.Mask |= next.Mask;
                }
            }
            void Use(VKTexture& texture, TextureSubresource sub, Access next)
            {
                if (Planned)
                    return;
                const auto index   = texture.Index(sub);
                auto&      last    = texture.Last.at(index);
                auto&      writer  = texture.Writer.at(index);
                auto&      visible = texture.Visible.at(index);
                const bool write = Writes(next.Mask), layout = last.Layout != next.Layout;
                if (!layout && !write && (next.Stage & ~visible.Stage) == 0 && (next.Mask & ~visible.Mask) == 0)
                {
                    if ((next.Stage & ~last.Stage) == 0 && (next.Mask & ~last.Mask) == 0)
                        return;
                    if (History)
                        History->Remember(last, writer, visible);
                    last.Stage |= next.Stage;
                    last.Mask |= next.Mask;
                    return;
                }
                if (History)
                    History->Remember(last, writer, visible);
                VkImageMemoryBarrier2 barrier {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
                barrier.srcStageMask        = writer.Stage | ((write || layout) ? last.Stage : 0);
                barrier.srcAccessMask       = writer.Mask | ((write || layout) ? last.Mask : 0);
                barrier.dstStageMask        = next.Stage;
                barrier.dstAccessMask       = next.Mask;
                barrier.oldLayout           = last.Layout;
                barrier.newLayout           = next.Layout;
                barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.image                                             = texture.Native;
                barrier.subresourceRange = {Info(texture.Desc.PixelFormat).Aspects, sub.Mip, 1, sub.Face, 1};
                if (layout || barrier.srcStageMask)
                    ImageBarriers.push_back(barrier);
                if (write)
                {
                    writer = last = next;
                    visible       = {};
                }
                else
                {
                    if (layout || Writes(last.Mask))
                        last = {0, 0, next.Layout};
                    if (layout)
                    {
                        visible = {};
                        // Layout transitions write memory too. A later reader at another stage must
                        // depend on this transition (e.g. render -> mip BLIT -> COPY readback), not
                        // just on the original colour writer whose scope did not include that reader.
                        writer.Stage |= next.Stage;
                        writer.Mask |= VK_ACCESS_2_MEMORY_WRITE_BIT;
                        writer.Layout = next.Layout;
                    }
                    last.Stage |= next.Stage;
                    last.Mask |= next.Mask;
                    visible.Stage |= next.Stage;
                    visible.Mask |= next.Mask;
                }
            }
            void Copy(VKBuffer& source, size_t from, VKBuffer& destination, size_t to, size_t bytes)
            {
                if (&source == &destination)
                    Use(source,
                        {VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT});
                else
                {
                    Use(source, TransferRead);
                    Use(destination, TransferWrite);
                }
                FlushBarriers();
                VkBufferCopy copy {from, to, bytes};
                if (Native)
                    vkCmdCopyBuffer(Native, source.Native, destination.Native, 1, &copy);
                if (destination.Desc.Memory == MemoryUsage::Readback)
                {
                    Use(destination, HostRead);
                    FlushBarriers();
                    // Host visibility is an export, not the last GPU access.
                    // Preserve the producer for later queue dependencies.
                }
            }
            void ImageCopy(VKBuffer&          buffer,
                           size_t             offset,
                           VKTexture&         texture,
                           TextureSubresource sub,
                           VkImageAspectFlags aspect,
                           bool               upload)
            {
                Use(buffer, upload ? TransferRead : TransferWrite);
                Use(texture, sub, upload ? TransferWrite : TransferRead);
                FlushBarriers();
                VkBufferImageCopy region {};
                region.bufferOffset     = offset;
                region.imageSubresource = {aspect, sub.Mip, sub.Face, 1};
                region.imageExtent      = {
                    Width(texture.Desc, sub.Mip), Height(texture.Desc, sub.Mip), Depth(texture.Desc, sub.Mip)};
                if (upload && Native)
                    vkCmdCopyBufferToImage(
                        Native, buffer.Native, texture.Native, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
                if (!upload)
                {
                    if (Native)
                        vkCmdCopyImageToBuffer(
                            Native, texture.Native, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer.Native, 1, &region);
                    if (buffer.Desc.Memory == MemoryUsage::Readback)
                    {
                        Use(buffer, HostRead);
                        FlushBarriers();
                    }
                }
            }
            void PackedCopy(VKBuffer& buffer, size_t offset, VKTexture& texture, TextureSubresource sub, bool upload)
            {
                const size_t bytes = TextureBytes(texture.Desc, sub), pixels = bytes / 4;
                auto         depth   = Staging(bytes, upload ? MemoryUsage::Upload : MemoryUsage::Readback);
                auto         stencil = Staging(pixels, upload ? MemoryUsage::Upload : MemoryUsage::Readback);
                if (upload)
                {
                    auto packed = Staging(bytes, MemoryUsage::Readback);
                    Copy(buffer, offset, *packed, 0, bytes);
                    FlushAndWait();
                    auto                  raw = packed->Read(0, bytes);
                    std::vector<uint32_t> d(pixels);
                    std::vector<uint8_t>  s(pixels);
                    for (size_t i = 0; i < pixels; ++i)
                    {
                        uint32_t value;
                        std::memcpy(&value, raw.data() + i * 4, 4);
                        d[i] = value >> 8;
                        s[i] = uint8_t(value);
                    }
                    depth->Write(0, d.data(), bytes);
                    stencil->Write(0, s.data(), pixels);
                    ImageCopy(*depth, 0, texture, sub, VK_IMAGE_ASPECT_DEPTH_BIT, true);
                    ImageCopy(*stencil, 0, texture, sub, VK_IMAGE_ASPECT_STENCIL_BIT, true);
                }
                else
                {
                    ImageCopy(*depth, 0, texture, sub, VK_IMAGE_ASPECT_DEPTH_BIT, false);
                    ImageCopy(*stencil, 0, texture, sub, VK_IMAGE_ASPECT_STENCIL_BIT, false);
                    FlushAndWait();
                    auto                  d = depth->Read(0, bytes), s = stencil->Read(0, pixels);
                    std::vector<uint32_t> raw(pixels);
                    for (size_t i = 0; i < pixels; ++i)
                    {
                        uint32_t value;
                        std::memcpy(&value, d.data() + i * 4, 4);
                        raw[i] = (value << 8) | s[i];
                    }
                    auto packed = Staging(bytes, MemoryUsage::Upload);
                    packed->Write(0, raw.data(), bytes);
                    Copy(*packed, 0, buffer, offset, bytes);
                }
            }
        };
        VkAttachmentLoadOp Load(LoadOp op)
        {
            switch (op)
            {
                case LoadOp::Load:
                    return VK_ATTACHMENT_LOAD_OP_LOAD;
                case LoadOp::Clear:
                    return VK_ATTACHMENT_LOAD_OP_CLEAR;
                case LoadOp::Discard:
                    return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            }
            throw std::invalid_argument("Invalid load operation");
        }
        VkAttachmentStoreOp Store(StoreOp op)
        {
            switch (op)
            {
                case StoreOp::Store:
                    return VK_ATTACHMENT_STORE_OP_STORE;
                case StoreOp::Discard:
                    return VK_ATTACHMENT_STORE_OP_DONT_CARE;
            }
            throw std::invalid_argument("Invalid store operation");
        }
        struct ScopeUses
        {
            std::map<VKBuffer*, std::pair<std::shared_ptr<VKBuffer>, Access>> Buffers;
            std::map<VKTexture*, std::shared_ptr<VKTexture>>                  Textures;
            std::map<std::pair<VKTexture*, size_t>, std::pair<std::shared_ptr<VKTexture>, Access>> StorageTextures;
            bool DepthWrites = false, PreserveAttachments = false, HasDraws = false;
            void Buffer(const std::shared_ptr<VKBuffer>& buffer, Access access)
            {
                auto& value = Buffers[buffer.get()];
                value.first = buffer;
                value.second.Stage |= access.Stage;
                value.second.Mask |= access.Mask;
            }
            void Prepare(Execution& execution, const DepthAttachment& depth)
            {
                for (auto& [key, value] : StorageTextures)
                    execution.Use(*value.first,
                                  {uint32_t(key.second % value.first->Desc.MipLevels),
                                   uint32_t(key.second / value.first->Desc.MipLevels)},
                                  value.second);
                for (auto& [key, value] : Buffers)
                    execution.Use(*value.first, value.second);
                for (auto& [key, texture] : Textures)
                    for (uint32_t face = 0;
                         face < (texture->Desc.Dimension == TextureDimension::Cube ? 6u : texture->Desc.ArrayLayers);
                         ++face)
                        for (uint32_t mip = 0; mip < texture->Desc.MipLevels; ++mip)
                        {
                            if (texture.get() == depth.Target.get() && face == depth.Subresource.Face &&
                                mip == depth.Subresource.Mip)
                                continue;
                            execution.Use(
                                *texture,
                                {mip, face},
                                {VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                 VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                                 Info(texture->Desc.PixelFormat).Depth() &&
                                         Has(texture->Desc.Usage, TextureUsage::DepthStencil) ?
                                     VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL :
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
                        }
            }
        };
#ifdef TRACY_ENABLE
        // A packed transfer can split one pass across native command buffers.
        // Use the queue context's query ring to record one timestamp pair for the whole pass.
        struct GpuPassZone
        {
            TracyVkCtx Context;
            uint16_t   BeginQuery, EndQuery = 0;
            int64_t    BeginTime, EndTime   = 0;

            GpuPassZone(TracyVkCtx context, VkCommandBuffer commands) :
                Context(context), BeginQuery(Write(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT)),
                BeginTime(tracy::Profiler::GetTime())
            {}

            void End(VkCommandBuffer commands)
            {
                EndQuery = Write(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
                EndTime  = tracy::Profiler::GetTime();
            }

            void Publish(std::string_view name) const
            {
                constexpr char   function[] = "FrameGraph";
                constexpr size_t nameLimit  = UINT16_MAX - sizeof(__FILE__) - sizeof(function) - 10;
                const auto       source     = tracy::Profiler::AllocSourceLocation(__LINE__,
                                                                                   __FILE__,
                                                                                   sizeof(__FILE__) - 1,
                                                                                   function,
                                                                                   sizeof(function) - 1,
                                                                                   name.data(),
                                                                                   std::min(name.size(), nameLimit));
                const auto       context    = uint8_t(Context->GetId());
                const auto       thread     = tracy::GetThreadHandle();
                auto*            item       = tracy::Profiler::QueueSerial();
                item->hdr.type              = tracy::QueueType::GpuZoneBeginAllocSrcLocSerial;
                item->gpuZoneBegin.cpuTime  = BeginTime;
                item->gpuZoneBegin.srcloc   = source;
                item->gpuZoneBegin.thread   = thread;
                item->gpuZoneBegin.queryId  = BeginQuery;
                item->gpuZoneBegin.context  = context;
                tracy::Profiler::QueueSerialFinish();

                item                     = tracy::Profiler::QueueSerial();
                item->hdr.type           = tracy::QueueType::GpuZoneEndSerial;
                item->gpuZoneEnd.cpuTime = EndTime;
                item->gpuZoneEnd.thread  = thread;
                item->gpuZoneEnd.queryId = EndQuery;
                item->gpuZoneEnd.context = context;
                tracy::Profiler::QueueSerialFinish();
            }

        private:
            uint16_t Write(VkCommandBuffer commands, VkPipelineStageFlagBits stage)
            {
                const auto query = uint16_t(Context->NextQueryId());
                vkCmdWriteTimestamp(commands, stage, Context->GetQueryPool(), query);
                return query;
            }
        };
#endif
        struct Commands final : CommandList
        {
            std::shared_ptr<State>                       Owner;
            const unsigned                               RecordingLane;
            const std::thread::id                        RecordingThread = std::this_thread::get_id();
            bool                                         Sealed = false, Rendering = false;
            CommandStatistics                            Statistics;
            std::optional<CommandStatistics>             GetStatistics() const override { return Statistics; }
#ifndef KS_DIST
            DrawCategory Category = DrawCategory::Auxiliary;
            void         SetDrawCategory(DrawCategory category) override
            {
                Mutable();
                Category = category;
            }
            void         CountCategory(uint64_t instances, uint64_t triangles, bool indirect)
            {
                if (Owner->Native.ProfileFrames)
                {
                    auto& stats = Statistics.Categories[size_t(Category)];
                    ++stats.DrawCalls;
                    stats.Instances += instances;
                    stats.Triangles += triangles;
                    stats.IndirectDraws += indirect;
                }
            }
#endif
            void                                         CountDraw(uint32_t count, uint32_t instances)
            {
                ++Statistics.DrawCalls;
                auto primitive = BoundPipeline->Desc.Primitive;
                uint64_t triangles = 0;
                if (primitive == Topology::TriangleList)
                    triangles = uint64_t(count / 3) * instances;
                if (primitive == Topology::TriangleStrip && count > 2)
                    triangles = uint64_t(count - 2) * instances;
                Statistics.Triangles += triangles;
                KANS_FRAME_STAT(CountCategory(instances, triangles, false);)
            }
            uint32_t                                     RenderingWidth = 0, RenderingHeight = 0;
            struct DirectDraw
            {
                uint32_t Elements, Instances, First, FirstInstance;
                int32_t  BaseVertex;
                bool     Indexed;
            };
            struct GraphicsState
            {
                const VKPipeline* Pipeline = nullptr;
                struct Set
                {
                    const VKGroup* Group  = nullptr;
                    size_t         Offset = 0, Count = 0;
                };
                std::array<Set, 4>               Sets {};
                std::array<NativeVertexView, 16> Vertices {};
                NativeIndexView                  Index;
                std::array<uint8_t, 128>         Push;
            };
            using NativeCommand = std::function<void(Execution&)>;
            struct BarrierCommand
            {
                NativeCommand Replay;
            };
            using RecordedCommand = std::variant<NativeCommand, BarrierCommand, DirectDraw, size_t>;
            bool                               RequiresSynchronousTransfer = false;
            std::vector<std::function<void()>> DeferredBufferWrites;
            void                               PublishBufferWrites()
            {
                for (const auto& write : DeferredBufferWrites)
                    write();
                DeferredBufferWrites.clear();
            }
            void RecordBarrierCommand(NativeCommand replay)
            {
                Recorded.emplace_back(BarrierCommand {std::move(replay)});
            }
            void PlanBarriers(Execution& execution) const
            {
                for (const auto& command : Recorded)
                    if (const auto* barrier = std::get_if<BarrierCommand>(&command))
                        barrier->Replay(execution);
                execution.FlushBarriers();
                execution.Planning->Flushes = execution.FlushIndex;
            }
            std::vector<RecordedCommand> Recorded;
            std::vector<GraphicsState>   GraphicsStates;
            std::vector<uint32_t>        DynamicOffsets;
            bool                         GraphicsDirty = true, GraphicsUsesValid = false, GraphicsUsesIndex = false;
            std::vector<std::shared_ptr<VKBuffer>>       Readbacks;
            std::vector<std::shared_ptr<VKQueries>>      QueryWrites;
            std::vector<Handle<Resource>>                Temporary;
            std::vector<Handle<Resource>>                RetainedBindings;
            std::vector<std::shared_ptr<void>>           RetainedOwners;
            std::map<uint32_t, std::vector<uint32_t>>    GroupOffsets;
            std::shared_ptr<VKPipeline>                  BoundPipeline;
            std::shared_ptr<VKComputePipeline>           BoundCompute;
            std::shared_ptr<VKRayPipeline>               BoundRay;
            std::shared_ptr<VKBuffer>                    BoundIndex;
            IndexType                                    IndexFormat = IndexType::Uint32;
            size_t                                       IndexOffset = 0;
            std::map<uint32_t, std::shared_ptr<VKGroup>> Groups;
            std::map<uint32_t, VertexBufferView>         Vertices;
            std::array<uint8_t, 128>                     PushData {};
            RenderingDesc                                RenderingInfo;
            std::shared_ptr<ScopeUses>                   Uses;
            bool                                         StorageWritten = false;
            Viewport                                     CurrentViewport;
            Scissor                                      CurrentScissor;
            explicit Commands(std::shared_ptr<State> owner) :
                Owner(std::move(owner)), RecordingLane(Owner->RecordingLane())
            {}
            ~Commands() { Retire(); }
            void Retire()
            {
                for (const auto& b : Readbacks)
                    --b->PendingWrites;
                Readbacks.clear();
                for (auto& query : QueryWrites)
                    --query->PendingWrites;
                QueryWrites.clear();
                Recorded.clear();
                GraphicsStates.clear();
                DynamicOffsets.clear();
                Temporary.clear();
                BoundPipeline.reset();
                BoundCompute.reset();
                BoundRay.reset();
                BoundIndex.reset();
                Groups.clear();
                Vertices.clear();
                Uses.reset();
                RenderingInfo = {};
                RetainedBindings.clear();
                RetainedOwners.clear();
                GroupOffsets.clear();
            }
            void Mutable()
            {
                // After the worker batch joins, the owner can append timestamps and replay.
                if (Owner->RecordingLane() != 0)
                    Require(RecordingLane == s_RecordingLane && RecordingThread == std::this_thread::get_id(),
                            "Command list requires its recording worker");
                Require(!Sealed, "Command list is sealed");
            }
            void Outside()
            {
                Mutable();
                Require(!Rendering, "Transfer requires no rendering scope");
            }
            void CheckReadback(const VKBuffer& buffer) const
            {
                if (buffer.Desc.Memory == MemoryUsage::Readback)
                    Owner->CheckThread();
            }
            void Mark(const std::shared_ptr<VKBuffer>& b)
            {
                if (b->Desc.Memory == MemoryUsage::Readback)
                {
                    Owner->CheckThread();
                    Readbacks.push_back(b);
                    ++b->PendingWrites;
                }
            }
            void BeginRendering(const RenderingDesc& desc) override
            {
                Outside();
                Require(!desc.Colors.empty() || desc.Depth.Target, "Rendering requires an attachment");
                Require(desc.Colors.size() <= Owner->Native.Properties.limits.maxColorAttachments,
                        "Too many color attachments");
                uint32_t                                   width = 0, height = 0, samples = 0;
                std::vector<std::pair<VKTexture*, size_t>> seen;
                auto validate = [&](const Handle<Texture>& target, TextureSubresource sub, bool depth) {
                    auto t = Cast<VKTexture>(target, Owner);
                    TextureBytes(t->Desc, sub);
                    Require(t->Desc.Dimension != TextureDimension::Texture3D &&
                                Info(t->Desc.PixelFormat).Depth() == depth &&
                                Has(t->Desc.Usage, depth ? TextureUsage::DepthStencil : TextureUsage::RenderTarget),
                            "Invalid attachment usage or format");
                    if (!width)
                    {
                        width  = Width(t->Desc, sub.Mip);
                        height = Height(t->Desc, sub.Mip);
                        samples = t->Desc.Samples;
                    }
                    Require(width == Width(t->Desc, sub.Mip) && height == Height(t->Desc, sub.Mip),
                            "Attachment extents differ");
                    Require(samples == t->Desc.Samples, "Attachment sample counts differ");
                    auto key = std::make_pair(t.get(), t->Index(sub));
                    Require(std::find(seen.begin(), seen.end(), key) == seen.end(), "Duplicate rendering attachment");
                    seen.push_back(key);
                };
                auto validateResolve = [&](const Handle<Texture>& source,
                                           const Handle<Texture>& target,
                                           TextureSubresource     sub,
                                           bool                   depth) {
                    if (!target)
                        return;
                    auto t = Cast<VKTexture>(target, Owner);
                    Require(samples > 1 && t->Desc.Samples == 1 && t->Desc.PixelFormat == source->GetDesc().PixelFormat,
                            "Invalid resolve sample count or format");
                    const auto saved = samples;
                    samples          = 1;
                    validate(target, sub, depth);
                    samples = saved;
                };
                for (const auto& color : desc.Colors)
                {
                    validate(color.Target, color.Subresource, false);
                    validateResolve(color.Target, color.ResolveTarget, color.ResolveSubresource, false);
                    Load(color.Load);
                    Store(color.Store);
                }
                if (desc.Depth.Target)
                {
                    validate(desc.Depth.Target, desc.Depth.Subresource, true);
                    validateResolve(desc.Depth.Target, desc.Depth.ResolveTarget, desc.Depth.ResolveSubresource, true);
                    Load(desc.Depth.Load);
                    Store(desc.Depth.Store);
                    Require(desc.Depth.ClearDepth >= 0 && desc.Depth.ClearDepth <= 1, "Invalid depth clear");
                }
                Uses           = std::make_shared<ScopeUses>();
                RenderingInfo  = desc;
                StorageWritten = false;
                GraphicsUsesValid = false;
                GraphicsDirty     = true;
                RecordBarrierCommand([state = Owner, desc, width, height, uses = Uses](Execution& e) {
                    if (!e.Planned)
                        uses->Prepare(e, desc.Depth);
                    std::vector<VkRenderingAttachmentInfo> colors;
                    for (const auto& a : desc.Colors)
                    {
                        auto t = Cast<VKTexture>(a.Target, state);
                        Require(!uses->Textures.count(t.get()), "Sampling a color attachment is unsupported");
                        e.Use(*t,
                              a.Subresource,
                              {VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                               VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL});
                        VkRenderingAttachmentInfo attachment {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                        attachment.imageView   = t->Views[t->Index(a.Subresource)];
                        attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                        attachment.loadOp      = Load(a.Load);
                        attachment.storeOp = uses->PreserveAttachments ? VK_ATTACHMENT_STORE_OP_STORE : Store(a.Store);
                        if (t->Desc.PixelFormat == Format::R32Uint)
                            attachment.clearValue.color.uint32[0] = a.ClearUint;
                        else
                            std::copy(a.ClearColor.begin(), a.ClearColor.end(), attachment.clearValue.color.float32);
                        if (a.ResolveTarget)
                        {
                            auto r = Cast<VKTexture>(a.ResolveTarget, state);
                            e.Use(*r,
                                  a.ResolveSubresource,
                                  {VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                   VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                                   VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL});
                            attachment.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
                            // Integer formats resolve sample zero, as required by Vulkan.
                            if (t->Desc.PixelFormat == Format::R32Uint)
                                attachment.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
                            attachment.resolveImageView   = r->Views[r->Index(a.ResolveSubresource)];
                            attachment.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                        }
                        colors.push_back(attachment);
                    }
                    VkRenderingAttachmentInfo depth {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                    bool                      stencil = false;
                    if (desc.Depth.Target)
                    {
                        const auto& a = desc.Depth;
                        auto        t = Cast<VKTexture>(a.Target, state);
                        const bool  sampled = uses->Textures.count(t.get()) != 0;
                        Require(!sampled || (!uses->DepthWrites && a.Load == LoadOp::Load),
                                "Sampled depth attachment must be loaded and read-only");
                        const auto layout = sampled ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL :
                                                      VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                        Access     access {VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                                               VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                                           VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                               VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                                           layout};
                        if (sampled)
                        {
                            access.Stage |=
                                VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
                            access.Mask |= VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
                        }
                        if (a.ResolveTarget)
                        {
                            access.Stage |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
                            access.Mask |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
                        }
                        e.Use(*t, a.Subresource, access);
                        depth.imageView               = t->Views[t->Index(a.Subresource)];
                        depth.imageLayout             = layout;
                        depth.loadOp                  = Load(a.Load);
                        depth.storeOp = uses->PreserveAttachments ? VK_ATTACHMENT_STORE_OP_STORE : Store(a.Store);
                        depth.clearValue.depthStencil = {a.ClearDepth, a.ClearStencil};
                        stencil                       = Info(t->Desc.PixelFormat).Stencil();
                        if (a.ResolveTarget)
                        {
                            auto r = Cast<VKTexture>(a.ResolveTarget, state);
                            // Depth/stencil resolves execute in COLOR_ATTACHMENT_OUTPUT, too.
                            e.Use(*r,
                                  a.ResolveSubresource,
                                  {VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                   VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                                   VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL});
                            depth.resolveMode        = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
                            depth.resolveImageView   = r->Views[r->Index(a.ResolveSubresource)];
                            depth.resolveImageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                        }
                    }
                    VkRenderingInfo rendering {VK_STRUCTURE_TYPE_RENDERING_INFO};
                    rendering.renderArea.extent    = {width, height};
                    rendering.layerCount           = 1;
                    rendering.colorAttachmentCount = uint32_t(colors.size());
                    rendering.pColorAttachments    = colors.data();
                    rendering.pDepthAttachment     = desc.Depth.Target ? &depth : nullptr;
                    rendering.pStencilAttachment   = stencil ? &depth : nullptr;
                    e.FlushBarriers();
                    if (!e.Native)
                        return;
                    vkCmdBeginRendering(e.Native, &rendering);
                    VkViewport viewport {0, 0, float(width), float(height), 0, 1};
                    VkRect2D   scissor {{0, 0}, {width, height}};
                    vkCmdSetViewport(e.Native, 0, 1, &viewport);
                    vkCmdSetScissor(e.Native, 0, 1, &scissor);
                });
                CurrentViewport = {0, 0, float(width), float(height), 0, 1};
                CurrentScissor  = {0, 0, width, height};
                RenderingWidth  = width;
                RenderingHeight = height;
                Rendering       = true;
            }
            void EndRendering() override
            {
                Mutable();
                Require(Rendering, "No active rendering scope");
                KANS_FRAME_STAT(if (Category == DrawCategory::Shadow) ++Statistics.ShadowRenderingEnds;)
                Recorded.push_back([](Execution& e) { vkCmdEndRendering(e.Native); });
                Rendering = false;
            }
            void SetViewport(const Viewport& v) override
            {
                Mutable();
                Require(Rendering && v.Width > 0 && v.Height > 0 && v.MinDepth >= 0 && v.MaxDepth <= 1 &&
                            v.MinDepth <= v.MaxDepth,
                        "Invalid viewport");
                CurrentViewport = v;
                Recorded.push_back([v](Execution& e) {
                    VkViewport native {v.X, v.Y, v.Width, v.Height, v.MinDepth, v.MaxDepth};
                    vkCmdSetViewport(e.Native, 0, 1, &native);
                });
            }
            void SetScissor(const Scissor& s) override
            {
                Mutable();
                Require(Rendering, "Scissor requires a rendering scope");
                // Neutral scissors may extend beyond the framebuffer. Intersect
                // with the attachment bounds before forming a native rectangle,
                // whose offsets must be nonnegative and sums fit signed 32 bits.
                const int64_t  x      = std::clamp<int64_t>(s.X, 0, RenderingWidth);
                const int64_t  y      = std::clamp<int64_t>(s.Y, 0, RenderingHeight);
                const int64_t  right  = std::clamp<int64_t>(int64_t(s.X) + s.Width, x, RenderingWidth);
                const int64_t  bottom = std::clamp<int64_t>(int64_t(s.Y) + s.Height, y, RenderingHeight);
                const VkRect2D native {{int32_t(x), int32_t(y)}, {uint32_t(right - x), uint32_t(bottom - y)}};
                CurrentScissor = s;
                Recorded.push_back([native](Execution& e) { vkCmdSetScissor(e.Native, 0, 1, &native); });
            }
            void Inside()
            {
                Mutable();
                Require(Rendering, "Draw state requires a rendering scope");
            }
            void BindPipeline(const Handle<Pipeline>& pipeline) override
            {
                Inside();
                if (BoundPipeline && BoundPipeline == pipeline)
                    return;
                BoundPipeline = Cast<VKPipeline>(pipeline, Owner);
                BoundCompute.reset();
                BoundRay.reset();
                GraphicsDirty     = true;
                GraphicsUsesValid = false;
                RetainedBindings.push_back(pipeline);
            }
            void BindGroup(const Handle<RenderHardware::BindGroup>& group) override
            {
                Mutable();
                auto       g    = Cast<VKGroup>(group, Owner);
                const auto slot = g->Desc.Layout->GetDesc().Group;
                SetGroup(slot, g);
                if (GroupOffsets.erase(slot))
                    GraphicsDirty = true;
            }
            void SetGroup(uint32_t slot, const std::shared_ptr<VKGroup>& group)
            {
                auto& bound = Groups[slot];
                if (bound == group)
                    return;
                bound             = group;
                GraphicsDirty     = true;
                GraphicsUsesValid = false;
                RetainedBindings.push_back(group);
            }
            void Retain(const std::shared_ptr<void>& owner) override
            {
                Mutable();
                Require(bool(owner), "Null submission owner");
                if (RetainedOwners.empty() || RetainedOwners.back() != owner)
                    RetainedOwners.push_back(owner);
            }
            void UseBindlessTexture(const Handle<Texture>& image) override
            {
                Mutable();
                if (!Rendering && (BoundCompute || BoundRay))
                {
                    ComputeTextures.push_back(Cast<VKTexture>(image, Owner));
                    return;
                }
                Require(Rendering, "Bindless texture use requires rendering or a compute pipeline");
                for (const auto& color : RenderingInfo.Colors)
                    Require(image != color.Target, "Sampling a color attachment is unsupported");
                auto texture = Cast<VKTexture>(image, Owner);
                Uses->Textures.try_emplace(texture.get(), std::move(texture));
            }
            void
            BindGroup(const Handle<RenderHardware::BindGroup>& group, const uint32_t* offsets, size_t count) override
            {
                Mutable();
                auto g = Cast<VKGroup>(group, Owner);
                Require(count == g->DynamicOffsets.size() && (!count || offsets), "Dynamic offset count mismatch");
                if (!count)
                {
                    BindGroup(group);
                    return;
                }
                const auto slot     = g->Desc.Layout->GetDesc().Group;
                const auto previous = GroupOffsets.find(slot);
                if (const auto bound = Groups.find(slot);
                    bound != Groups.end() && bound->second == g && previous != GroupOffsets.end() &&
                    previous->second.size() == count &&
                    std::equal(previous->second.begin(), previous->second.end(), offsets))
                    return;
                size_t index = 0;
                for (size_t i = 0; i < g->Desc.Entries.size(); ++i)
                {
                    const auto& entry = g->Desc.Entries[i];
                    if (!entry.BufferResource || g->Desc.Layout->GetDesc().Group != 0)
                        continue;
                    const auto type      = g->Desc.Layout->GetDesc().Entries[i].Type;
                    const auto alignment = type == BindingType::UniformBuffer ?
                                               Owner->Native.Properties.limits.minUniformBufferOffsetAlignment :
                                               Owner->Native.Properties.limits.minStorageBufferOffsetAlignment;
                    Require(offsets[index] % alignment == 0, "Misaligned dynamic offset");
                    const size_t bytes =
                        entry.Bytes ? entry.Bytes : entry.BufferResource->GetDesc().Bytes - entry.Offset;
                    Range(entry.BufferResource->GetDesc().Bytes,
                          entry.Offset - g->DynamicOffsets[index] + size_t(offsets[index]),
                          bytes);
                    ++index;
                }
                SetGroup(slot, g);
                auto& dynamic = GroupOffsets[slot];
                dynamic.assign(offsets, offsets + count);
                GraphicsDirty = true;
            }
            void PushConstants(uint32_t offset, const void* data, uint32_t bytes) override
            {
                Mutable();
                Require((BoundPipeline || BoundCompute || BoundRay) && data && offset % 4 == 0 && bytes % 4 == 0,
                        "Invalid push constant write");
                Range(BoundRay ? BoundRay->Desc.PushConstantBytes : BoundCompute ? BoundCompute->Desc.PushConstantBytes : BoundPipeline->Desc.PushConstantBytes,
                      offset,
                      bytes);
                if (std::memcmp(PushData.data() + offset, data, bytes) != 0)
                {
                    std::memcpy(PushData.data() + offset, data, bytes);
                    GraphicsDirty = true;
                }
            }
            void BindVertexBuffers(const VertexBufferView* buffers, size_t count) override
            {
                Inside();
                for (size_t i = 0; i < count; ++i)
                {
                    const auto& view     = buffers[i];
                    auto        existing = Vertices.find(view.Slot);
                    if (existing != Vertices.end() && existing->second.Resource == view.Resource &&
                        existing->second.Offset == view.Offset)
                        continue;
                    auto b = Cast<VKBuffer>(view.Resource, Owner);
                    Require(Has(b->Desc.Usage, BufferUsage::Vertex) && view.Offset < b->Desc.Bytes && view.Slot < 16,
                            "Invalid vertex buffer view");
                    if (existing == Vertices.end() || existing->second.Resource != view.Resource)
                        RetainedBindings.push_back(b);
                    Vertices[view.Slot] = view;
                    GraphicsDirty       = true;
                    GraphicsUsesValid   = false;
                }
            }
            void BindIndexBuffer(const Handle<Buffer>& buffer, IndexType type, size_t offset) override
            {
                Inside();
                if (BoundIndex && BoundIndex == buffer && IndexFormat == type && IndexOffset == offset)
                    return;
                auto b = Cast<VKBuffer>(buffer, Owner);
                Require(Has(b->Desc.Usage, BufferUsage::Index) && offset < b->Desc.Bytes &&
                            offset % (type == IndexType::Uint16 ? 2 : 4) == 0,
                        "Invalid index buffer view");
                if (BoundIndex != b)
                    RetainedBindings.push_back(b);
                BoundIndex        = std::move(b);
                IndexFormat = type;
                IndexOffset = offset;
                GraphicsDirty     = true;
                GraphicsUsesValid = false;
            }
            void ValidateDrawUses(bool indexed)
            {
                Inside();
                Require(bool(BoundPipeline), "Draw requires pipeline");
                if (GraphicsUsesValid && !StorageWritten && (!indexed || GraphicsUsesIndex))
                    return;
                const auto& d = BoundPipeline->Desc;
                Require(d.Samples ==
                            (RenderingInfo.Colors.empty() ? RenderingInfo.Depth.Target : RenderingInfo.Colors[0].Target)
                                ->GetDesc()
                                .Samples,
                        "Pipeline sample count mismatch");
                Require(d.ColorFormats.size() == RenderingInfo.Colors.size(), "Pipeline target count mismatch");
                for (size_t i = 0; i < d.ColorFormats.size(); ++i)
                    Require(d.ColorFormats[i] == RenderingInfo.Colors[i].Target->GetDesc().PixelFormat,
                            "Pipeline target format mismatch");
                Require(d.HasDepthStencil == bool(RenderingInfo.Depth.Target), "Pipeline depth target mismatch");
                if (d.HasDepthStencil)
                    Require(d.DepthStencilFormat == RenderingInfo.Depth.Target->GetDesc().PixelFormat,
                            "Pipeline depth format mismatch");
                for (const auto& layout : d.GroupLayouts)
                {
                    const auto& expected = layout->GetDesc();
                    Require(Groups.count(expected.Group), "Missing bind group");
                    const auto& actual = Groups.at(expected.Group)->Desc.Layout->GetDesc();
                    for (size_t i = 0; i < expected.Entries.size() || i < actual.Entries.size(); ++i)
                    {
                        const auto* wanted = i < expected.Entries.size() ? &expected.Entries[i] : nullptr;
                        const auto* bound  = i < actual.Entries.size() ? &actual.Entries[i] : nullptr;
                        if (wanted && bound && wanted->Slot == bound->Slot && wanted->Type == bound->Type &&
                            wanted->PartiallyBound == bound->PartiallyBound && wanted->BindlessCount == bound->BindlessCount)
                            continue;
                        const auto describe = [](const auto* entry) -> std::string {
                            if (!entry)
                                return "missing";
                            static constexpr const char* names[] = {
                                "UniformBuffer", "SampledTexture", "Sampler", "CombinedTextureSampler",
                                "StorageBuffer", "ReadOnlyStorageBuffer", "StorageTexture", "AccelerationStructure"};
                            return "slot " + std::to_string(entry->Slot) + " " + names[size_t(entry->Type)] +
                                   " count=" + std::to_string(entry->BindlessCount) +
                                   " partial=" + std::to_string(entry->PartiallyBound);
                        };
                        throw std::invalid_argument("Bind group layout mismatch in " +
                            (d.DebugName.empty() ? d.Program->DebugName : d.DebugName) +
                            " group " + std::to_string(expected.Group) + " expected " + describe(wanted) +
                            ", actual " + describe(bound));
                    }
                }
                auto       shader        = Cast<VKShader>(d.Program, Owner);
                const auto stencilWrites = [](const StencilFaceState& face) {
                    return face.WriteMask && (face.Fail != StencilOp::Keep || face.DepthFail != StencilOp::Keep ||
                                              face.Pass != StencilOp::Keep);
                };
                const bool writesDepth  = d.DepthStencil.DepthWrite ||
                                          (d.DepthStencil.StencilTest &&
                                           (stencilWrites(d.DepthStencil.Front) || stencilWrites(d.DepthStencil.Back)));
                bool       sampledDepth = false;
                for (auto binding : shader->Bindings)
                    if (!binding.Bindless && (binding.Type == BindingType::SampledTexture ||
                                              binding.Type == BindingType::CombinedTextureSampler))
                    {
                        const auto& group = Groups.at(binding.Group);
                        const auto  entry = std::find_if(group->Desc.Entries.begin(),
                                                         group->Desc.Entries.end(),
                                                         [&](const auto& e) { return e.Slot == binding.Slot; });
                        Require(entry != group->Desc.Entries.end(), "Missing shader binding");
                        for (const auto& color : RenderingInfo.Colors)
                            Require(entry->TextureResource != color.Target,
                                    "Sampling a color attachment is unsupported");
                        sampledDepth |= entry->TextureResource == RenderingInfo.Depth.Target;
                    }
                Require(!sampledDepth || !writesDepth, "Attached sampled depth must be read-only");
                const bool changeDepthLayout =
                    RenderingInfo.Depth.Target &&
                    ((sampledDepth && (Uses->DepthWrites || RenderingInfo.Depth.Load != LoadOp::Load)) ||
                     (writesDepth && Uses->Textures.count(Cast<VKTexture>(RenderingInfo.Depth.Target, Owner).get())));
                const bool shaderWrites =
                    std::any_of(shader->Bindings.begin(), shader->Bindings.end(), [](const auto& b) {
                        return b.Type == BindingType::StorageBuffer || b.Type == BindingType::StorageTexture;
                    });
                if (StorageWritten || changeDepthLayout || (shaderWrites && Uses->HasDraws))
                {
                    // Dynamic rendering does not permit buffer barriers inside the
                    // scope. Preserve attachments and begin a new native segment.
                    auto info = RenderingInfo;
                    for (auto& a : info.Colors)
                        a.Load = LoadOp::Load;
                    if (info.Depth.Target)
                        info.Depth.Load = LoadOp::Load;
                    Uses->PreserveAttachments = true;
                    auto width = RenderingWidth, height = RenderingHeight;
                    auto viewport = CurrentViewport;
                    auto scissor  = CurrentScissor;
                    KANS_FRAME_STAT(if (Category == DrawCategory::Shadow) ++Statistics.ShadowRenderingEnds;)
                    Recorded.push_back([](Execution& e) { vkCmdEndRendering(e.Native); });
                    Rendering = false;
                    BeginRendering(info);
                    RenderingWidth  = width;
                    RenderingHeight = height;
                    // Viewport/scissor are restored below from the recorded values.
                    SetViewport(viewport);
                    SetScissor(scissor);
                }
                Uses->DepthWrites |= writesDepth;
                Uses->HasDraws = true;
                for (auto binding : shader->Bindings)
                {
                    const auto& group = Groups.at(binding.Group);
                    if (binding.Bindless)
                        continue; // The renderer declares the elements used by this draw.
                    auto        entry = std::find_if(group->Desc.Entries.begin(),
                                                     group->Desc.Entries.end(),
                                                     [&](const auto& e) { return e.Slot == binding.Slot; });
                    Require(entry != group->Desc.Entries.end(), "Missing shader binding");
                    if (entry->BufferResource)
                    {
                        auto b = Cast<VKBuffer>(entry->BufferResource, Owner);
                        Require((entry->Bytes ? entry->Bytes : b->Desc.Bytes - entry->Offset) >= binding.Bytes,
                                "Binding range is smaller than the shader block");
                        Access access {VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                       binding.Type == BindingType::StorageBuffer ?
                                           VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT :
                                       binding.Type == BindingType::ReadOnlyStorageBuffer ?
                                           VK_ACCESS_2_SHADER_STORAGE_READ_BIT :
                                           VK_ACCESS_2_UNIFORM_READ_BIT};
                        Uses->Buffer(b, access);
                        StorageWritten |= binding.Type == BindingType::StorageBuffer;
                    }
                    if (entry->TextureResource)
                    {
                        auto texture = Cast<VKTexture>(entry->TextureResource, Owner);
                        Require(entry->Subresource || texture->Desc.Dimension == TextureDimension::Texture2DArray || texture->Desc.Dimension == TextureDimension::CubeArray || texture->Desc.ArrayLayers == 1,
                                "Array textures require a single-layer sampled view");
                        Require((entry->As2DArray ? TextureDimension::Texture2DArray : entry->Subresource && texture->Desc.Dimension != TextureDimension::Texture3D ?
                                     TextureDimension::Texture2D :
                                     texture->Desc.Dimension) == binding.Dimension ||
                                ((entry->AsCubeArray || !Owner->Native.CubeArrays) && binding.Dimension == TextureDimension::CubeArray &&
                                 texture->Desc.Dimension == TextureDimension::Cube),
                                "Texture dimension disagrees with shader binding");
                        Require(binding.Multisampled == (texture->Desc.Samples > 1),
                                "Shader image sample count mismatch");
                        Require(binding.Unsigned == (entry->Aspect == TextureAspect::Stencil ||
                                                     texture->Desc.PixelFormat == Format::R32Uint),
                                "Sampled image scalar type disagrees with texture aspect/format");
                        if (binding.Type == BindingType::CombinedTextureSampler)
                        {
                            auto sampler = Cast<VKSampler>(entry->SamplerResource, Owner);
                            Require(sampler->Comparison == binding.Comparison,
                                    "Sampler comparison disagrees with shader binding");
                            Require(!binding.Comparison || Info(texture->Desc.PixelFormat).Depth(),
                                    "Comparison sampling requires a depth texture");
                        }
                        if (binding.Type == BindingType::StorageTexture)
                        {
                            ValidateStorageFormat(binding, *texture);
                            const auto sub = entry->Subresource.value_or(TextureSubresource {});
                            const auto layers = binding.Dimension == TextureDimension::Texture2DArray ?
                                                    texture->Desc.ArrayLayers : 1u;
                            for (uint32_t layer = 0; layer < layers; ++layer)
                            {
                                auto index = texture->Index({sub.Mip, sub.Face + layer});
                                auto& value = Uses->StorageTextures[{texture.get(), index}];
                                value.first = texture;
                                value.second = {VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
                                                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                                VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                                                VK_IMAGE_LAYOUT_GENERAL};
                            }
                            StorageWritten = true;
                        }
                        else
                            Uses->Textures[texture.get()] = texture;
                    }
                }
                for (const auto& [key, value] : Uses->StorageTextures)
                {
                    Require(!Uses->Textures.count(key.first), "Cannot bind image as sampled and storage within a draw");
                    for (const auto& color : RenderingInfo.Colors)
                        Require(value.first != color.Target, "Storage access to a colour attachment is unsupported");
                }
                for (auto b : d.VertexBindings)
                {
                    Require(Vertices.count(b.Slot), "Missing vertex buffer");
                    Uses->Buffer(
                        Cast<VKBuffer>(Vertices.at(b.Slot).Resource, Owner),
                        {VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT, VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT});
                }
                if (indexed)
                {
                    Require(bool(BoundIndex), "Indexed draw requires index buffer");
                    Uses->Buffer(BoundIndex, {VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT, VK_ACCESS_2_INDEX_READ_BIT});
                }
                GraphicsUsesValid = true;
                GraphicsUsesIndex = indexed;
            }
            void PrepareDraw(bool indexed)
            {
                ValidateDrawUses(indexed);
                if (!GraphicsDirty)
                    return;
                const auto& desc  = BoundPipeline->Desc;
                auto&       state = GraphicsStates.emplace_back();
                state.Pipeline    = BoundPipeline.get();
                for (const auto& layout : desc.GroupLayouts)
                {
                    const auto  slot     = layout->GetDesc().Group;
                    const auto& group    = Groups.at(slot);
                    const auto  override = GroupOffsets.find(slot);
                    const auto& offsets  = override == GroupOffsets.end() ? group->DynamicOffsets : override->second;
                    state.Sets[slot]     = {group.get(), DynamicOffsets.size(), offsets.size()};
                    DynamicOffsets.insert(DynamicOffsets.end(), offsets.begin(), offsets.end());
                }
                std::copy_n(PushData.begin(), desc.PushConstantBytes, state.Push.begin());
                for (const auto& binding : desc.VertexBindings)
                {
                    const auto& view             = Vertices.at(binding.Slot);
                    state.Vertices[binding.Slot] = {static_cast<const VKBuffer*>(view.Resource.get())->Native,
                                                    view.Offset};
                }
                if (BoundIndex)
                    state.Index = {BoundIndex->Native,
                                   IndexOffset,
                                   IndexFormat == IndexType::Uint16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32};
                GraphicsDirty = false;
                Recorded.emplace_back(GraphicsStates.size() - 1);
            }
            void ReplayGraphicsState(Execution& e, const GraphicsState& state) const
            {
                const auto* pipeline       = state.Pipeline;
                const auto& desc           = pipeline->Desc;
                const auto* previous       = e.GraphicsPipeline;
                const bool  pushCompatible = previous && previous->Desc.PushConstantBytes == desc.PushConstantBytes;
                if (previous != pipeline)
                {
                    vkCmdBindPipeline(e.Native, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->Native);
                    if (pipeline->DynamicDepth)
                    {
                        vkCmdSetDepthBias(e.Native, desc.Rasterizer.DepthBiasConstant, 0, desc.Rasterizer.DepthBiasSlope);
                        if (desc.DepthStencil.StencilTest)
                        {
                            vkCmdSetStencilReference(e.Native, VK_STENCIL_FACE_FRONT_BIT, desc.DepthStencil.Front.Reference);
                            vkCmdSetStencilReference(e.Native, VK_STENCIL_FACE_BACK_BIT, desc.DepthStencil.Back.Reference);
                        }
                    }
                    KANS_FRAME_STAT(if (e.Owner->Native.ProfileFrames)++ e.Counters.PipelineBinds;)
                    // Conservatively invalidate all sets when the layout changes.
                    if (!pushCompatible || previous->Desc.GroupLayouts != desc.GroupLayouts)
                        e.GraphicsSets = {};
                    e.GraphicsPipeline = pipeline;
                }
                for (const auto& layout : desc.GroupLayouts)
                {
                    const auto  slot    = layout->GetDesc().Group;
                    const auto& set     = state.Sets[slot];
                    const auto  offsets = set.Count ? DynamicOffsets.data() + set.Offset : nullptr;
                    auto&       bound   = e.GraphicsSets[slot];
                    if (bound.Group == set.Group && bound.Count == set.Count &&
                        (!set.Count || std::equal(offsets, offsets + set.Count, bound.Offsets)))
                        continue;
                    const auto native = set.Group->Set->Native;
                    vkCmdBindDescriptorSets(e.Native,
                                            VK_PIPELINE_BIND_POINT_GRAPHICS,
                                            pipeline->Layout,
                                            slot,
                                            1,
                                            &native,
                                            uint32_t(set.Count),
                                            offsets);
                    bound = {set.Group, offsets, set.Count};
                    KANS_FRAME_STAT(if (e.Owner->Native.ProfileFrames)++ e.Counters.DescriptorSetBinds;)
                }
                const auto bytes = desc.PushConstantBytes;
                if (bytes && (!pushCompatible || std::memcmp(e.GraphicsPush.data(), state.Push.data(), bytes) != 0))
                {
                    vkCmdPushConstants(
                        e.Native, pipeline->Layout, VK_SHADER_STAGE_ALL_GRAPHICS, 0, bytes, state.Push.data());
                    std::copy_n(state.Push.begin(), bytes, e.GraphicsPush.begin());
                }
                for (const auto& binding : desc.VertexBindings)
                {
                    const auto  slot = binding.Slot;
                    const auto& view = state.Vertices[slot];
                    if (e.GraphicsVertices[slot] != view)
                    {
                        vkCmdBindVertexBuffers(e.Native, slot, 1, &view.Buffer, &view.Offset);
                        e.GraphicsVertices[slot] = view;
                    }
                }
                if (state.Index.Buffer && e.GraphicsIndex != state.Index)
                {
                    vkCmdBindIndexBuffer(e.Native, state.Index.Buffer, state.Index.Offset, state.Index.Type);
                    e.GraphicsIndex = state.Index;
                }
            }
            void Replay(Execution& e) const
            {
                for (const auto& command : Recorded)
                {
                    if (const auto* draw = std::get_if<DirectDraw>(&command))
                    {
                        if (draw->Indexed)
                            vkCmdDrawIndexed(e.Native,
                                             draw->Elements,
                                             draw->Instances,
                                             draw->First,
                                             draw->BaseVertex,
                                             draw->FirstInstance);
                        else
                            vkCmdDraw(e.Native, draw->Elements, draw->Instances, draw->First, draw->FirstInstance);
                    }
                    else if (const auto* state = std::get_if<size_t>(&command))
                        ReplayGraphicsState(e, GraphicsStates[*state]);
                    else if (const auto* barrier = std::get_if<BarrierCommand>(&command))
                        barrier->Replay(e);
                    else
                        std::get<NativeCommand>(command)(e);
                }
            }
            void Draw(uint32_t vertices, uint32_t instances, uint32_t firstVertex, uint32_t firstInstance) override
            {
                PrepareDraw(false);
                CountDraw(vertices, instances);
                Recorded.emplace_back(DirectDraw {vertices, instances, firstVertex, firstInstance, 0, false});
            }
            void DrawIndexed(uint32_t indices,
                             uint32_t instances,
                             uint32_t firstIndex,
                             int32_t  baseVertex,
                             uint32_t firstInstance) override
            {
                Require(bool(BoundIndex), "Indexed draw requires index buffer");
                Range(BoundIndex->Desc.Bytes,
                      IndexOffset + size_t(firstIndex) * (IndexFormat == IndexType::Uint16 ? 2 : 4),
                      size_t(indices) * (IndexFormat == IndexType::Uint16 ? 2 : 4));
                PrepareDraw(true);
                CountDraw(indices, instances);
                Recorded.emplace_back(DirectDraw {indices, instances, firstIndex, firstInstance, baseVertex, true});
            }
#include "VulkanCompute.inl"
#include "VulkanBuilds.inl"
            void CopyBufferRegions(const Handle<Buffer>& source, const Handle<Buffer>& destination,
                                   const std::vector<CopyRegion>& regions) override
            {
                Outside();
                auto s = Cast<VKBuffer>(source, Owner), d = Cast<VKBuffer>(destination, Owner);
                if (s == d || d->Desc.Memory == MemoryUsage::Readback)
                    return CommandList::CopyBufferRegions(source, destination, regions);
                Require(Has(s->Desc.Usage, BufferUsage::CopySource) && Has(d->Desc.Usage, BufferUsage::CopyDestination),
                        "Buffer copy usage mismatch");
                std::vector<VkBufferCopy> copies;
                copies.reserve(regions.size());
                for (const auto& r : regions)
                {
                    Range(s->Desc.Bytes, r.From, r.Bytes);
                    Range(d->Desc.Bytes, r.To, r.Bytes);
                    if (r.Bytes)
                        copies.push_back({r.From, r.To, r.Bytes});
                }
                if (copies.empty())
                    return;
                RecordBarrierCommand([s, d, copies = std::move(copies)](Execution& e) {
                    e.Use(*s, TransferRead);
                    e.Use(*d, TransferWrite);
                    e.FlushBarriers();
                    if (e.Native)
                        vkCmdCopyBuffer(e.Native, s->Native, d->Native, uint32_t(copies.size()), copies.data());
                });
                Mark(d);
            }
            void CopyBuffer(const Handle<Buffer>& source,
                            size_t                from,
                            const Handle<Buffer>& destination,
                            size_t                to,
                            size_t                bytes) override
            {
                Outside();
                auto s = Cast<VKBuffer>(source, Owner), d = Cast<VKBuffer>(destination, Owner);
                Require(Has(s->Desc.Usage, BufferUsage::CopySource) && Has(d->Desc.Usage, BufferUsage::CopyDestination),
                        "Buffer copy usage mismatch");
                Range(s->Desc.Bytes, from, bytes);
                Range(d->Desc.Bytes, to, bytes);
                Require(s != d || from + bytes <= to || to + bytes <= from, "Overlapping buffer copy");
                CheckReadback(*d);
                RecordBarrierCommand([s, d, from, to, bytes](Execution& e) {
                    if (bytes)
                        e.Copy(*s, from, *d, to, bytes);
                });
                Mark(d);
            }
            void CopyBufferToTexture(const Handle<Buffer>&  source,
                                     size_t                 offset,
                                     const Handle<Texture>& destination,
                                     TextureSubresource     sub) override
            {
                Outside();
                auto s = Cast<VKBuffer>(source, Owner);
                auto d = Cast<VKTexture>(destination, Owner);
                Require(Has(s->Desc.Usage, BufferUsage::CopySource) &&
                            Has(d->Desc.Usage, TextureUsage::CopyDestination),
                        "Texture upload usage mismatch");
                Require(d->Desc.Samples == 1, "Cannot upload multisampled texture");
                Require(offset % Info(d->Desc.PixelFormat).Bytes == 0, "Texture copy offset must be block aligned");
                const auto bytes = TextureBytes(d->Desc, sub);
                RequiresSynchronousTransfer |= Info(d->Desc.PixelFormat).Stencil();
                Range(s->Desc.Bytes, offset, bytes);
                RecordBarrierCommand([s, d, offset, sub KANS_FRAME_STAT(, bytes)](Execution& e) {
                    KANS_FRAME_STAT(if (e.Native && e.Owner->Native.ProfileFrames) {
                        ++e.Counters.TextureUploads;
                        e.Counters.TextureUploadBytes += bytes;
                    })
                    auto f = Info(d->Desc.PixelFormat);
                    if (f.Stencil())
                        e.PackedCopy(*s, offset, *d, sub, true);
                    else
                        e.ImageCopy(*s, offset, *d, sub, f.Aspects, true);
                });
            }
            void CopyBufferToTextureRegion(const Handle<Buffer>&  source,
                                           size_t                 offset,
                                           const Handle<Texture>& destination,
                                           uint32_t               x,
                                           uint32_t               y,
                                           uint32_t               width,
                                           uint32_t               height,
                                           TextureSubresource     sub) override
            {
                Outside();
                auto s = Cast<VKBuffer>(source, Owner);
                auto d = Cast<VKTexture>(destination, Owner);
                auto f = Info(d->Desc.PixelFormat);
                Require(Has(s->Desc.Usage, BufferUsage::CopySource) &&
                            Has(d->Desc.Usage, TextureUsage::CopyDestination),
                        "Texture region upload usage mismatch");
                Require(d->Desc.Samples == 1 && f.Aspects == VK_IMAGE_ASPECT_COLOR_BIT,
                        "Region upload requires single-sample color texture");
                TextureBytes(d->Desc, sub); // Validate mip and face before shifting dimensions.
                auto w = Width(d->Desc, sub.Mip), h = Height(d->Desc, sub.Mip);
                Require(width && height && x <= w && y <= h && width <= w - x && height <= h - y,
                        "Texture region out of bounds");
                const auto block = TextureBlockExtent(d->Desc.PixelFormat);
                Require(x % block == 0 && y % block == 0 && (width % block == 0 || width == w - x) &&
                            (height % block == 0 || height == h - y),
                        "Texture region must be block aligned or end at the image edge");
                Require(offset % f.Bytes == 0, "Texture region buffer offset must be block aligned");
                const auto bytes = size_t(TextureBlockCount(width, block)) * TextureBlockCount(height, block) * f.Bytes;
                Range(s->Desc.Bytes, offset, bytes);
                RecordBarrierCommand([s, d, offset, sub, x, y, width, height KANS_FRAME_STAT(, bytes)](Execution& e) {
                    KANS_FRAME_STAT(if (e.Native && e.Owner->Native.ProfileFrames) {
                        ++e.Counters.TextureUploads;
                        e.Counters.TextureUploadBytes += bytes;
                    })
                    e.Use(*s, TransferRead);
                    e.Use(*d, sub, TransferWrite);
                    e.FlushBarriers();
                    if (!e.Native)
                        return;
                    VkBufferImageCopy region {};
                    region.bufferOffset     = offset;
                    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, sub.Mip, sub.Face, 1};
                    region.imageOffset      = {int32_t(x), int32_t(y), 0};
                    region.imageExtent      = {width, height, 1};
                    vkCmdCopyBufferToImage(
                        e.Native, s->Native, d->Native, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
                });
            }
            void CopyTextureToBuffer(const Handle<Texture>& source,
                                     TextureSubresource     sub,
                                     const Handle<Buffer>&  destination,
                                     size_t                 offset) override
            {
                Outside();
                auto s = Cast<VKTexture>(source, Owner);
                auto d = Cast<VKBuffer>(destination, Owner);
                Require(Has(s->Desc.Usage, TextureUsage::CopySource) &&
                            Has(d->Desc.Usage, BufferUsage::CopyDestination),
                        "Texture readback usage mismatch");
                Require(s->Desc.Samples == 1, "Cannot read back multisampled texture; resolve first");
                Require(offset % Info(s->Desc.PixelFormat).Bytes == 0, "Texture copy offset must be block aligned");
                Range(d->Desc.Bytes, offset, TextureBytes(s->Desc, sub));
                RequiresSynchronousTransfer |= Info(s->Desc.PixelFormat).Stencil();
                CheckReadback(*d);
                RecordBarrierCommand([s, d, offset, sub](Execution& e) {
                    auto f = Info(s->Desc.PixelFormat);
                    if (f.Stencil())
                        e.PackedCopy(*d, offset, *s, sub, false);
                    else
                        e.ImageCopy(*d, offset, *s, sub, f.Aspects, false);
                });
                Mark(d);
            }
            void WriteTimestamp(const Handle<TimestampQueryPool>& pool, uint32_t index, bool beginning) override
            {
                Owner->CheckThread();
                Outside();
                auto q = Cast<VKQueries>(pool, Owner);
                Require(index < q->Count, "Timestamp index out of range");
                ++q->PendingWrites;
                q->HasWrites = true;
                QueryWrites.push_back(q);
                auto record = [q, index](Execution& e) {
                    e.FlushBarriers();
                    if (!e.Native)
                        return;
                    vkCmdResetQueryPool(e.Native, q->Native, index, 1);
                    vkCmdWriteTimestamp2(e.Native, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, q->Native, index);
                };
                if (beginning)
                    Recorded.insert(Recorded.begin(), BarrierCommand {record});
                else
                    RecordBarrierCommand(record);
            }
            void CopyTexture(const Handle<Texture>& source,
                             TextureSubresource     from,
                             const Handle<Texture>& destination,
                             TextureSubresource     to) override
            {
                Outside();
                auto s = Cast<VKTexture>(source, Owner), d = Cast<VKTexture>(destination, Owner);
                Require(s != d && Has(s->Desc.Usage, TextureUsage::CopySource) &&
                            Has(d->Desc.Usage, TextureUsage::CopyDestination),
                        "Texture copy usage mismatch");
                // Vulkan permits raw copies between compatible UNORM/sRGB texel blocks.
                const auto linearFormat = [](Format format) {
                    switch (format)
                    {
                        case Format::RGBA8Srgb:
                            return Format::RGBA8Unorm;
                        case Format::BC1Srgb:
                            return Format::BC1Unorm;
                        case Format::BC3Srgb:
                            return Format::BC3Unorm;
                        case Format::BC7Srgb:
                            return Format::BC7Unorm;
                        default:
                            return format;
                    }
                };
                Require(s->Desc.Samples == d->Desc.Samples &&
                            linearFormat(s->Desc.PixelFormat) == linearFormat(d->Desc.PixelFormat) &&
                            TextureBytes(s->Desc, from) == TextureBytes(d->Desc, to) &&
                            Width(s->Desc, from.Mip) == Width(d->Desc, to.Mip) &&
                            Height(s->Desc, from.Mip) == Height(d->Desc, to.Mip) &&
                            s->Desc.Dimension == d->Desc.Dimension &&
                            Depth(s->Desc, from.Mip) == Depth(d->Desc, to.Mip),
                        "Texture copy description mismatch");
                RecordBarrierCommand([s, d, from, to](Execution& e) {
                    e.Use(*s,
                          from,
                          {VK_PIPELINE_STAGE_2_COPY_BIT,
                           VK_ACCESS_2_TRANSFER_READ_BIT,
                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL});
                    e.Use(*d,
                          to,
                          {VK_PIPELINE_STAGE_2_COPY_BIT,
                           VK_ACCESS_2_TRANSFER_WRITE_BIT,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL});
                    e.FlushBarriers();
                    if (!e.Native)
                        return;
                    auto aspects = Info(s->Desc.PixelFormat).Aspects;
                    for (auto aspect :
                         {VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_ASPECT_STENCIL_BIT})
                        if (aspects & aspect)
                        {
                            VkImageCopy region {};
                            region.srcSubresource = {VkImageAspectFlags(aspect), from.Mip, from.Face, 1};
                            region.dstSubresource = {VkImageAspectFlags(aspect), to.Mip, to.Face, 1};
                            region.extent         = {
                                Width(s->Desc, from.Mip), Height(s->Desc, from.Mip), Depth(s->Desc, from.Mip)};
                            vkCmdCopyImage(e.Native,
                                           s->Native,
                                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                           d->Native,
                                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                           1,
                                           &region);
                        }
                });
            }
            void CopyTextureRegion(const Handle<Texture>& source,
                                   TextureSubresource     from,
                                   const Handle<Texture>& destination,
                                   TextureSubresource     to,
                                   TextureCopyRegion      region) override
            {
                Outside();
                auto s = Cast<VKTexture>(source, Owner), d = Cast<VKTexture>(destination, Owner);
                TextureBytes(s->Desc, from);
                TextureBytes(d->Desc, to);
                Require(s != d && Has(s->Desc.Usage, TextureUsage::CopySource) &&
                            Has(d->Desc.Usage, TextureUsage::CopyDestination),
                        "Texture region copy usage mismatch");
                Require(s->Desc.PixelFormat == d->Desc.PixelFormat && s->Desc.Samples == 1 && d->Desc.Samples == 1 &&
                            s->Desc.Dimension != TextureDimension::Texture3D &&
                            d->Desc.Dimension != TextureDimension::Texture3D,
                        "Texture region copy description mismatch");
                const auto block = TextureBlockExtent(s->Desc.PixelFormat);
                const auto fits  = [block](uint32_t offset, uint32_t count, uint32_t limit) {
                    return count && offset <= limit && count <= limit - offset && offset % block == 0 &&
                           (count % block == 0 || count == limit - offset);
                };
                Require(fits(region.SourceX, region.Width, Width(s->Desc, from.Mip)) &&
                            fits(region.SourceY, region.Height, Height(s->Desc, from.Mip)) &&
                            fits(region.DestinationX, region.Width, Width(d->Desc, to.Mip)) &&
                            fits(region.DestinationY, region.Height, Height(d->Desc, to.Mip)),
                        "Invalid texture copy region");
                RecordBarrierCommand([s, d, from, to, region](Execution& e) {
                    e.Use(*s,
                          from,
                          {VK_PIPELINE_STAGE_2_COPY_BIT,
                           VK_ACCESS_2_TRANSFER_READ_BIT,
                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL});
                    e.Use(*d,
                          to,
                          {VK_PIPELINE_STAGE_2_COPY_BIT,
                           VK_ACCESS_2_TRANSFER_WRITE_BIT,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL});
                    e.FlushBarriers();
                    if (!e.Native)
                        return;
                    for (auto aspect :
                         {VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_ASPECT_STENCIL_BIT})
                        if (Info(s->Desc.PixelFormat).Aspects & aspect)
                        {
                            VkImageCopy copy {};
                            copy.srcSubresource = {VkImageAspectFlags(aspect), from.Mip, from.Face, 1};
                            copy.dstSubresource = {VkImageAspectFlags(aspect), to.Mip, to.Face, 1};
                            copy.srcOffset      = {int32_t(region.SourceX), int32_t(region.SourceY), 0};
                            copy.dstOffset      = {int32_t(region.DestinationX), int32_t(region.DestinationY), 0};
                            copy.extent         = {region.Width, region.Height, 1};
                            vkCmdCopyImage(e.Native,
                                           s->Native,
                                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                           d->Native,
                                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                           1,
                                           &copy);
                        }
                });
            }
            void CopyTextureTexelToBuffer(const Handle<Texture>& source,
                                          TextureSubresource     sub,
                                          uint32_t               x,
                                          uint32_t               y,
                                          const Handle<Buffer>&  destination,
                                          size_t                 offset) override
            {
                Outside();
                auto s      = Cast<VKTexture>(source, Owner);
                auto d      = Cast<VKBuffer>(destination, Owner);
                auto format = Info(s->Desc.PixelFormat);
                TextureBytes(s->Desc, sub);
                Require(Has(s->Desc.Usage, TextureUsage::CopySource) &&
                            Has(d->Desc.Usage, BufferUsage::CopyDestination),
                        "Texel copy usage mismatch");
                Require(s->Desc.Samples == 1, "Resolve before reading a multisampled texel");
                Require(TextureBlockExtent(s->Desc.PixelFormat) == 1,
                        "Sample block-compressed textures into an uncompressed target before reading a texel");
                Require(x < Width(s->Desc, sub.Mip) && y < Height(s->Desc, sub.Mip) && offset % 4 == 0 &&
                            offset % format.Bytes == 0,
                        "Invalid texel copy region");
                Range(d->Desc.Bytes, offset, format.Stencil() ? 8 : format.Bytes);
                CheckReadback(*d);
                RecordBarrierCommand([s, d, sub, x, y, offset, format](Execution& e) {
                    e.Use(*s,
                          sub,
                          {VK_PIPELINE_STAGE_2_COPY_BIT,
                           VK_ACCESS_2_TRANSFER_READ_BIT,
                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL});
                    e.Use(*d, {VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT});
                    e.FlushBarriers();
                    if (!e.Native)
                    {
                        e.Use(*d, HostRead);
                        return;
                    }
                    for (auto aspect :
                         {VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_ASPECT_STENCIL_BIT})
                        if (format.Aspects & aspect)
                        {
                            VkBufferImageCopy region {};
                            region.bufferOffset     = offset + (aspect == VK_IMAGE_ASPECT_STENCIL_BIT ? 4 : 0);
                            region.imageSubresource = {VkImageAspectFlags(aspect), sub.Mip, sub.Face, 1};
                            region.imageOffset      = {int32_t(x), int32_t(y), 0};
                            region.imageExtent      = {1, 1, 1};
                            vkCmdCopyImageToBuffer(
                                e.Native, s->Native, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, d->Native, 1, &region);
                        }
                    e.Use(*d, HostRead);
                });
                Mark(d);
            }
            void GenerateMips(const Handle<Texture>& texture) override
            {
                Outside();
                auto t = Cast<VKTexture>(texture, Owner);
                auto f = Info(t->Desc.PixelFormat);
                Require(Has(t->Desc.Usage, TextureUsage::CopySource) &&
                            Has(t->Desc.Usage, TextureUsage::CopyDestination) && t->Desc.MipLevels > 1 && !f.Depth() &&
                            t->Desc.PixelFormat != Format::R32Uint,
                        "Texture cannot generate mips");
                VkFormatProperties properties;
                vkGetPhysicalDeviceFormatProperties(Owner->Native.Physical, f.Native, &properties);
                const auto required = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
                                      VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
                Require((properties.optimalTilingFeatures & required) == required, "Texture format cannot filter mips");
                RecordBarrierCommand([t](Execution& e) {
                    for (uint32_t face = 0;
                         face < (t->Desc.Dimension == TextureDimension::Cube ? 6u : t->Desc.ArrayLayers);
                         ++face)
                        for (uint32_t mip = 1; mip < t->Desc.MipLevels; ++mip)
                        {
                            e.Use(*t,
                                  {mip - 1, face},
                                  {VK_PIPELINE_STAGE_2_BLIT_BIT,
                                   VK_ACCESS_2_TRANSFER_READ_BIT,
                                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL});
                            e.Use(*t,
                                  {mip, face},
                                  {VK_PIPELINE_STAGE_2_BLIT_BIT,
                                   VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL});
                            e.FlushBarriers();
                            if (!e.Native)
                                continue;
                            VkImageBlit region {};
                            region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip - 1, face, 1};
                            region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, face, 1};
                            region.srcOffsets[1]  = {int32_t(Width(t->Desc, mip - 1)),
                                                     int32_t(Height(t->Desc, mip - 1)),
                                                     int32_t(Depth(t->Desc, mip - 1))};
                            region.dstOffsets[1]  = {int32_t(Width(t->Desc, mip)),
                                                     int32_t(Height(t->Desc, mip)),
                                                     int32_t(Depth(t->Desc, mip))};
                            vkCmdBlitImage(e.Native,
                                           t->Native,
                                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                           t->Native,
                                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                           1,
                                           &region,
                                           VK_FILTER_LINEAR);
                        }
                });
            }
        };
        double State::PrepareFrameSlot(bool measureFence)
        {
            CheckThread();
            CheckQueue();
            if (FrameSlotReady)
                return 0;
            UpdateMemoryBudget();
            auto& frame = Frames[FrameIndex];
            double fenceMilliseconds = 0;
            if (frame.Serial > CompletedSerial)
            {
                ++FrameSlotWaits;
                const auto start =
                    measureFence ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point {};
                Native.WaitFence(frame.Fence);
                if (measureFence)
                    fenceMilliseconds =
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            }
            CompletedSerial = std::max(CompletedSerial, frame.Serial);
            Retiring        = true;
            for (auto& list : frame.Lists)
                list->Retire();
            frame.Lists.clear();
            frame.UIImages.clear();
            Drain();
            Retiring = false;
            for (auto it = UITextures.begin(); it != UITextures.end();)
                if (it->second.expired())
                    it = UITextures.erase(it);
                else
                    ++it;
            PruneDescriptors();
            ResetCommandPool(frame);
            FrameSlotReady = true;
            return fenceMilliseconds;
        }
#ifdef TRACY_ENABLE
        void State::CollectProfiler(const std::shared_ptr<State>& owner)
        {
            if (!Native.TracyQueue || Native.TracyQueriesAbandoned ||
                (!ForceTracyRecording &&
                 (!KANS_PROFILE_CONNECTED() || Native.TracyConnection != tracy::GetProfiler().ConnectionId())))
                return;
            Execution collector(owner);
            TracyVkCollect(Native.TracyQueue, collector.Native);
            collector.Queue();
            ++TracyCollections;
        }
#endif
        void State::FinishFrameSlot([[maybe_unused]] const std::shared_ptr<State>& owner)
        {
            Require(!InFrame, "Present inside an active scene frame");
            PrepareFrameSlot();
#ifdef TRACY_ENABLE
            CollectProfiler(owner);
#endif
            auto& frame = Frames[FrameIndex];
            Check(vkResetFences(Native.Logical, 1, &frame.Fence));
            SubmitPending(frame.Fence);
            frame.Lists = std::move(Submitted);
            Submitted.clear();
            if (Native.Options.AsynchronousWindowFrames)
                frame.UIImages = TakeImGuiTextures();
            frame.Serial         = NextSerial++;
            NotifyFrameEnd();
            FrameIndex = (FrameIndex + 1) % Frames.size();
            FrameSlotReady       = false;
        }
        void State::Retire(bool resetPools)
        {
            // Explicit idle or synchronous headless frame completion covers all
            // earlier queue submissions, including standalone uploads.
            CompletedSerial = NextSerial++;
            Retiring        = true;
            for (auto& frame : Frames)
            {
                for (auto& list : frame.Lists)
                    list->Retire();
                frame.Lists.clear();
                frame.UIImages.clear();
            }
            for (auto& list : Submitted)
                list->Retire();
            Submitted.clear();
            PruneDescriptors();
            Drain();
            Retiring = false;
            // Reset only after all submitted command buffers are known complete.
            if (resetPools)
            {
                for (auto& frame : Frames)
                    ResetCommandPool(frame);
                ResetCommandPool(Standalone);
            }
        }
        namespace
        {
            // Compare the same state the device keys, using shader content instead of process addresses.
            using PipelineFields = std::map<std::string, std::string>;
            PipelineFields DescribeGraphics(const PipelineDesc& d)
            {
                PipelineFields fields;
                auto add = [&](const char* field, auto value) {
                    fields[field] += std::to_string(value) + " ";
                };
                if (auto code = d.Program->GetProgramCode())
                    for (const auto& module : code->Modules)
                        fields[module.Stage == ShaderProductStage::Vertex ? "vertex" : "fragment"] =
                            ShaderProgramKey({{module}});
                add("pushBytes", d.PushConstantBytes);
                add("samples", d.Samples);
                add("alphaToCoverage", d.AlphaToCoverage);
                add("constant", d.FragmentConstant);
                add("topology", unsigned(d.Primitive));
                add("cull", unsigned(d.Rasterizer.Cull));
                add("front", unsigned(d.Rasterizer.Front));
                add("polygon", unsigned(d.Rasterizer.Polygon));
                add("bias", d.Rasterizer.DepthBiasConstant);
                add("bias", d.Rasterizer.DepthBiasSlope);
                add("depthTest", d.DepthStencil.DepthTest);
                add("depthWrite", d.DepthStencil.DepthWrite);
                add("depthCompare", unsigned(d.DepthStencil.DepthCompare));
                add("stencil", d.DepthStencil.StencilTest);
                for (auto face : {d.DepthStencil.Front, d.DepthStencil.Back})
                    fields["stencil"] += fmt::format("{}/{}/{}/{}/{}/{}/{} ", unsigned(face.Compare), unsigned(face.Fail),
                                                     unsigned(face.DepthFail), unsigned(face.Pass), face.Reference,
                                                     face.ReadMask, face.WriteMask);
                fields["depthFormat"] = d.HasDepthStencil ? std::to_string(unsigned(d.DepthStencilFormat)) : "none";
                for (const auto& layout : d.GroupLayouts)
                {
                    auto& group = fields["group" + std::to_string(layout->GetDesc().Group)];
                    for (auto e : layout->GetDesc().Entries)
                        group += fmt::format("{}/{}/{}/{} ", e.Slot, unsigned(e.Type), e.PartiallyBound, e.BindlessCount);
                }
                for (auto b : d.VertexBindings)
                    fields["bindings"] += fmt::format("{}/{}/{} ", b.Slot, b.Stride, b.PerInstance);
                for (auto a : d.Attributes)
                    fields["attributes"] += fmt::format("{}/{}/{}/{} ", a.Location, a.BufferSlot, a.Offset, unsigned(a.Type));
                for (auto f : d.ColorFormats)
                    add("colors", unsigned(f));
                for (auto b : d.Blends)
                    fields["blend"] += fmt::format("{}/{}/{}/{}/{}/{}/{}/{} ", b.Enabled, unsigned(b.SourceColor),
                                                    unsigned(b.DestinationColor), unsigned(b.ColorOp), unsigned(b.SourceAlpha),
                                                    unsigned(b.DestinationAlpha), unsigned(b.AlphaOp), unsigned(b.WriteMask));
                return fields;
            }

            std::string GraphicsDifference(const PipelineDesc& draw, const std::map<std::string, PipelineDesc>& records)
            {
                const auto actual = DescribeGraphics(draw);
                size_t score = SIZE_MAX;
                std::string detail;
                for (const auto& [key, candidate] : records)
                {
                    auto expected = DescribeGraphics(candidate);
                    size_t difference = candidate.Program == draw.Program ? 0 : 2;
                    std::string changes;
                    for (const auto& [name, value] : actual)
                    {
                        auto it = expected.find(name);
                        if (it == expected.end() || it->second != value)
                        {
                            changes += fmt::format(" {}=[{}] expected=[{}]", name, value,
                                                   it == expected.end() ? "absent" : it->second);
                            ++difference;
                        }
                        if (it != expected.end())
                            expected.erase(it);
                    }
                    for (const auto& [name, value] : expected)
                    {
                        changes += fmt::format(" {}=absent expected=[{}]", name, value);
                        ++difference;
                    }
                    if (difference < score)
                    {
                        score = difference;
                        detail = " closest=" + candidate.DebugName + changes;
                    }
                }
                return (draw.DebugName.empty() ? draw.Program->DebugName : draw.DebugName) + detail;
            }
        } // namespace
        class VKDevice final : public Device
        {
            DeviceDesc             Desc;
            std::shared_ptr<State> Owner;
            using PipelineJob = std::packaged_task<Handle<Pipeline>()>;
            std::mutex               PipelineQueueMutex;
            std::condition_variable  PipelineQueued;
            std::deque<PipelineJob>  PipelineQueue;
            std::vector<std::thread> PipelineWorkers;
            bool                     StopPipelines = false;
            std::mutex                                      RetainMutex, LayoutMutex;
            using Clock = std::chrono::steady_clock;
            struct Timing
            {
                std::atomic<uint64_t> Count {0}, Micros {0}, Longest {0};
                void Record(Clock::time_point start)
                {
                    auto us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count());
                    ++Count;
                    Micros += us;
                    auto value = Longest.load();
                    while (value < us && !Longest.compare_exchange_weak(value, us))
                    {}
                }
                void Report(const char* name)
                {
                    if (Count)
                        CORE_INFO("{}: {} calls, {} ms summed, {} ms longest", name, Count.load(),
                                  Micros.load() / 1000., Longest.load() / 1000.);
                }
            };
            Timing GraphicsTime, ComputeTime, RayTime, ProgramWait, Foreground;
            struct ProgramCache
            {
                std::mutex                                      Mutex;
                std::unordered_map<std::string, Handle<Shader>> Entries;
            };
            std::array<ProgramCache, 64> Programs;
            std::vector<std::shared_ptr<Resource>>          Retained;
            void                                            Keep(const std::shared_ptr<Resource>& resource)
            {
                if (Player)
                {
                    std::lock_guard lock(RetainMutex);
                    Retained.push_back(resource);
                }
            }

            void CompilePipelines()
            {
                KANS_PROFILE_THREAD("Graphics pipeline compiler");
                s_PipelineDevice = Owner.get();
                std::unique_lock lock(PipelineQueueMutex);
                for (;;)
                {
                    PipelineQueued.wait(lock, [this] { return StopPipelines || !PipelineQueue.empty(); });
                    if (StopPipelines)
                        return;
                    auto job = std::move(PipelineQueue.front());
                    PipelineQueue.pop_front();
                    lock.unlock();
                    job();
                    ++LoadCounters::Finished;
                    if (OffscreenSession::Current) --OffscreenSession::Current->Compiling;
                    job = {};
                    lock.lock();
                }
            }

        public:
            std::atomic<bool> Player {false};
            size_t            RetainedPipelineCount()
            {
                std::lock_guard lock(RetainMutex);
                return Retained.size();
            }
            VKDevice(DeviceDesc desc, const VulkanDeviceOptions& options, Window* startup = nullptr) : Desc(desc)
            {
                Require(desc.FramesInFlight > 0, "FramesInFlight must be positive");
                Require(!(options.AsynchronousWindowFrames && options.AsynchronousHeadlessFrames),
                        "A device cannot use both windowed and headless frame submission");
                Owner = RunStartupWork(startup, [&] { return std::make_shared<State>(desc, options); });
                // The worker has joined. From here on only the rendering thread owns the device.
                Owner->Thread = std::this_thread::get_id();
            }
            ~VKDevice() override
            {
                {
                    std::lock_guard lock(PipelineQueueMutex);
                    StopPipelines = true;
                    PipelineQueue.clear();
                }
                PipelineQueued.notify_all();
                for (auto& worker : PipelineWorkers)
                    worker.join();
                if (Player && Log::GetCoreLogger())
                    CORE_INFO("Final native pipelines {} retained, {} total", Retained.size(), Owner->PipelineCreations.load());
                Background.clear();
                PackagedTraces.clear();
                PackagedGraphics.clear();
                Retained.clear();
                for (auto& cache : Programs)
                    cache.Entries.clear();
                try
                {
                    Owner->SubmitPending();
                }
                catch (...)
                {
                    // Explicit queue boundaries report submission failures.
                    Owner->PendingCommands.clear();
                }
                if (vkDeviceWaitIdle(Owner->Native.Logical) == VK_SUCCESS)
                    FlushPipelineCache();
                // Break the device's transfer retention even if a lost device
                // prevents polling the timeline. Pool destruction frees the buffers.
                Owner->SubmittedUploads.clear();
                Owner->Retire(false);
#ifdef TRACY_ENABLE
                Owner->Native.DestroyProfiler();
#endif
                Owner->Alive = false;
            }
            void FlushPipelineCache() noexcept
            {
                try
                {
                    const auto start = Clock::now();
                    Owner->SavePipelineCache();
                    if (Player && Log::GetCoreLogger())
                    {
                        CORE_INFO("Pipeline cache: {} bytes loaded, flush {} ms", Owner->LoadedPipelineCacheBytes,
                                  std::chrono::duration<double, std::milli>(Clock::now() - start).count());
                        GraphicsTime.Report("Graphics compilation");
                        ComputeTime.Report("Compute compilation");
                        RayTime.Report("Ray compilation");
                        ProgramWait.Report("Shader lock wait");
                        Foreground.Report("Foreground graphics miss or wait");
                        CORE_INFO("Native pipelines {} total", Owner->PipelineCreations.load());
                    }
                }
                catch (...)
                {
                    Owner->WarnCache("filesystem unavailable");
                }
            }
            const Context&        GetContext() const { return Owner->Native; }
            const State&          GetState() const { return *Owner; }
            std::shared_ptr<State> GetOwner() const { return Owner; }
            const DeviceDesc&     GetDesc() const override { return Desc; }
            CoordinateConventions GetCoordinateConventions() const override
            {
                return {ClipYDirection::Down, DepthRange::ZeroToOne, FramebufferOrigin::UpperLeft};
            }
            DeviceStats GetStats() const override
            {
                Owner->CheckThread();
                DeviceStats stats;
                stats.LiveResources       = Owner->LiveResources.load(std::memory_order_relaxed);
                stats.PendingDestructions = Owner->PendingDestructions.load(std::memory_order_relaxed);
                stats.TextureBytes = Owner->Native.TextureAllocationBytes;
                stats.BufferBytes  = Owner->Native.BufferAllocationBytes;
                return stats;
            }
#ifndef KS_DIST
            bool IsFrameProfilingEnabled() const override { return Owner->Native.ProfileFrames; }
            void SetFrameProfilingEnabled(bool enabled) override
            {
                Owner->CheckThread();
                Owner->Native.ProfileFrames = enabled;
            }
            DeviceFrameCounters GetFrameCounters() const override
            {
                Owner->CheckThread();
                return Owner->Native.FrameCounters;
            }
#endif
            std::pair<uint64_t, uint64_t> GetFrameSerials() const override
            {
                Owner->CheckThread();
                return {Owner->NextSerial, Owner->CompletedSerial};
            }
            DeviceMemoryProfile GetMemoryProfile() const override
            {
                Owner->CheckThread();
                DeviceMemoryProfile result;
                const auto&         context = Owner->Native;
                result.DriverBudget                            = context.DriverMemoryBudget;
                result.RenderTargetBytes                       = context.RenderTargetAllocationBytes;
                result.ProductTextureBytes                     = context.ProductTextureAllocationBytes;
                result.MeshBytes                               = context.MeshAllocationBytes;
                const VkPhysicalDeviceMemoryProperties* memory = nullptr;
                vmaGetMemoryProperties(context.Allocator, &memory);
                VmaBudget budgets[VK_MAX_MEMORY_HEAPS] {};
                vmaGetHeapBudgets(context.Allocator, budgets);
                result.HeapCount = memory->memoryHeapCount;
                for (uint32_t i = 0; i < result.HeapCount; ++i)
                    result.Heaps[i] = {budgets[i].budget,
                                       budgets[i].usage,
                                       budgets[i].statistics.allocationBytes,
                                       bool(memory->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)};
                return result;
            }
            size_t GetBufferBindingAlignment(BindingType type) const override
            {
                // Upload suballocations may be written while older, disjoint ranges
                // are read by the GPU. Keep their non-coherent flush atoms disjoint too.
                const auto& limits = Owner->Native.Properties.limits;
                switch (type)
                {
                    case BindingType::UniformBuffer:
                        return std::max(limits.minUniformBufferOffsetAlignment, limits.nonCoherentAtomSize);
                    case BindingType::StorageBuffer:
                    case BindingType::ReadOnlyStorageBuffer:
                        return std::max(limits.minStorageBufferOffsetAlignment, limits.nonCoherentAtomSize);
                    default:
                        throw std::invalid_argument("Binding type is not a buffer");
                }
            }
            ComputeLimits GetComputeLimits() const override
            {
                Owner->CheckThread();
                const auto& l = Owner->Native.Properties.limits;
                return {{l.maxComputeWorkGroupCount[0], l.maxComputeWorkGroupCount[1], l.maxComputeWorkGroupCount[2]},
                        {l.maxComputeWorkGroupSize[0], l.maxComputeWorkGroupSize[1], l.maxComputeWorkGroupSize[2]},
                        l.maxComputeWorkGroupInvocations,
                        l.maxComputeSharedMemorySize};
            }
            IndirectCapabilities GetIndirectCapabilities() const override
            {
                Owner->CheckThread();
                return {Owner->Native.MultiDrawIndirect,
                        Owner->Native.DrawIndirectCount,
                        Owner->Native.Properties.limits.maxDrawIndirectCount,
                        Owner->Native.IndirectFirstInstance};
            }
            BufferLimits GetBufferLimits() const override
            {
                Owner->CheckThread();
                const auto& native = Owner->Native;
                return {native.MaxBufferBytes,
                        native.Properties.limits.maxStorageBufferRange,
                        size_t(native.Properties.limits.nonCoherentAtomSize)};
            }
            bool SupportsVertexStorageWrites() const override
            {
                VkPhysicalDeviceFeatures f {};
                vkGetPhysicalDeviceFeatures(Owner->Native.Physical, &f);
                return f.vertexPipelineStoresAndAtomics;
            }
            bool SupportsFragmentStorageWrites() const override
            {
                VkPhysicalDeviceFeatures f {};
                vkGetPhysicalDeviceFeatures(Owner->Native.Physical, &f);
                return f.fragmentStoresAndAtomics;
            }
            std::array<PipelineShard<VKComputePipeline>, 64> ComputePipelines;
            std::set<std::string> DeferredKeys;
            std::map<std::string, std::shared_future<Handle<RayTracingPipeline>>> PackagedTraces;

            bool IsDeferred(PipelineDesc desc) const
            {
                if (DeferredKeys.empty())
                    return false;
                const auto program = ShaderProgramKey(*desc.Program->GetProgramCode());
                desc.Program.reset();
                return DeferredKeys.count(program + GraphicsKey(desc));
            }

            template<class Build>
            static auto BuildPipeline(const std::string* plugin, const std::string& name, Build build)
            {
                try
                {
                    return build();
                }
                catch (const std::exception& error)
                {
                    if (plugin)
                        ReportPipelineFailure("Plugin " + *plugin + " / " + name, error.what());
                    throw;
                }
                catch (...)
                {
                    if (plugin)
                        ReportPipelineFailure("Plugin " + *plugin + " / " + name, "Unknown compilation error");
                    throw;
                }
            }

            // A plugin can supply the native object, but only an engine recipe covers an engine draw.
            static bool FirstEngineUse(const std::string* plugin, std::atomic<bool>& pluginOnly)
            {
                return !plugin && pluginOnly.load() && !PluginPipelineScope::Depth && pluginOnly.exchange(false);
            }
            Handle<ComputePipeline> CreateComputePipeline(const ComputePipelineDesc& desc) override
            {
                const auto* plugin = Player ? PipelinePlugin(KANS_PIPELINE_CALLER) : nullptr;
                return BuildPipeline(plugin, desc.DebugName, [&] { return Compute(desc, plugin); });
            }
            Handle<ComputePipeline> Compute(const ComputePipelineDesc& desc, const std::string* plugin)
            {
                CheckPipelineThread();
                Require(Cast<VKShader>(desc.Program, Owner)->Compute, "Compute pipeline requires a compute program");
                for (const auto& layout : desc.GroupLayouts)
                    Cast<VKLayout>(layout, Owner);
                PipelineDesc keyDesc;
                keyDesc.Program           = desc.Program;
                keyDesc.GroupLayouts      = desc.GroupLayouts;
                keyDesc.PushConstantBytes = desc.PushConstantBytes;
                auto  key                 = Detail::PipelineKey(keyDesc);
                auto& shard               = ComputePipelines[std::hash<std::string> {}(key) % ComputePipelines.size()];
                auto result = shard.Get(key, [&] {
                    const bool missing = Player && CheckingPackagedPipelines() && !IsDeferred(keyDesc);
                    if (missing && !plugin)
                        ReportPipelineMiss("compute", key, desc.DebugName);
                    const auto start = Clock::now();
                    auto pipeline = std::make_shared<VKComputePipeline>(Owner, desc);
                    pipeline->PluginOnly = plugin || PluginPipelineScope::Depth;
                    if (Player)
                        ComputeTime.Record(start);
                    Keep(pipeline);
                    if (missing && plugin)
                        ReportPluginPipeline(*plugin, "compute", key, desc.DebugName);
                    return pipeline;
                });
                if (FirstEngineUse(plugin, result->PluginOnly) && CheckingPackagedPipelines() && !IsDeferred(keyDesc))
                    ReportPipelineMiss("compute", key, desc.DebugName);
                return result;
            }
            std::array<PipelineShard<VKRayPipeline>, 64> RayPipelines;
            void QueueRayCompilation(std::function<void()> work) override
            {
                Owner->CheckThread();
                PipelineJob job([work = std::move(work)] {
                    work();
                    return Handle<Pipeline>{};
                });
                EnqueuePipeline(std::move(job));
            }
            Handle<RayTracingPipeline> CreateRayTracingPipeline(const RayTracingPipelineDesc& d) override
            {
                const auto* plugin = Player ? PipelinePlugin(KANS_PIPELINE_CALLER) : nullptr;
                return BuildPipeline(plugin, d.DebugName, [&] { return Trace(d, plugin); });
            }
            Handle<RayTracingPipeline> Trace(const RayTracingPipelineDesc& d, const std::string* plugin)
            {
                if (s_PipelineDevice != Owner.get())
                    CheckPipelineThread();
                else if (!Player)
                    return std::make_shared<VKRayPipeline>(Owner, d);
                auto key = Detail::RayPipelineKey(d);
                auto& shard    = RayPipelines[std::hash<std::string> {}(key) % RayPipelines.size()];
                bool  hit      = false;
                auto  pipeline = shard.Get(
                    key,
                    [&] {
                        if (Player && !plugin)
                            ReportPipelineMiss("ray tracing", key, d.DebugName);
                        const auto start = Clock::now();
                        auto created = std::make_shared<VKRayPipeline>(Owner, d);
                        created->PluginOnly = plugin || PluginPipelineScope::Depth;
                        if (Player)
                            RayTime.Record(start);
                        Keep(created);
                        if (plugin && CheckingPackagedPipelines())
                            ReportPluginPipeline(*plugin, "ray tracing", key, d.DebugName);
                        return created;
                    },
                    &hit);
                if (hit)
                    ++Owner->RayCacheHits;
                if (FirstEngineUse(plugin, pipeline->PluginOnly))
                    ReportPipelineMiss("ray tracing", key, d.DebugName);
                return pipeline;
            }
            Handle<ShaderBindingTable> CreateShaderBindingTable(const Handle<RayTracingPipeline>& pipeline,
                                                                const ShaderBindingTableDesc& desc) override
            {
                Owner->CheckThread();
                return std::make_shared<VKShaderTable>(Owner, Cast<VKRayPipeline>(pipeline, Owner), desc);
            }
            bool SupportsCubeArrays() const override
            {
                return Owner->Native.CubeArrays;
            }
            RayTracingCapabilities GetRayTracingCapabilities() const override { return Owner->Native.Rays; }
            void ObserveFrameEnd(std::function<bool()> observe) override
            {
                Owner->CheckThread();
                Owner->FrameObservers.push_back(std::move(observe));
            }
            uint64_t GetRayTracingScratchBytes() const override
            {
                auto arena = Owner->Arena.lock();
                return arena && arena->Scratch ? arena->Scratch->Desc.Bytes : 0;
            }
            Handle<AccelerationStructure> CreateBottomLevel(const BottomLevelDesc& desc) override
            {
                return std::make_shared<VKStructure>(Owner, desc);
            }
            Handle<AccelerationStructure> CreateTopLevel(const TopLevelDesc& desc) override
            {
                Owner->CheckAllocation(VulkanTestProbes::Allocation::TopLevel);
                return std::make_shared<VKStructure>(Owner, desc);
            }
            Handle<Buffer> CreateBuffer(const BufferDesc& d) override
            {
                Owner->CheckThread();
                Owner->CheckAllocation(VulkanTestProbes::Allocation::Buffer);
                auto desc = d;
                if (Owner->Native.Rays.AccelerationStructures && desc.MeshBuffer &&
                    (Has(desc.Usage, BufferUsage::Vertex) || Has(desc.Usage, BufferUsage::Index)))
                    desc.Usage = desc.Usage | BufferUsage::AccelerationStructureInput;
                return std::make_shared<VKBuffer>(Owner, desc);
            }
            Handle<TimestampQueryPool> CreateTimestampQueryPool(uint32_t count) override
            {
                Owner->CheckThread();
                if (!Owner->Native.TimestampValidBits)
                    return {};
                return std::make_shared<VKQueries>(Owner, count);
            }
            bool SupportsSampleRateShading() const override
            {
                Owner->CheckThread();
                VkPhysicalDeviceFeatures features {};
                vkGetPhysicalDeviceFeatures(Owner->Native.Physical, &features);
                return features.sampleRateShading;
            }
            uint32_t GetSupportedSampleCounts(const TextureDesc& d) const override
            {
                Owner->CheckThread();
                return SupportedSamples(Owner->Native, d);
            }
            bool SupportsBlockCompressedTextures() const override { return Owner->Native.BlockCompression; }
            Handle<Texture> CreateTexture(const TextureDesc& d) override
            {
                Owner->CheckThread();
                Owner->CheckAllocation(VulkanTestProbes::Allocation::Texture);
                Require(d.Dimension != TextureDimension::CubeArray || SupportsCubeArrays(), "Cube arrays unavailable");
                ++Owner->TextureCreations;
                return std::make_shared<VKTexture>(Owner, d);
            }
            Handle<Sampler> CreateSampler(const SamplerDesc& d) override
            {
                Owner->CheckThread();
                return std::make_shared<VKSampler>(Owner, d);
            }
            void CheckPipelineThread() const
            {
                if (!Player || (s_PipelineDevice != Owner.get() && s_RecordingDevice != Owner.get()))
                    Owner->CheckThread();
            }
            Handle<Shader> CreateShader(const Kans::ShaderData& data) override
            {
                if (s_PipelineDevice != Owner.get())
                    CheckPipelineThread();
                if (!Player)
                    return std::make_shared<VKShader>(Owner, data);
                const auto      key   = ShaderProgramKey(data.Code);
                auto&           cache = Programs[std::hash<std::string> {}(key) % Programs.size()];
                const auto      start = Clock::now();
                std::lock_guard lock(cache.Mutex);
                ProgramWait.Record(start);
                auto& shader = cache.Entries[key];
                if (!shader)
                    shader = std::make_shared<VKShader>(Owner, data);
                return shader;
            }
            Handle<BindGroupLayout> CreateBindGroupLayout(const BindGroupLayoutDesc& desc) override
            {
                CheckPipelineThread();
                std::lock_guard lock(LayoutMutex);
                auto canonical = desc;
                std::sort(
                    canonical.Entries.begin(), canonical.Entries.end(), [](auto a, auto b) { return a.Slot < b.Slot; });
                std::string key(reinterpret_cast<const char*>(&canonical.Group), sizeof(canonical.Group));
                for (auto entry : canonical.Entries)
                {
                    key.append(reinterpret_cast<const char*>(&entry.Slot), sizeof(entry.Slot));
                    key.append(reinterpret_cast<const char*>(&entry.Type), sizeof(entry.Type));
                    key.append(reinterpret_cast<const char*>(&entry.BindlessCount), sizeof(entry.BindlessCount));
                    key.append(reinterpret_cast<const char*>(&entry.PartiallyBound), sizeof(entry.PartiallyBound));
                }
                if (auto layout = LayoutCache[key].lock())
                    return layout;
                auto layout      = std::make_shared<VKLayout>(Owner, std::move(canonical));
                LayoutCache[key] = layout;
                return layout;
            }
            Handle<BindGroup> CreateBindGroup(const BindGroupDesc& desc) override
            {
                auto&      lane  = Owner->RecordingDescriptors();
                const auto start = std::chrono::steady_clock::now();
                auto       group = std::make_shared<VKGroup>(Owner, desc);
                ++lane.Creations;
                lane.CreationNanoseconds += uint64_t(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start)
                        .count());
                return group;
            }
            uint32_t GetBindlessTextureLimit() const override { return Owner->Native.BindlessTextureLimit; }
            void     WriteBindlessTexture(const Handle<BindGroup>& group,
                                          uint32_t                 slot,
                                          uint32_t                 index,
                                          const Handle<Texture>&   image,
                                          const Handle<Sampler>&   sampler) override
            {
                Owner->CheckThread();
                const auto  native  = Cast<VKGroup>(group, Owner);
                const auto& entries = native->Desc.Layout->GetDesc().Entries;
                const auto  binding = std::find_if(
                    entries.begin(), entries.end(), [slot](const auto& entry) { return entry.Slot == slot; });
                Require(binding != entries.end() && index < binding->BindlessCount, "Invalid bindless texture slot");
                const auto texture  = Cast<VKTexture>(image, Owner);
                const auto sampling = Cast<VKSampler>(sampler, Owner);
                Require(texture->SampledView && texture->Desc.Dimension == TextureDimension::Texture2D &&
                            texture->Desc.Samples == 1 && texture->Desc.ArrayLayers == 1 &&
                            !Info(texture->Desc.PixelFormat).Depth() && texture->Desc.PixelFormat != Format::R32Uint &&
                            !sampling->Comparison,
                        "Bindless material textures must be sampled 2D colour textures");
                VkDescriptorImageInfo info {
                    sampling->Native, texture->SampledView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                VkWriteDescriptorSet write {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                write.dstSet          = native->Set->Native;
                write.dstBinding      = slot;
                write.dstArrayElement = index;
                write.descriptorCount = 1;
                write.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                write.pImageInfo      = &info;
                vkUpdateDescriptorSets(Owner->Native.Logical, 1, &write, 0, nullptr);
            }
            std::unordered_map<std::string, std::weak_ptr<VKLayout>> LayoutCache;
            std::array<PipelineShard<VKPipeline>, 64>                GraphicsPipelines;
            std::mutex                    PipelineMisses;
            std::map<std::string, PipelineDesc> PackagedGraphics;
            std::vector<const PipelineDesc*>    Background;

            // Resolve shader and layout identity during preparation. Only the expensive surface PSOs
            // wait for the first scene's actual draws. The device shard owns all compilation tickets.
            // Scripts can animate light bias and custom stencil. Share the native depth pipeline, keeping the
            // requested values on the draw handle for vkCmdSetDepthBias.
            std::string GraphicsKey(const PipelineDesc& desc,
                                    const std::vector<BindGroupLayoutDesc>* layouts = nullptr) const
            {
                if (Player && desc.ColorFormats.empty() && desc.HasDepthStencil)
                {
                    auto depth = desc;
                    depth.Rasterizer.DepthBiasConstant = depth.Rasterizer.DepthBiasSlope = 0;
                    depth.DepthStencil.Front.Reference = depth.DepthStencil.Back.Reference = 0;
                    return Detail::PipelineKey(depth, layouts);
                }
                return Detail::PipelineKey(desc, layouts);
            }

            void RegisterGraphics(const PipelineDesc& desc, bool stageSurface)
            {
                const bool defer = stageSurface || DeferPlayerGraphics(desc, desc.GroupLayouts.size());
                {
                    std::lock_guard lock(RetainMutex);
                    auto [record, added] = PackagedGraphics.emplace(GraphicsKey(desc), desc);
                    if (defer && added)
                        Background.push_back(&record->second);
                }
                if (!defer)
                    CreatePipeline(desc);
            }

            void CompileBackground(const PipelineDesc& desc)
            {
                try
                {
                    CreatePipeline(desc);
                }
                catch (const std::exception& error)
                {
                    ReportPipelineFailure(desc.DebugName, error.what());
                }
                catch (...)
                {
                    ReportPipelineFailure(desc.DebugName, "Unknown compilation error");
                }
            }

            void StartBackground(const std::shared_ptr<std::promise<void>>& finished)
            {
                // Keep the compiler pool free for foreground requests while playing.
                const PipelineDesc* desc;
                {
                    std::lock_guard lock(RetainMutex);
                    if (Background.empty())
                    {
                        finished->set_value();
                        return;
                    }
                    desc = Background.back();
                    Background.pop_back();
                }
                PipelineJob job([this, finished, desc] {
                    CompileBackground(*desc);
                    StartBackground(finished);
                    return Handle<Pipeline> {};
                });
                EnqueuePipeline(std::move(job));
            }

            void DrainBackground()
            {
                // After the final frame the check can compile unclaimed recipes in parallel.
                std::vector<const PipelineDesc*> pending;
                {
                    std::lock_guard lock(RetainMutex);
                    pending.swap(Background);
                }
                std::vector<std::future<Handle<Pipeline>>> jobs;
                for (const auto* desc : pending)
                {
                    PipelineJob job([this, desc] {
                        CompileBackground(*desc);
                        return Handle<Pipeline> {};
                    });
                    jobs.push_back(job.get_future());
                    EnqueuePipeline(std::move(job));
                }
                for (auto& job : jobs)
                    job.get();
            }
            Handle<Pipeline> CreatePipeline(const PipelineDesc& desc) override
            {
                const auto* plugin = Player ? PipelinePlugin(KANS_PIPELINE_CALLER) : nullptr;
                return Graphics(desc, plugin);
            }
            Handle<Pipeline> Graphics(const PipelineDesc& desc, const std::string* plugin)
            {
                return BuildPipeline(plugin, desc.DebugName, [&] { return GetGraphics(desc, plugin); });
            }
            Handle<Pipeline> GetGraphics(const PipelineDesc& desc, const std::string* plugin)
            {
                const auto lane = Player && s_PipelineDevice == Owner.get() ? 0u : Owner->RecordingLane();
                ValidatePipeline(Owner, desc);
                auto  key   = GraphicsKey(desc);
                auto& shard = GraphicsPipelines[std::hash<std::string> {}(key) % GraphicsPipelines.size()];
                const bool foreground = Player && s_PipelineDevice != Owner.get() && CheckingPackagedPipelines();
                const auto began = foreground ? Clock::now() : Clock::time_point {};
                const bool cold = foreground && !shard.Find(key);
                auto result = shard.Get(key, [&] {
                    const bool missing = Player && CheckingPackagedPipelines() && !PackagedGraphics.count(key) &&
                                         !IsDeferred(desc);
                    if (missing && !plugin)
                        ReportPipelineMiss("graphics", key, GraphicsDifference(desc, PackagedGraphics));
                    std::unique_lock compileLock(PipelineMisses, std::defer_lock);
                    if (lane && !Player)
                        compileLock.lock();
                    const auto start = Clock::now();
                    const bool dynamicDepth = Player && desc.ColorFormats.empty() && desc.HasDepthStencil;
                    auto pipeline = std::make_shared<VKPipeline>(Owner, desc, dynamicDepth);
                    pipeline->PluginOnly = plugin || PluginPipelineScope::Depth;
                    if (Player)
                        GraphicsTime.Record(start);
                    Keep(pipeline);
                    if (missing && plugin)
                        ReportPluginPipeline(*plugin, "graphics", key, desc.DebugName);
                    return pipeline;
                });
                if (cold)
                    Foreground.Record(began);
                if (FirstEngineUse(plugin, result->PluginOnly) && CheckingPackagedPipelines() &&
                    !PackagedGraphics.count(key) && !IsDeferred(desc))
                    ReportPipelineMiss("graphics", key, GraphicsDifference(desc, PackagedGraphics));
                if (result->DynamicDepth &&
                    (result->Desc.Rasterizer.DepthBiasConstant != desc.Rasterizer.DepthBiasConstant ||
                     result->Desc.Rasterizer.DepthBiasSlope != desc.Rasterizer.DepthBiasSlope ||
                     result->Desc.DepthStencil.Front.Reference != desc.DepthStencil.Front.Reference ||
                     result->Desc.DepthStencil.Back.Reference != desc.DepthStencil.Back.Reference))
                    return std::make_shared<VKPipeline>(std::move(result), desc);
                return result;
            }
            std::shared_future<Handle<Pipeline>> CompilePipeline(const PipelineDesc& desc) override
            {
                const auto* plugin = Player ? PipelinePlugin(KANS_PIPELINE_CALLER) : nullptr;
                return Compile(desc, plugin, Player);
            }
            std::shared_future<Handle<Pipeline>> Compile(const PipelineDesc& desc, const std::string* plugin, bool cached)
            {
                Owner->RecordingLane();
                // A prepared player pipeline is immediately usable even while other keys compile.
                // Do not enter PipelineShard::Get on the render thread for an unfinished key.
                if (cached && CheckingPackagedPipelines() && (plugin || !desc.ColorFormats.empty()) &&
                    std::all_of(desc.GroupLayouts.begin(), desc.GroupLayouts.end(), [](auto& layout) { return !!layout; }))
                {
                    const auto key = GraphicsKey(desc);
                    auto& shard = GraphicsPipelines[std::hash<std::string> {}(key) % GraphicsPipelines.size()];
                    if (auto pipeline = shard.Find(key))
                    {
                        std::promise<Handle<Pipeline>> ready;
                        if (desc.ColorFormats.empty() || (!plugin && pipeline->PluginOnly))
                            ready.set_value(Graphics(desc, plugin));
                        else
                            ready.set_value(std::move(pipeline));
                        return ready.get_future().share();
                    }
                }
                PipelineJob job([this, owner = Owner, desc, plugin, cached]() -> Handle<Pipeline> {
                    if (cached)
                        return Graphics(desc, plugin);
                    ValidatePipeline(owner, desc);
                    return std::make_shared<VKPipeline>(owner, desc);
                });
                auto result = job.get_future().share();
                EnqueuePipeline(std::move(job), cached);
                return result;
            }
            void EnqueuePipeline(PipelineJob job, bool urgent = false)
            {
                {
                    std::lock_guard lock(PipelineQueueMutex);
                    if (StopPipelines)
                        return;
                    const auto      workers = Player ? (std::max)(2u, std::thread::hardware_concurrency()) : 2u;
                    while (PipelineWorkers.size() < workers)
                        PipelineWorkers.emplace_back([this] { CompilePipelines(); });
                    if (urgent)
                        PipelineQueue.push_front(std::move(job));
                    else
                        PipelineQueue.push_back(std::move(job));
                    ++LoadCounters::Queued;
                    if (OffscreenSession::Current) ++OffscreenSession::Current->Compiling;
                }
                PipelineQueued.notify_one();
            }
            Handle<CommandList>     CreateCommandList() override
            {
                return std::make_shared<Commands>(Owner);
            }
            void Upload(const std::vector<InitialUpload>& copies)
            {
                KANS_PROFILE_SCOPE("Submit initial resource uploads");
                LoadCounters::Uploaded += copies.size();
                Owner->CheckThread();
                if (copies.empty())
                    return;
                auto  acquire = std::make_shared<Commands>(Owner);
                auto& context = Owner->Native;
                if (!context.TransferQueue)
                {
                    for (const auto& copy : copies)
                        if (copy.TextureTarget)
                            acquire->CopyBufferToTexture(copy.Staging, 0, copy.TextureTarget, copy.Subresource);
                        else
                            acquire->CopyBuffer(
                                copy.Staging, 0, copy.BufferTarget, 0, copy.BufferTarget->GetDesc().Bytes);
                    Submit(acquire);
                    return;
                }
                if (!Owner->UploadPool)
                {
                    VkSemaphoreTypeCreateInfo timeline {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
                    timeline.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
                    VkSemaphoreCreateInfo   semaphore {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &timeline};
                    VkCommandPoolCreateInfo pool {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
                    pool.queueFamilyIndex    = context.TransferFamily;
                    VkCommandPool nativePool = VK_NULL_HANDLE;
                    Check(vkCreateCommandPool(context.Logical, &pool, nullptr, &nativePool));
                    const auto result = vkCreateSemaphore(context.Logical, &semaphore, nullptr, &Owner->UploadTimeline);
                    if (result != VK_SUCCESS)
                    {
                        vkDestroyCommandPool(context.Logical, nativePool, nullptr);
                        Check(result);
                    }
                    Owner->UploadPool = nativePool;
                }
                const bool                          dedicated = context.TransferFamily != context.QueueFamily;
                const auto                          from = dedicated ? context.TransferFamily : VK_QUEUE_FAMILY_IGNORED;
                const auto                          to   = dedicated ? context.QueueFamily : VK_QUEUE_FAMILY_IGNORED;
                std::vector<VkImageMemoryBarrier2>  images;
                std::vector<VkBufferMemoryBarrier2> buffers;
                std::vector<Access*>                written;
                VkCommandBufferAllocateInfo         allocation {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
                allocation.commandPool        = Owner->UploadPool;
                allocation.commandBufferCount = 1;
                VkCommandBuffer commands      = VK_NULL_HANDLE;
                Check(vkAllocateCommandBuffers(context.Logical, &allocation, &commands));
                try
                {
                    VkCommandBufferBeginInfo begin {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                    Check(vkBeginCommandBuffer(commands, &begin));
                    for (const auto& copy : copies)
                    {
                        auto staging = Cast<VKBuffer>(copy.Staging, Owner);
                        Require(Has(staging->Desc.Usage, BufferUsage::CopySource) &&
                                    staging->Desc.Memory == MemoryUsage::Upload,
                                "Initial transfers require an upload buffer");
                        acquire->Retain(staging);
                        if (copy.TextureTarget)
                        {
                            auto       target = Cast<VKTexture>(copy.TextureTarget, Owner);
                            const auto sub    = copy.Subresource;
                            const auto index  = target->Index(sub);
                            Range(staging->Desc.Bytes, 0, TextureBytes(target->Desc, sub));
                            Require(target->Last.at(index).Layout == VK_IMAGE_LAYOUT_UNDEFINED &&
                                        target->Desc.Samples == 1 &&
                                        Has(target->Desc.Usage, TextureUsage::CopyDestination) &&
                                        Info(target->Desc.PixelFormat).Aspects == VK_IMAGE_ASPECT_COLOR_BIT,
                                    "Initial transfers require an unused color subresource");
                            acquire->Retain(target);
                            VkImageMemoryBarrier2 barrier {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
                            barrier.dstStageMask        = VK_PIPELINE_STAGE_2_COPY_BIT;
                            barrier.dstAccessMask       = VK_ACCESS_2_TRANSFER_WRITE_BIT;
                            barrier.oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED;
                            barrier.newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                            barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                            barrier.image                                             = target->Native;
                            barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, sub.Mip, 1, sub.Face, 1};
                            VkDependencyInfo dependency {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                            dependency.imageMemoryBarrierCount = 1;
                            dependency.pImageMemoryBarriers    = &barrier;
                            vkCmdPipelineBarrier2(commands, &dependency);
                            VkBufferImageCopy region {};
                            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, sub.Mip, sub.Face, 1};
                            region.imageExtent      = {Width(target->Desc, sub.Mip), Height(target->Desc, sub.Mip), 1};
                            vkCmdCopyBufferToImage(
                                commands, staging->Native, target->Native, barrier.newLayout, 1, &region);
                            barrier.srcStageMask  = VK_PIPELINE_STAGE_2_COPY_BIT;
                            barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
                            barrier.dstStageMask = barrier.dstAccessMask = 0;
                            barrier.oldLayout                            = barrier.newLayout;
                            barrier.srcQueueFamilyIndex                  = from;
                            barrier.dstQueueFamilyIndex                  = to;
                            images.push_back(barrier);
                            written.push_back(&target->Last[index]);
                            written.push_back(&target->Writer[index]);
                        }
                        else
                        {
                            auto target = Cast<VKBuffer>(copy.BufferTarget, Owner);
                            Require(target->Last.Stage == 0 && Has(target->Desc.Usage, BufferUsage::CopyDestination),
                                    "Initial transfers require an unused destination buffer");
                            Range(staging->Desc.Bytes, 0, target->Desc.Bytes);
                            acquire->Retain(target);
                            VkBufferCopy region {0, 0, target->Desc.Bytes};
                            vkCmdCopyBuffer(commands, staging->Native, target->Native, 1, &region);
                            VkBufferMemoryBarrier2 barrier {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
                            barrier.srcStageMask        = VK_PIPELINE_STAGE_2_COPY_BIT;
                            barrier.srcAccessMask       = VK_ACCESS_2_TRANSFER_WRITE_BIT;
                            barrier.srcQueueFamilyIndex = from;
                            barrier.dstQueueFamilyIndex = to;
                            barrier.buffer              = target->Native;
                            barrier.size                = VK_WHOLE_SIZE;
                            buffers.push_back(barrier);
                            written.push_back(&target->Last);
                            written.push_back(&target->Writer);
                        }
                    }
                    VkDependencyInfo release {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                    release.bufferMemoryBarrierCount = uint32_t(buffers.size());
                    release.pBufferMemoryBarriers    = buffers.data();
                    release.imageMemoryBarrierCount  = uint32_t(images.size());
                    release.pImageMemoryBarriers     = images.data();
                    if (Owner->Barriers)
                        Owner->Barriers(buffers, images);
                    vkCmdPipelineBarrier2(commands, &release);
                    Check(vkEndCommandBuffer(commands));
                    const auto acquireAccess = [](auto& barrier) {
                        barrier.srcStageMask = barrier.srcAccessMask = 0;
                        barrier.dstStageMask                         = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                        barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
                    };
                    for (auto& barrier : buffers)
                        acquireAccess(barrier);
                    for (auto& barrier : images)
                        acquireAccess(barrier);
                    acquire->RecordBarrierCommand(
                        [buffers = std::move(buffers), images = std::move(images)](Execution& e) {
                            VkDependencyInfo dependency {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                            dependency.bufferMemoryBarrierCount = uint32_t(buffers.size());
                            dependency.pBufferMemoryBarriers    = buffers.data();
                            dependency.imageMemoryBarrierCount  = uint32_t(images.size());
                            dependency.pImageMemoryBarriers     = images.data();
                            if (e.Owner->Barriers)
                                e.Owner->Barriers(buffers, images);
                            vkCmdPipelineBarrier2(e.Native, &dependency);
                        });
                    Owner->SubmitPending();
                    const auto value = ++Owner->UploadValue;
                    Owner->SubmittedUploads.push_back({value, commands, acquire});
                    VkCommandBufferSubmitInfo list {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
                    list.commandBuffer = commands;
                    VkSemaphoreSubmitInfo signal {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
                    signal.semaphore = Owner->UploadTimeline;
                    signal.value     = value;
                    signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                    VkSubmitInfo2 submission {VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
                    submission.commandBufferInfoCount = submission.signalSemaphoreInfoCount = 1;
                    submission.pCommandBufferInfos                                          = &list;
                    submission.pSignalSemaphoreInfos                                        = &signal;
                    if (Owner->UploadObserver)
                        Owner->UploadObserver(context.TransferFamily, context.QueueFamily, submission);
                    const auto result = vkQueueSubmit2(context.TransferQueue, 1, &submission, VK_NULL_HANDLE);
                    if (result != VK_SUCCESS)
                    {
                        Owner->SubmittedUploads.pop_back();
                        Check(result);
                    }
                    commands = VK_NULL_HANDLE;
                    ++context.QueueSubmits;
                    context.TrackSubmit({VK_NULL_HANDLE, VK_NULL_HANDLE, 0, fmt::format("upload {}", value)});
                    Owner->UploadWait = value;
                    for (auto* access : written)
                        *access = TransferWrite;
                    Submit(acquire);
                }
                catch (...)
                {
                    if (commands)
                        vkFreeCommandBuffers(context.Logical, Owner->UploadPool, 1, &commands);
                    throw;
                }
            }
            void BeginFrame() override
            {
                Owner->CheckThread();
                Owner->CheckQueue();
                Require(!Owner->InFrame, "Frame is already active");
                if (Owner->UsesFrameSlots())
                    Owner->PrepareFrameSlot();
                else
                {
                    Owner->UpdateMemoryBudget();
                    auto& frame = Owner->Frames[Owner->FrameIndex];
                    Owner->Native.WaitFence(frame.Fence);
                }
                Owner->InFrame = true;
            }
            void Submit(const Handle<CommandList>& commands) override { SubmitCommands(commands, nullptr, false); }
            void SubmitCommands(const Handle<CommandList>& commands, const char* name, bool graph)
            {
                Owner->CheckThread();
                auto list = std::dynamic_pointer_cast<Commands>(commands);
                Require(list && list->Owner == Owner && !list->Sealed && !list->Rendering,
                        "Invalid command submission");
                list->PublishBufferWrites();
                list->Sealed = true;
                Owner->Submitted.push_back(list);
                Execution execution(Owner, name, list->RecordingLane);
#ifdef TRACY_ENABLE
                std::optional<GpuPassZone> zone;
#endif
                try
                {
#ifdef TRACY_ENABLE
                    if (name &&
                        Owner->Native.PrepareProfiler(Owner->ForceTracyRecording, [&] { Owner->SubmitPending(); }))
                        zone.emplace(Owner->Native.TracyQueue, execution.Native);
#endif
                    list->Replay(execution);
#ifdef TRACY_ENABLE
                    if (zone)
                    {
                        execution.FlushBarriers();
                        zone->End(execution.Native);
                    }
#endif
                    KANS_FRAME_STAT(execution.PublishCounters();)
                    execution.Queue();
                    if (!graph || !Owner->InFrame)
                        Owner->SubmitPending();
#ifdef TRACY_ENABLE
                    if (zone)
                    {
                        ++Owner->TracyPassZones;
                        if (KANS_PROFILE_CONNECTED() &&
                            Owner->Native.TracyConnection == tracy::GetProfiler().ConnectionId())
                            zone->Publish(name);
                    }
#endif
                    list->Temporary = std::move(execution.Temporary);
                }
                catch (...)
                {
#ifdef TRACY_ENABLE
                    if (zone)
                        Owner->Native.TracyQueriesAbandoned = true;
#endif
                    // A packed transfer may already have submitted a prefix.
                    // Keep every staging allocation alive until explicit retirement.
                    list->Temporary = std::move(execution.Temporary);
                    throw;
                }
            }
            void SubmitGraphBatch(const std::vector<GraphCommandList>& passes, ParallelFor& workers)
            {
                Owner->CheckThread();
                Owner->CheckQueue();
                auto serial = [&](const GraphCommandList& pass) { SubmitCommands(pass.Commands, pass.Name, true); };
#ifdef TRACY_ENABLE
                // Tracy's Vulkan timestamps use a queue-ordered query ring and may flush the queue.
                if (Owner->ForceTracyRecording || KANS_PROFILE_CONNECTED())
                {
                    for (const auto& pass : passes)
                        serial(pass);
                    return;
                }
#endif
                auto compatible = [](const GraphCommandList& pass) {
                    return !static_cast<const Commands&>(*pass.Commands).RequiresSynchronousTransfer;
                };
                for (const auto& pass : passes)
                {
                    const auto list = std::dynamic_pointer_cast<Commands>(pass.Commands);
                    Require(list && list->Owner == Owner && !list->Sealed && !list->Rendering,
                            "Invalid graph command submission");
                    list->PublishBufferWrites();
                }
                auto first = passes.begin();
                while (first != passes.end())
                {
                    const auto last = std::find_if_not(first, passes.end(), compatible);
                    if (first == last)
                    {
                        serial(*first++);
                        continue;
                    }
                    if (std::count_if(first, last, [](const auto& pass) { return pass.EncodeOnWorker; }) >= 2)
                        EncodeGraphBatch(&*first, size_t(last - first), workers);
                    else
                        std::for_each(first, last, serial);
                    first = last;
                }
            }
            void EncodeGraphBatch(const GraphCommandList* passes, size_t count, ParallelFor& workers)
            {
                struct Job
                {
                    BarrierPlan        Plan;
                    VkCommandBuffer    Native = VK_NULL_HANDLE;
                    std::exception_ptr Error;
                    KANS_FRAME_STAT(DeviceFrameCounters Counters {};)
                };
                std::vector<Job> jobs(count);
                BarrierHistory   history;
                {
                    KANS_PROFILE_SCOPE("FrameGraph plan Vulkan barriers");
                    for (size_t i = 0; i < count; ++i)
                    {
                        Execution planning(Owner, jobs[i].Plan, history);
                        static_cast<const Commands&>(*passes[i].Commands).PlanBarriers(planning);
                    }
                }
                struct Batch
                {
                    const std::shared_ptr<State>& Owner;
                    State::Frame&                 Frame;
                    const GraphCommandList*       Passes;
                    std::vector<Job>&             Jobs;
                    std::vector<size_t>           WorkerPasses;
                    size_t                        Lanes = 0;

                    void Encode(size_t i, unsigned lane) const
                    {
                        auto&       job  = Jobs[i];
                        const auto& pass = Passes[i];
                        try
                        {
                            KANS_PROFILE_SCOPE("FrameGraph encode pass");
                            if (pass.Name)
                            {
                                KANS_PROFILE_TEXT(pass.Name, std::strlen(pass.Name));
                            }
                            Execution encoding(Owner, Frame.Pools[lane], pass.Name, &job.Plan);
                            static_cast<const Commands&>(*pass.Commands).Replay(encoding);
                            encoding.End();
                            Require(encoding.BatchIndex == job.Plan.Batches.size() &&
                                        encoding.FlushIndex == job.Plan.Flushes,
                                    "Vulkan barrier plan does not match the command stream");
                            job.Native = encoding.Native;
                            KANS_FRAME_STAT(job.Counters = encoding.Counters;)
                        }
                        catch (...)
                        {
                            job.Error = std::current_exception();
                        }
                    }
                } batch {Owner, Owner->Current(), passes, jobs, {}};
                for (size_t i = 0; i < count; ++i)
                {
                    if (passes[i].EncodeOnWorker)
                        batch.WorkerPasses.push_back(i);
                    else
                        batch.Encode(i, 0);
                }
                batch.Lanes = (std::min)(batch.WorkerPasses.size(), size_t(workers.Workers()));
                {
                    KANS_PROFILE_SCOPE("FrameGraph dispatch encoding");
                    workers.Run(
                        batch.Lanes,
                        &batch,
                        [](void* context, size_t lane) {
                            const auto& batch = *static_cast<const Batch*>(context);
                            for (size_t i = lane; i < batch.WorkerPasses.size(); i += batch.Lanes)
                                batch.Encode(batch.WorkerPasses[i], ParallelFor::WorkerIndex() + 1);
                        },
                        true);
                }
                size_t names = Owner->PendingPassNames.size();
                for (size_t i = 0; i < jobs.size(); ++i)
                {
                    if (jobs[i].Error)
                        std::rethrow_exception(jobs[i].Error);
                    if (passes[i].Name)
                        names += std::strlen(passes[i].Name) + 2;
                    if (Owner->Barriers)
                    {
                        const auto& plan    = jobs[i].Plan;
                        size_t      buffers = 0, images = 0;
                        for (const auto& batch : plan.Batches)
                        {
                            Owner->Barriers({plan.Buffers.begin() + buffers, plan.Buffers.begin() + batch.BufferEnd},
                                            {plan.Images.begin() + images, plan.Images.begin() + batch.ImageEnd});
                            buffers = batch.BufferEnd;
                            images  = batch.ImageEnd;
                        }
                    }
                }
                Owner->Submitted.reserve(Owner->Submitted.size() + count);
                Owner->PendingCommands.reserve(Owner->PendingCommands.size() + count);
                Owner->PendingPassNames.reserve(names);
                history.Entries.clear();
                for (size_t i = 0; i < jobs.size(); ++i)
                {
                    const auto& pass = passes[i];
                    auto        list = std::static_pointer_cast<Commands>(pass.Commands);
                    list->Sealed     = true;
                    Owner->Submitted.push_back(std::move(list));
                    Owner->QueueCommand(jobs[i].Native, pass.Name ? pass.Name : "");
                    if (pass.EncodedOnWorker)
                        *pass.EncodedOnWorker = pass.EncodeOnWorker;
                    KANS_FRAME_STAT(auto& total = Owner->Native.FrameCounters;
                                    total.PipelineBinds += jobs[i].Counters.PipelineBinds;
                                    total.DescriptorSetBinds += jobs[i].Counters.DescriptorSetBinds;
                                    total.Builds += jobs[i].Counters.Builds;
                                    total.Updates += jobs[i].Counters.Updates;
                                    total.TrianglesBuilt += jobs[i].Counters.TrianglesBuilt;
                                    total.Compactions += jobs[i].Counters.Compactions;
                                    total.TextureUploads += jobs[i].Counters.TextureUploads;
                                    total.TextureUploadBytes += jobs[i].Counters.TextureUploadBytes;)
                    if (!Owner->InFrame)
                        Owner->SubmitPending();
                }
            }
            void EndFrame() override
            {
                Owner->CheckThread();
                Require(Owner->InFrame, "No active frame");
                Owner->CheckQueue();
                if (Owner->UsesFrameSlots())
                {
                    Owner->InFrame = false;
                    if (Owner->Native.Options.AsynchronousHeadlessFrames)
                        Owner->FinishFrameSlot(Owner);
                    return;
                }
#ifdef TRACY_ENABLE
                Owner->CollectProfiler(Owner);
#endif
                auto& frame = Owner->Frames[Owner->FrameIndex];
                Check(vkResetFences(Owner->Native.Logical, 1, &frame.Fence));
                Owner->SubmitPending(frame.Fence);
                Owner->Native.WaitFence(frame.Fence);
                Owner->Retire();
                Owner->NotifyFrameEnd();
                Owner->InFrame    = false;
                Owner->FrameIndex = (Owner->FrameIndex + 1) % Desc.FramesInFlight;
            }
            void WaitIdle() override
            {
                Owner->CheckThread();
                ++Owner->WaitIdleCalls;
                Owner->SubmitPending();
                KANS_PROFILE_SCOPE("Vulkan device idle wait");
                Check(vkDeviceWaitIdle(Owner->Native.Logical));
                Owner->Native.PendingSubmits.clear();
                Owner->Retire();
            }
            uintptr_t GetImGuiTextureID(const Handle<Texture>& texture, const SamplerDesc* sampling) const override
            {
                Owner->CheckThread();
                auto image = Cast<VKTexture>(texture, Owner);
                Require(image->SampledView && image->Desc.Dimension == TextureDimension::Texture2D &&
                            image->Desc.ArrayLayers == 1 && image->Desc.Samples == 1 &&
                            !Info(image->Desc.PixelFormat).Depth(),
                        "ImGui requires a sampled 2D colour texture");
                SamplerDesc desc = sampling ? *sampling : SamplerDesc {};
                auto        same = [&](const auto& view) {
                    const auto& d = view.Desc;
                    return d.Min == desc.Min && d.Mag == desc.Mag && d.Mip == desc.Mip && d.U == desc.U &&
                           d.V == desc.V && d.W == desc.W && d.MinLod == desc.MinLod && d.MaxLod == desc.MaxLod &&
                           d.CompareEnabled == desc.CompareEnabled && d.Compare == desc.Compare;
                };
                auto found = std::find_if(image->UIViews.begin(), image->UIViews.end(), same);
                if (found == image->UIViews.end())
                {
                    auto sampler     = std::make_shared<VKSampler>(Owner, desc);
                    auto [pool, set] = Owner->AllocateSet(Owner->UITextureLayout);
                    VkDescriptorImageInfo info {
                        sampler->Native, image->SampledView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                    VkWriteDescriptorSet write {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                    write.dstSet          = set;
                    write.descriptorCount = 1;
                    write.descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
                    write.pImageInfo      = &info;
                    vkUpdateDescriptorSets(Owner->Native.Logical, 1, &write, 0, nullptr);
                    auto [samplerPool, samplerSet] = Owner->AllocateSet(Owner->UISamplerLayout);
                    write.dstSet                   = samplerSet;
                    write.descriptorType           = VK_DESCRIPTOR_TYPE_SAMPLER;
                    vkUpdateDescriptorSets(Owner->Native.Logical, 1, &write, 0, nullptr);
                    image->UIViews.push_back({desc, sampler, set, samplerSet});
                    auto previous        = std::move(image->Memory.Delete);
                    image->Memory.Delete = [previous = std::move(previous),
                                            device      = Owner->Native.Logical,
                                            pool        = pool,
                                            set         = set,
                                            samplerPool = samplerPool,
                                            samplerSet  = samplerSet] {
                        vkFreeDescriptorSets(device, pool, 1, &set);
                        vkFreeDescriptorSets(device, samplerPool, 1, &samplerSet);
                        previous();
                    };
                    found                                               = image->UIViews.end() - 1;
                    Owner->UITextures[reinterpret_cast<uintptr_t>(set)] = image;
                }
                RetainImGuiTexture(texture);
                return reinterpret_cast<uintptr_t>(found->Set);
            }
        };
    } // namespace

    bool SupportsGraphRecording(const Device& device)
    {
        auto* vulkan = dynamic_cast<const VKDevice*>(&device);
        if (vulkan)
            vulkan->GetState().CheckThread();
        return vulkan != nullptr;
    }

    void RecordGraphCommands(Device& device, unsigned worker, void* context, void (*record)(void*))
    {
        auto& state = dynamic_cast<VKDevice&>(device).GetState();
        Require(worker < MaxGraphRecordingWorkers && !s_RecordingDevice && std::this_thread::get_id() != state.Thread,
                "Invalid graph recording worker");
        struct Scope
        {
            Scope(const State& state, unsigned worker)
            {
                s_RecordingDevice = &state;
                s_RecordingLane   = worker + 1;
            }
            ~Scope()
            {
                s_RecordingDevice = nullptr;
                s_RecordingLane   = 0;
            }
        } scope {state, worker};
        record(context);
    }

    void QueueGraphCommands(Device& device, const Handle<CommandList>& commands, const char* passName)
    {
        if (auto* vulkan = dynamic_cast<VKDevice*>(&device))
            vulkan->SubmitCommands(commands, passName, true);
        else
            device.Submit(commands);
    }

    void QueueGraphCommands(Device& device, const std::vector<GraphCommandList>& passes, ParallelFor& workers)
    {
        dynamic_cast<VKDevice&>(device).SubmitGraphBatch(passes, workers);
    }
    const VulkanDetail::Context& GetVulkanContext(Device& device)
    {
        auto& vulkan = dynamic_cast<VKDevice&>(device);
        vulkan.GetState().CheckThread();
        return vulkan.GetContext();
    }
    uint64_t GetVulkanQueueSubmits(const Device& device)
    {
        const auto& state = dynamic_cast<const VKDevice&>(device).GetState();
        state.CheckThread();
        return state.Native.QueueSubmits;
    }
    void SubmitVulkanInitialUploads(Device& device, const std::vector<InitialUpload>& copies)
    {
        dynamic_cast<VKDevice&>(device).Upload(copies);
    }
    void FlushVulkanPendingCommands(Device& device)
    {
        auto owner = dynamic_cast<VKDevice&>(device).GetOwner();
        owner->CheckThread();
        owner->SubmitPending();
    }
    double PrepareVulkanHeadlessFrame(Device& device)
    {
        const auto owner = dynamic_cast<VKDevice&>(device).GetOwner();
        owner->CheckQueue();
        Require(owner->Native.Options.AsynchronousHeadlessFrames && !owner->InFrame,
                "Preparing a headless slot requires a headless frame device between frames");
        return owner->PrepareFrameSlot(true);
    }
    void BeginVulkanDeviceWindowFrame(Device& device)
    {
        dynamic_cast<VKDevice&>(device).GetOwner()->PrepareFrameSlot();
    }
    void FinishVulkanDeviceWindowFrame(Device& device)
    {
        const auto owner = dynamic_cast<VKDevice&>(device).GetOwner();
        owner->FinishFrameSlot(owner);
    }
    Handle<Texture> RenderVulkanImGuiOffscreen(Device& device, ImDrawData* data, VkRenderPass pass)
    {
        auto        owner = dynamic_cast<VKDevice&>(device).GetOwner();
        TextureDesc desc;
        desc.Width                    = uint32_t(data->DisplaySize.x * data->FramebufferScale.x);
        desc.Height                   = uint32_t(data->DisplaySize.y * data->FramebufferScale.y);
        desc.Usage                    = TextureUsage::RenderTarget | TextureUsage::Sampled | TextureUsage::CopySource;
        auto                    image = std::make_shared<VKTexture>(owner, desc);
        VkFramebuffer           framebuffer;
        VkFramebufferCreateInfo create {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        create.renderPass      = pass;
        create.attachmentCount = 1;
        create.pAttachments    = &image->Views[0];
        create.width           = desc.Width;
        create.height          = desc.Height;
        create.layers          = 1;
        Check(vkCreateFramebuffer(owner->Native.Logical, &create, nullptr, &framebuffer));
        auto previous        = std::move(image->Memory.Delete);
        image->Memory.Delete = [previous = std::move(previous), logical = owner->Native.Logical, framebuffer] {
            vkDestroyFramebuffer(logical, framebuffer, nullptr);
            previous();
        };
        Execution execution(owner);
        execution.Use(*image,
                      {},
                      {VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                       VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                       VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL});
        execution.FlushBarriers();
        VkClearValue clear {};
        clear.color.float32[3] = 1;
        VkRenderPassBeginInfo begin {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        begin.renderPass        = pass;
        begin.framebuffer       = framebuffer;
        begin.renderArea.extent = {desc.Width, desc.Height};
        begin.clearValueCount   = 1;
        begin.pClearValues      = &clear;
        vkCmdBeginRenderPass(execution.Native, &begin, VK_SUBPASS_CONTENTS_INLINE);
        FlipVulkanImGuiRenderTargetUVs(device, data);
        ImGui_ImplVulkan_RenderDrawData(data, execution.Native);
        FlipVulkanImGuiRenderTargetUVs(device, data);
        vkCmdEndRenderPass(execution.Native);
        execution.Submit();
        auto retained = std::make_shared<Commands>(owner);
        retained->Temporary.push_back(image);
        owner->Submitted.push_back(retained);
        return image;
    }
    void FlipVulkanImGuiRenderTargetUVs(Device& device, ImDrawData* data)
    {
        auto owner = dynamic_cast<VKDevice&>(device).GetOwner();
        for (int i = 0; i < data->CmdListsCount; ++i)
        {
            auto*              list = data->CmdLists[i];
            std::set<unsigned> flipped;
            for (const auto& command : list->CmdBuffer)
            {
                if (command.UserCallback)
                    continue;
                auto found = owner->UITextures.find(static_cast<uintptr_t>(command.GetTexID()));
                if (found == owner->UITextures.end())
                    continue;
                auto image = found->second.lock();
                if (!image || !Has(image->Desc.Usage, TextureUsage::RenderTarget))
                    continue;
                for (unsigned index = 0; index < command.ElemCount; ++index)
                {
                    unsigned vertex = command.VtxOffset + list->IdxBuffer[command.IdxOffset + index];
                    if (flipped.insert(vertex).second)
                        list->VtxBuffer[vertex].uv.y = 1 - list->VtxBuffer[vertex].uv.y;
                }
            }
        }
    }
    namespace
    {
        // The stock 1.92 backend binds images at set 0 and samplers at set 1.
        // Insert callbacks at draw boundaries so existing Image/AddImage callers retain
        // their RHI sampler (including mip and address modes), then restore font filtering.
        void SetImGuiSampler(const ImDrawList* list, const ImDrawCmd* command)
        {
            if (!command->UserCallbackData)
            {
                ImGui::GetPlatformIO().DrawCallback_SetSamplerLinear(list, command);
                return;
            }
            auto* render = static_cast<ImGui_ImplVulkan_RenderState*>(ImGui::GetPlatformIO().Renderer_RenderState);
            auto  set    = reinterpret_cast<VkDescriptorSet>(command->UserCallbackData);
            vkCmdBindDescriptorSets(
                render->CommandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, render->PipelineLayout, 1, 1, &set, 0, nullptr);
        }
    } // namespace
    void PrepareVulkanImGuiTextures(Device& device, ImDrawData* data)
    {
        auto owner = dynamic_cast<VKDevice&>(device).GetOwner();
        // Resolve dynamic atlas references before inspecting draw-command texture IDs.
        if (data->Textures)
            for (auto* texture : *data->Textures)
                if (texture->Status != ImTextureStatus_OK)
                {
                    // The ImGui backend submits and waits while uploading the atlas.
                    owner->SubmitPending();
                    ImGui_ImplVulkan_UpdateTexture(texture);
                }
        Execution           execution(owner);
        std::set<uintptr_t> seen;
        for (int i = 0; i < data->CmdListsCount; ++i)
            for (const auto& command : data->CmdLists[i]->CmdBuffer)
            {
                if (command.UserCallback)
                    continue;
                auto id = static_cast<uintptr_t>(command.GetTexID());
                if (!seen.insert(id).second)
                    continue;
                auto found = owner->UITextures.find(id);
                if (found == owner->UITextures.end())
                    continue; // ImGui-owned font descriptor.
                auto image = found->second.lock();
                Require(bool(image), "Expired ImGui texture ID");
                RetainImGuiTexture(image);
                for (uint32_t mip = 0; mip < image->Desc.MipLevels; ++mip)
                    execution.Use(*image,
                                  {mip, 0},
                                  {VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                   VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
            }
        execution.Queue();
        for (auto* list : data->CmdLists)
        {
            // A viewport may be prepared more than once by a caller.
            if (std::any_of(list->CmdBuffer.begin(), list->CmdBuffer.end(), [](const ImDrawCmd& cmd) {
                    return cmd.UserCallback == SetImGuiSampler;
                }))
                continue;
            ImVector<ImDrawCmd> commands;
            commands.reserve(list->CmdBuffer.Size * 2);
            // Sampler state survives between draw lists; establish it at each list start.
            bool customSampler = true;
            for (const auto& command : list->CmdBuffer)
            {
                if (!command.UserCallback && command.ElemCount)
                {
                    // A failed first view resize has no image yet. Keep its placeholder and other UI draws.
                    if (command.GetTexID() == ImTextureID_Invalid)
                        continue;
                    VkDescriptorSet sampler = VK_NULL_HANDLE;
                    auto            found   = owner->UITextures.find(static_cast<uintptr_t>(command.GetTexID()));
                    if (found != owner->UITextures.end())
                        if (auto image = found->second.lock())
                            for (const auto& view : image->UIViews)
                                if (reinterpret_cast<uintptr_t>(view.Set) == command.GetTexID())
                                    sampler = view.SamplerSet;
                    if (sampler || customSampler)
                    {
                        ImDrawCmd callback;
                        callback.UserCallback     = SetImGuiSampler;
                        callback.UserCallbackData = reinterpret_cast<void*>(sampler);
                        commands.push_back(callback);
                    }
                    customSampler = sampler != VK_NULL_HANDLE;
                }
                else if (command.UserCallback)
                {
                    // Callbacks may reset render state; rebind on the next image draw.
                    customSampler = true;
                }
                commands.push_back(command);
            }
            list->CmdBuffer.swap(commands);
        }
    }
    static VkPhysicalDeviceDriverProperties ReadDriverProperties(VkPhysicalDevice physical)
    {
        VkPhysicalDeviceDriverProperties driver {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2      properties {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &driver};
        vkGetPhysicalDeviceProperties2(physical, &properties);
        return driver;
    }
    VulkanDeviceIdentity GetVulkanDeviceIdentity(const Device& device)
    {
        const auto& native = dynamic_cast<const VKDevice&>(device).GetContext();
        const auto  driver = ReadDriverProperties(native.Physical);
        const auto  api    = native.Properties.apiVersion;
        return {native.Properties.deviceName,
                std::string(driver.driverName) + " " + driver.driverInfo + " (" +
                    std::to_string(native.Properties.driverVersion) + ")",
                std::to_string(VK_API_VERSION_MAJOR(api)) + "." + std::to_string(VK_API_VERSION_MINOR(api)) + "." +
                    std::to_string(VK_API_VERSION_PATCH(api)),
                native.Options.Validation, native.SelectionReason};
    }
    std::unique_ptr<Device> CreateVulkanWindowDevice(Window& window, const DeviceDesc& desc)
    {
        VulkanDeviceOptions options;
        options.NativeWindow             = window.GetNativeWindow();
        options.AsynchronousWindowFrames = true;
        const char* force                = std::getenv("KANS_VULKAN_REQUIRE_CPU");
        options.RequireCpuDevice         = force && std::strcmp(force, "1") == 0;
#if defined(KS_DEBUG) || !defined(NDEBUG)
        options.Validation                = true;
        options.SynchronizationValidation = true;
#endif
        return std::make_unique<VKDevice>(desc, options, StartupEvents::Current() == &window ? &window : nullptr);
    }
    void ConfigurePlayerCache(const std::filesystem::path& directory, const std::string& identity)
    {
        PlayerDirectory = directory;
        PlayerIdentity  = directory.empty() ? std::string {} : ComputeContentDigest(identity.data(), identity.size());
    }

    void RegisterPlayerGraphics(Device& device, const PipelineDesc& desc, bool stageSurface)
    {
        dynamic_cast<VKDevice&>(device).RegisterGraphics(desc, stageSurface);
    }
    void RegisterPlayerRecipe(Device& device, const PipelineDesc& desc, std::vector<BindGroupLayoutDesc> layouts,
                              const std::string& program)
    {
        auto& native = dynamic_cast<VKDevice&>(device);
        for (auto& layout : layouts)
            std::sort(layout.Entries.begin(), layout.Entries.end(), [](auto a, auto b) { return a.Slot < b.Slot; });
        native.DeferredKeys.insert(program + native.GraphicsKey(desc, &layouts));
    }
    std::string PlayerTraceLaunch::Key()
    {
        // Match the runtime launch without creating shaders or layouts to obtain their addresses.
        for (auto& layout : Layouts)
            std::sort(layout.Entries.begin(), layout.Entries.end(), [](auto a, auto b) { return a.Slot < b.Slot; });
        PipelineDesc desc;
        desc.PushConstantBytes = PushBytes;
        auto key = Detail::PipelineKey(desc, &Layouts);
        for (auto value : {Recursion, PayloadBytes, AttributeBytes})
            key.append(reinterpret_cast<const char*>(&value), sizeof(value));
        key += Generation;
        for (const auto& digest : Miss)
            key += digest;
        key += '/';
        for (const auto& digest : Callable)
            key += digest;
        return key;
    }
    void RegisterPlayerTrace(Device& device, PlayerTraceLaunch launch, std::function<Handle<RayTracingPipeline>()> link)
    {
        auto& traces = dynamic_cast<VKDevice&>(device).PackagedTraces;
        traces.emplace(launch.Key(), std::async(std::launch::deferred, std::move(link)));
    }
    Handle<RayTracingPipeline> ResolvePlayerTrace(Device& device, const RayTracingPipelineDesc& launch)
    {
        auto* native = dynamic_cast<VKDevice*>(&device);
        if (!native || native->PackagedTraces.empty() || !launch.RayGeneration)
            return {};
        auto digest = [](const Handle<Shader>& shader) { return ShaderProgramKey(*shader->GetProgramCode()); };
        PlayerTraceLaunch key {launch.PushConstantBytes, launch.MaxRecursionDepth, launch.PayloadBytes,
                               launch.AttributeBytes};
        key.Generation = digest(launch.RayGeneration);
        for (const auto& layout : launch.GroupLayouts)
            key.Layouts.push_back(layout->GetDesc());
        for (const auto& miss : launch.Miss)
            key.Miss.push_back(digest(miss));
        for (const auto& call : launch.Callable)
            key.Callable.push_back(digest(call));
        auto& traces = native->PackagedTraces;
        auto  found  = traces.find(key.Key());
        return found == traces.end() ? nullptr : found->second.get();
    }
    std::function<void()> StartBackgroundGraphics(Device& device)
    {
        auto& native   = dynamic_cast<VKDevice&>(device);
        auto  finished = std::make_shared<std::promise<void>>();
        native.StartBackground(finished);
        return [&native, running = finished->get_future().share()] {
            native.DrainBackground();
            running.get();
        };
    }
    void RetainPlayerPipelines(Device& device) { dynamic_cast<VKDevice&>(device).Player = true; }

    std::shared_future<Handle<Pipeline>> CompileMaterialSpecialization(Device& device, const PipelineDesc& desc)
    {
        // Standard materials own these optional variants and have a complete prepared fallback.
        if (auto* vulkan = dynamic_cast<VKDevice*>(&device))
            return vulkan->Compile(desc, nullptr, false);
        return device.CompilePipeline(desc);
    }

    uint64_t VulkanPipelineCount(const Device& device)
    {
        return dynamic_cast<const VKDevice&>(device).GetState().PipelineCreations.load();
    }

    uint64_t RetainedPlayerPipelineCount(Device& device)
    {
        return dynamic_cast<VKDevice&>(device).RetainedPipelineCount();
    }

    void FlushVulkanPipelineCache(Device& device) noexcept
    {
        if (auto* vulkan = dynamic_cast<VKDevice*>(&device))
            vulkan->FlushPipelineCache();
    }

    std::unique_ptr<Device> CreateVulkanDevice(const DeviceDesc& desc, const VulkanDeviceOptions& options)
    {
        return std::make_unique<VKDevice>(desc, options);
    }
    std::unique_ptr<Device> CreateVulkanDevice(const DeviceDesc& desc)
    {
        VulkanDeviceOptions options;
#if defined(KS_DEBUG) || !defined(NDEBUG)
        options.Validation = true;
#endif
        const char* allow        = std::getenv("KANS_VULKAN_ALLOW_NON_CPU");
        // A scripted editor uses the same hardware policy as the interactive editor.
        options.RequireCpuDevice = !OffscreenSession::Current && (!allow || std::strcmp(allow, "1") != 0);
        const char* force        = std::getenv("KANS_VULKAN_REQUIRE_CPU");
        if (force && std::strcmp(force, "1") == 0)
            options.RequireCpuDevice = true;
        return CreateVulkanDevice(desc, options);
    }
    Handle<ShaderBindingTable> RelinkShaderTable(const Handle<ShaderBindingTable>& previous,
                                                const Handle<RayTracingPipeline>& pipeline,
                                                const ShaderBindingTableDesc& records)
    {
        using namespace VulkanDetail;
        auto& table = dynamic_cast<VKShaderTable&>(*previous);
        auto owner = table.Memory.Owner;
        owner->CheckThread();
        // Command lists retain their table through retirement. Never mutate a
        // submitted version or wait for it to retire.
        if (previous.use_count() != 1 || table.Storage.use_count() != 1)
            return std::make_shared<VKShaderTable>(owner, Cast<VKRayPipeline>(pipeline, owner), records);
        auto linked = Cast<VKRayPipeline>(pipeline, owner);
        size_t bytes = owner->Native.Rays.ShaderGroupHandleSize;
        std::vector<uint8_t> handles(bytes * linked->Regions.size());
        Check(RayFunction<PFN_vkGetRayTracingShaderGroupHandlesKHR>(*owner, "vkGetRayTracingShaderGroupHandlesKHR")(
            owner->Native.Logical, linked->Native, 0, uint32_t(linked->Regions.size()), handles.size(), handles.data()));
        auto patch = [&](unsigned region, size_t row, const ShaderRecord& record) {
            const auto& layout = table.Regions[region];
            Require(record.Group < linked->Regions.size() && linked->Regions[record.Group] == region &&
                    row * layout.Stride < layout.Size, "Invalid shader record patch");
            auto offset = layout.Offset + row * layout.Stride;
            auto data = handles.data() + bytes * record.Group;
            if (std::memcmp(static_cast<uint8_t*>(table.Storage->Mapped) + offset, data, bytes))
                table.Storage->Write(offset, data, bytes);
        };
        patch(0, 0, records.RayGeneration);
        for (size_t i = 0; i < records.Miss.size(); ++i) patch(1, i, records.Miss[i]);
        for (size_t i = 0; i < records.Hit.size(); ++i) patch(2, i, records.Hit[i]);
        for (size_t i = 0; i < records.Callable.size(); ++i) patch(3, i, records.Callable[i]);
        table.Pipeline = std::move(linked);
        return previous;
    }
} // namespace Kans::RenderHardware

namespace Kans::RenderHardware::VulkanTestProbes
{
#ifdef TRACY_ENABLE
    void ForceTracyRecording(const Device& device)
    {
        auto owner = dynamic_cast<const VKDevice&>(device).GetOwner();
        owner->CheckThread();
        owner->ForceTracyRecording = true;
    }
    TracyDiagnostics InspectTracy(const Device& device)
    {
        const auto& owner = dynamic_cast<const VKDevice&>(device).GetState();
        owner.CheckThread();
        TracyDiagnostics result;
        if (owner.Native.TracyQueue)
            result.ContextId = owner.Native.TracyQueue->GetId();
        result.PassZones   = owner.TracyPassZones;
        result.Collections = owner.TracyCollections;
        return result;
    }
#endif
    DebugLabelCounts InspectDebugLabels(const Device& device)
    {
#ifndef KS_DIST
        const auto& state = dynamic_cast<const VKDevice&>(device).GetState();
        return {state.LabelBegins, state.LabelEnds};
#else
        (void)device;
        return {};
#endif
    }
    void OverrideRayPipeline(const Device& device, bool enabled)
    {
        auto owner = dynamic_cast<const VKDevice&>(device).GetOwner();
        owner->CheckThread();
        owner->Native.Rays.RayTracingPipeline = enabled;
    }
    void ReportEqualCompactSize(const Device& device, bool enabled)
    {
        auto owner = dynamic_cast<const VKDevice&>(device).GetOwner();
        owner->CheckThread();
        owner->ReportEqualCompactSize = enabled;
    }
    void SetBuildBarrierObserver(const Device& device, BuildBarrierObserver observer)
    {
        auto owner = dynamic_cast<const VKDevice&>(device).GetOwner();
        owner->CheckThread();
        owner->BuildBarriers = std::move(observer);
    }
    void SetBarrierObserver(const Device& device, BarrierObserver observer)
    {
        auto owner = dynamic_cast<const VKDevice&>(device).GetOwner();
        owner->CheckThread();
        owner->Barriers = std::move(observer);
    }
    void SetBufferWriteObserver(const Device& device, BufferWriteObserver observer)
    {
        auto owner = dynamic_cast<const VKDevice&>(device).GetOwner();
        owner->CheckThread();
        owner->BufferWrites = std::move(observer);
    }
    void SetUploadObserver(const Device& device, UploadObserver observer)
    {
        auto owner = dynamic_cast<const VKDevice&>(device).GetOwner();
        owner->CheckThread();
        owner->UploadObserver = std::move(observer);
    }
    void SetPipelineFailure(const Device& device, std::string nameSubstring)
    {
        auto owner = dynamic_cast<const VKDevice&>(device).GetOwner();
        owner->CheckThread();
        std::lock_guard lock(owner->PipelineDiagnostics);
        owner->FailPipeline = std::move(nameSubstring);
    }
    PresentationResults& InjectPresentation(const Device& device)
    {
        const auto& state = dynamic_cast<const VKDevice&>(device).GetState();
        state.CheckThread();
        return state.Native.Injected;
    }
    void FailAllocation(const Device& device, Allocation kind, uint32_t occurrence)
    {
        auto owner = dynamic_cast<const VKDevice&>(device).GetOwner();
        owner->CheckThread();
        owner->AllocationKind      = kind;
        owner->AllocationCountdown = occurrence;
    }
    void FailNextQueueSubmit(const Device& device, VkResult result)
    {
        auto owner = dynamic_cast<const VKDevice&>(device).GetOwner();
        owner->CheckThread();
        owner->InjectedSubmitFailure = result;
    }
    Diagnostics Inspect(const Device& device)
    {
        const auto& state   = dynamic_cast<const VKDevice&>(device).GetState();
        state.CheckThread();
        const auto& context = state.Native;
        uint64_t    allocations = 0, creationTime = 0, creations = 0;
        size_t      pools = 0;
        for (const auto& lane : state.DescriptorLanes)
        {
            allocations += lane.Allocations;
            pools += lane.Pools.size();
            creationTime += lane.CreationNanoseconds;
            creations += lane.Creations;
        }
        return {context.Properties.deviceType,
                context.Properties.apiVersion,
                context.Options.Validation,
                context.Options.SynchronizationValidation,
                state.PipelineCreations,
                allocations,
                pools,
                creationTime,
                state.WaitIdleCalls,
                state.BufferCreations,
                state.TextureCreations,
                state.PipelineAttempts,
                state.InlinePipelineAttempts,
                creations,
                state.CommandBufferAllocations,
                state.FrameSlotWaits,
                state.RayLibraryCompiles,
                state.RayCacheHits,
                state.LiveRayPipelines,
                state.LiveShaderTables,
                state.ModuleCreations,
                state.ModuleValidations};
    }
    PipelineCacheInfo InspectPipelineCache(const Device& device)
    {
        const auto& state = dynamic_cast<const VKDevice&>(device).GetState();
        return {state.PipelineCacheFile, state.LoadedPipelineCacheBytes};
    }
    VkPhysicalDeviceDriverProperties DriverProperties(const Device& device)
    {
        return ReadDriverProperties(dynamic_cast<const VKDevice&>(device).GetContext().Physical);
    }
    void ReportDeviceOnce(const Device& device)
    {
        static std::once_flag reported;
        std::call_once(reported, [&device] {
            const auto& context = dynamic_cast<const VKDevice&>(device).GetContext();
            const auto  driver  = DriverProperties(device);
            std::printf("Vulkan test device: %s | driver: %s (%s, version 0x%08x)\n",
                        context.Properties.deviceName,
                        driver.driverName,
                        driver.driverInfo,
                        context.Properties.driverVersion);
            std::fflush(stdout);
        });
    }
    void EmitValidationError(const Device& device, const char* message)
    {
        const auto& context = dynamic_cast<const VKDevice&>(device).GetContext();
        auto        submit  = reinterpret_cast<PFN_vkSubmitDebugUtilsMessageEXT>(
            vkGetInstanceProcAddr(context.Instance, "vkSubmitDebugUtilsMessageEXT"));
        VulkanDetail::Require(submit != nullptr, "Debug message entry point is missing");
        VkDebugUtilsMessengerCallbackDataEXT data {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT};
        data.pMessage = message;
        submit(context.Instance,
               VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
               VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT,
               &data);
    }
} // namespace Kans::RenderHardware::VulkanTestProbes
