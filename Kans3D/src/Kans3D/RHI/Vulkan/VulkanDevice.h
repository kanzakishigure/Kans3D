#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <filesystem>
#include <functional>
#include <string>
#include "Kans3D/RHI/RHI.h"

namespace Kans
{
    class Window;
}
namespace Kans::RenderHardware
{
    // Backend-private construction policy. CPU-only selection is the safe default
    // for headless callers. Callers can opt into hardware and request validation.
    struct VulkanDeviceOptions
    {
        void*                                   NativeWindow              = nullptr;
        bool                                    HeadlessSurface           = false;
        bool                                    AsynchronousWindowFrames  = false;
        bool                                    RequireCpuDevice          = true;
        bool                                    Validation                = false;
        bool                                    SynchronizationValidation = false;
        std::function<void(const std::string&)> ValidationError;
        bool                                    DebugUtils                 = true;
        bool                                    AsynchronousHeadlessFrames = false;
        bool                                    DisableIndirectCount       = false;
        bool                                    DisableBlockCompression   = false;
        bool                                    DisableBindlessMaterial    = false;
        bool                                    DisableCubeArrays         = false;
        bool                                    DisableExtendedStorageFormats = false;
    };
    struct VulkanDeviceIdentity
    {
        std::string GPU, Driver, ApiVersion;
        bool        Validation = false;
        std::string SelectionReason;
    };
    // Retire the slot before scene update and return the time spent waiting on its fence.
    KANS_API double   PrepareVulkanHeadlessFrame(Device& device);
    // The native startup painter owns the client area for this frame only.
    KANS_API void     DeferVulkanWindowPresentation(Window& window);
    KANS_API bool     VulkanWindowPresented(Window& window);
    KANS_API uint64_t GetVulkanQueueSubmits(const Device& device);
    struct InitialUpload
    {
        Handle<Buffer>     Staging;
        Handle<Buffer>     BufferTarget;
        Handle<Texture>    TextureTarget;
        TextureSubresource Subresource;
    };
    void                    SubmitVulkanInitialUploads(Device&, const std::vector<InitialUpload>&);
    KANS_API void           ConfigurePlayerCache(const std::filesystem::path& directory, const std::string& identity);
    KANS_API void           RetainPlayerPipelines(Device& device);
    std::shared_future<Handle<Pipeline>> CompileMaterialSpecialization(Device&, const PipelineDesc&);
    // CPU-batched transparent meshes can also fall back to prepared per-object draws.
    inline bool DeferPlayerGraphics(const PipelineDesc& desc, size_t layouts)
    {
        if (layouts < 2 || desc.ColorFormats.empty() || !desc.DepthStencil.DepthTest ||
            desc.Blends.empty() || !desc.Blends.front().Enabled)
            return false;
        for (const auto& binding : desc.VertexBindings)
            if (binding.Slot == 3 && binding.PerInstance)
                return true;
        return false;
    }
    void                    RegisterPlayerGraphics(Device&, const PipelineDesc&, bool stageSurface = false);
    void                    RegisterPlayerRecipe(Device&, const PipelineDesc&, std::vector<BindGroupLayoutDesc>,
                                                 const std::string& program);
    struct PlayerTraceLaunch
    {
        uint32_t PushBytes, Recursion, PayloadBytes, AttributeBytes;
        std::vector<BindGroupLayoutDesc> Layouts;
        std::string                      Generation;
        std::vector<std::string>         Miss, Callable;
        std::string                      Key();
    };
    void RegisterPlayerTrace(Device&, PlayerTraceLaunch, std::function<Handle<RayTracingPipeline>()>);
    Handle<RayTracingPipeline> ResolvePlayerTrace(Device&, const RayTracingPipelineDesc&);
    KANS_API std::function<void()> StartBackgroundGraphics(Device&);
    KANS_API uint64_t              VulkanPipelineCount(const Device& device);
    // Required pipelines only. Optional material specializations belong to their shader.
    KANS_API uint64_t             RetainedPlayerPipelineCount(Device& device);
    KANS_API void                 FlushVulkanPipelineCache(Device&) noexcept;
    KANS_API VulkanDeviceIdentity GetVulkanDeviceIdentity(const Device& device);
    KANS_API std::unique_ptr<Device> CreateVulkanDevice(const DeviceDesc& desc = {});
    KANS_API std::unique_ptr<Device> CreateVulkanDevice(const DeviceDesc& desc, const VulkanDeviceOptions& options);
} // namespace Kans::RenderHardware
