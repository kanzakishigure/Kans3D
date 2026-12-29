#pragma once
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
    double   PrepareVulkanHeadlessFrame(Device& device);
    bool     VulkanWindowPresented(Window& window);
    uint64_t GetVulkanQueueSubmits(const Device& device);
    struct InitialUpload
    {
        Handle<Buffer>     Staging;
        Handle<Buffer>     BufferTarget;
        Handle<Texture>    TextureTarget;
        TextureSubresource Subresource;
    };
    void                    SubmitVulkanInitialUploads(Device&, const std::vector<InitialUpload>&);
    void                    ConfigurePlayerCache(const std::filesystem::path& directory, const std::string& identity);
    void                    RetainPlayerPipelines(Device& device);
    // Only CPU-batched transparent meshes can fall back to the prepared per-object draws.
    // Opaque instances may be indirect. Canvases and single meshes need their base pipeline.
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
    void                    RegisterPlayerGraphics(Device&, const PipelineDesc&);
    void                    StartBackgroundGraphics(Device&);
    uint64_t                VulkanPipelineCount(const Device& device);
    // Required pipelines only. Optional material specializations belong to their shader.
    uint64_t                RetainedPlayerPipelineCount(Device& device);
    void                    FlushVulkanPipelineCache(Device&) noexcept;
    VulkanDeviceIdentity    GetVulkanDeviceIdentity(const Device& device);
    std::unique_ptr<Device> CreateVulkanDevice(const DeviceDesc& desc = {});
    std::unique_ptr<Device> CreateVulkanDevice(const DeviceDesc& desc, const VulkanDeviceOptions& options);
} // namespace Kans::RenderHardware
