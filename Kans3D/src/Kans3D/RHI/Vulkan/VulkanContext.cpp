#include "kspch.h"
// GLFW exposes its surface API only when Vulkan declarations are present.
#define GLFW_INCLUDE_VULKAN
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <tuple>
#include <GLFW/glfw3.h>
#include "VulkanInternal.h"
#include "Kans3D/Core/WindowStartup.h"

namespace Kans::RenderHardware::VulkanDetail
{
    bool ResolveCpuRequirement(bool requested, const char* forceCpu)
    {
        return requested || (forceCpu && std::strcmp(forceCpu, "1") == 0);
    }
    bool AcceptDeviceType(VkPhysicalDeviceType type, bool requireCpu)
    {
        return !requireCpu || type == VK_PHYSICAL_DEVICE_TYPE_CPU;
    }
    size_t SelectAdapter(const std::vector<AdapterCandidate>& candidates, bool cpu, const char* requested)
    {
        auto rank = [](const AdapterCandidate& a) {
            int preference = a.Type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU   ? 3 :
                             a.Type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 :
                             a.Type == VK_PHYSICAL_DEVICE_TYPE_CPU            ? 0 :
                                                                                1;
            return std::make_tuple(preference, a.Rays, a.LocalBytes);
        };
        const bool  named   = !cpu && requested && *requested;
        std::string failure = "No compatible Vulkan 1.3 device";
        if (named)
            failure += std::string(" named ") + requested;
        if (candidates.empty())
            failure += " (no devices enumerated)";
        std::string namedFailure;
        size_t      best = candidates.size();
        for (size_t i = 0; i < candidates.size(); ++i)
        {
            const auto& a = candidates[i];
            std::string missing;
            auto        check = [&](bool supported, const char* requirement) {
                if (!supported)
                {
                    if (!missing.empty())
                        missing += ", ";
                    missing += requirement;
                }
            };
            check(AcceptDeviceType(a.Type, cpu), "CPU required");
            check(!named || a.Name == requested, "not the requested device");
            check(a.Vulkan13, "Vulkan 1.3");
            check(a.DynamicRendering, "dynamicRendering");
            check(a.Synchronization2, "synchronization2");
            check(a.GraphicsQueue, "graphics/compute queue with required surface support");
            check(a.Swapchain, "VK_KHR_swapchain");
            check(a.IndependentBlend, "independentBlend");
            check(a.FillModeNonSolid, "fillModeNonSolid");
            if (!missing.empty())
            {
                auto& reason = named && a.Name == requested ? namedFailure : failure;
                reason += "\n" + a.Name + ": " + missing;
                continue;
            }
            // Strict ordering preserves enumeration order for equal ranks.
            if (best == candidates.size() || rank(a) > rank(candidates[best]))
                best = i;
        }
        if (best == candidates.size())
            throw std::runtime_error(failure + namedFailure);
        return best;
    }
    namespace
    {
        VKAPI_ATTR VkBool32 VKAPI_CALL Debug(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                             VkDebugUtilsMessageTypeFlagsEXT,
                                             const VkDebugUtilsMessengerCallbackDataEXT* data,
                                             void*                                       user)
        {
            if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
            {
                auto& options = *static_cast<VulkanDeviceOptions*>(user);
                if (options.ValidationError)
                    options.ValidationError(data->pMessage);
                else
                    std::fprintf(stderr, "Vulkan validation error: %s\n", data->pMessage);
            }
            return VK_FALSE;
        }
    } // namespace
    Context::Context(const VulkanDeviceOptions& options) : Options(options)
    {
        const char* forceCpu     = std::getenv("KANS_VULKAN_REQUIRE_CPU");
        Options.RequireCpuDevice = ResolveCpuRequirement(Options.RequireCpuDevice, forceCpu);
        try
        {
            VkApplicationInfo app {VK_STRUCTURE_TYPE_APPLICATION_INFO};
            app.pApplicationName     = "Kans3D headless RHI";
            app.pEngineName          = "Kans3D";
            app.apiVersion           = VK_API_VERSION_1_3;
            const char* layer        = "VK_LAYER_KHRONOS_validation";
            std::vector<const char*> extensions;
            if (Options.NativeWindow)
            {
                uint32_t glfwCount      = 0;
                auto     glfwExtensions = glfwGetRequiredInstanceExtensions(&glfwCount);
                Require(glfwExtensions && glfwCount, "GLFW Vulkan surface extensions unavailable");
                extensions.assign(glfwExtensions, glfwExtensions + glfwCount);
            }
            if (Options.HeadlessSurface)
            {
                extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
                extensions.push_back(VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME);
            }
            const char* const surfaceFences[] = {VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME,
                                                 VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME};
            bool              surfaceMaintenance = Options.NativeWindow || Options.HeadlessSurface;
            if (surfaceMaintenance)
            {
                uint32_t count = 0;
                Check(vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr));
                std::vector<VkExtensionProperties> available(count);
                Check(vkEnumerateInstanceExtensionProperties(nullptr, &count, available.data()));
                for (const char* name : surfaceFences)
                    surfaceMaintenance &= std::any_of(available.begin(), available.end(), [name](const auto& extension) {
                        return std::strcmp(extension.extensionName, name) == 0;
                    });
                if (surfaceMaintenance)
                    extensions.insert(extensions.end(), std::begin(surfaceFences), std::end(surfaceFences));
            }
            bool debugUtils = Options.Validation;
#ifndef KS_DIST
            if (Options.DebugUtils && !debugUtils)
            {
                uint32_t count = 0;
                Check(vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr));
                std::vector<VkExtensionProperties> available(count);
                Check(vkEnumerateInstanceExtensionProperties(nullptr, &count, available.data()));
                debugUtils = std::any_of(available.begin(), available.end(), [](const auto& extension) {
                    return std::strcmp(extension.extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0;
                });
            }
#endif
            if (debugUtils)
                extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
            if (Options.Validation && Options.SynchronizationValidation)
                extensions.push_back(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);
            VkDebugUtilsMessengerCreateInfoEXT debug {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
            debug.messageSeverity                        = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            debug.messageType                            = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                                                           VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                                                           VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
            debug.pfnUserCallback                        = Debug;
            debug.pUserData                              = &Options;
            VkValidationFeatureEnableEXT synchronization = VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
            VkValidationFeaturesEXT      features {VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT};
            features.enabledValidationFeatureCount = Options.SynchronizationValidation ? 1 : 0;
            features.pEnabledValidationFeatures    = &synchronization;
            features.pNext                         = &debug;
            VkInstanceCreateInfo instance {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
            instance.pApplicationInfo = &app;
            if (Options.Validation)
            {
                uint32_t count = 0;
                Check(vkEnumerateInstanceLayerProperties(&count, nullptr));
                std::vector<VkLayerProperties> layers(count);
                Check(vkEnumerateInstanceLayerProperties(&count, layers.data()));
                Require(std::any_of(layers.begin(),
                                    layers.end(),
                                    [layer](const auto& p) { return std::strcmp(p.layerName, layer) == 0; }),
                        "Vulkan validation layer is required");
                instance.enabledLayerCount       = 1;
                instance.ppEnabledLayerNames     = &layer;

                instance.pNext = Options.SynchronizationValidation ? static_cast<const void*>(&features) :
                                                                     static_cast<const void*>(&debug);
            }
            instance.enabledExtensionCount   = uint32_t(extensions.size());
            instance.ppEnabledExtensionNames = extensions.data();
            Check(vkCreateInstance(&instance, nullptr, &Instance));
#ifndef KS_DIST
            if (debugUtils && Options.DebugUtils)
            {
                SetObjectName = reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(
                    vkGetInstanceProcAddr(Instance, "vkSetDebugUtilsObjectNameEXT"));
                BeginLabel = reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(
                    vkGetInstanceProcAddr(Instance, "vkCmdBeginDebugUtilsLabelEXT"));
                EndLabel = reinterpret_cast<PFN_vkCmdEndDebugUtilsLabelEXT>(
                    vkGetInstanceProcAddr(Instance, "vkCmdEndDebugUtilsLabelEXT"));
            }
#endif
            if (Options.NativeWindow)
                Check(glfwCreateWindowSurface(
                    Instance, static_cast<GLFWwindow*>(Options.NativeWindow), nullptr, &Surface));
            if (Options.HeadlessSurface)
            {
                auto createHeadless = reinterpret_cast<PFN_vkCreateHeadlessSurfaceEXT>(
                    vkGetInstanceProcAddr(Instance, "vkCreateHeadlessSurfaceEXT"));
                Require(createHeadless != nullptr, "VK_EXT_headless_surface is unavailable");
                VkHeadlessSurfaceCreateInfoEXT headless {VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
                Check(createHeadless(Instance, &headless, nullptr, &Surface));
            }
            if (Options.Validation)
            {
                auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
                    vkGetInstanceProcAddr(Instance, "vkCreateDebugUtilsMessengerEXT"));
                Require(create != nullptr, "Debug messenger entry point is missing");
                Check(create(Instance, &debug, nullptr, &Messenger));
            }
            uint32_t count = 0;
            Check(vkEnumeratePhysicalDevices(Instance, &count, nullptr));
            std::vector<VkPhysicalDevice> devices(count);
            Check(vkEnumeratePhysicalDevices(Instance, &count, devices.data()));
            const char* requested = Options.RequireCpuDevice ? nullptr : std::getenv("KANS_VULKAN_DEVICE");
            auto        extensionsFor = [](VkPhysicalDevice physical) {
                uint32_t count = 0;
                Check(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr));
                std::vector<VkExtensionProperties> available(count);
                Check(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, available.data()));
                return available;
            };
            std::vector<AdapterCandidate> candidates;
            std::vector<uint32_t>         families;
            auto                          queuesFor = [](VkPhysicalDevice physical) {
                uint32_t count = 0;
                vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
                std::vector<VkQueueFamilyProperties> queues(count);
                vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, queues.data());
                return queues;
            };
            for (auto physical : devices)
            {
                VkPhysicalDeviceProperties properties;
                vkGetPhysicalDeviceProperties(physical, &properties);
                VkPhysicalDeviceMemoryProperties memory;
                vkGetPhysicalDeviceMemoryProperties(physical, &memory);
                uint64_t bytes = 0;
                for (uint32_t i = 0; i < memory.memoryHeapCount; ++i)
                    if (memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
                        bytes += memory.memoryHeaps[i].size;
                VkPhysicalDeviceRayTracingPipelineFeaturesKHR rays {
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR};
                VkPhysicalDeviceVulkan13Features f13 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &rays};
                VkPhysicalDeviceFeatures2        supported {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f13};
                vkGetPhysicalDeviceFeatures2(physical, &supported);
                auto           queues   = queuesFor(physical);
                uint32_t       family   = UINT32_MAX;
                constexpr auto required = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
                for (uint32_t i = 0; i < queues.size(); ++i)
                    if (queues[i].queueCount && (queues[i].queueFlags & required) == required)
                    {
                        VkBool32 present = VK_TRUE;
                        if (Surface)
                            Check(vkGetPhysicalDeviceSurfaceSupportKHR(physical, i, Surface, &present));
                        if (present)
                        {
                            family = i;
                            break;
                        }
                    }
                families.push_back(family);
                candidates.push_back({properties.deviceName,
                                      properties.deviceType,
                                      bool(rays.rayTracingPipeline),
                                      bytes,
                                      properties.apiVersion >= VK_API_VERSION_1_3,
                                      bool(f13.dynamicRendering),
                                      bool(f13.synchronization2),
                                      family != UINT32_MAX,
                                      bool(supported.features.independentBlend),
                                      bool(supported.features.fillModeNonSolid)});
                if (Surface)
                {
                    auto available = extensionsFor(physical);
                    candidates.back().Swapchain =
                        std::any_of(available.begin(), available.end(), [](const auto& extension) {
                            return std::strcmp(extension.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0;
                        });
                }
            }
            const auto selected = SelectAdapter(candidates, Options.RequireCpuDevice, requested);
            Physical            = devices[selected];
            vkGetPhysicalDeviceProperties(Physical, &Properties);
            if (Properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU)
                StallNanoseconds = 600'000'000'000;
            const auto queues  = queuesFor(Physical);
            QueueFamily        = families[selected];
            TimestampValidBits = queues[QueueFamily].timestampValidBits;
            TransferFamily     = QueueFamily;
            for (uint32_t i = 0; i < queues.size(); ++i)
                if (queues[i].queueCount && (queues[i].queueFlags & VK_QUEUE_TRANSFER_BIT) &&
                    !(queues[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)))
                {
                    TransferFamily = i;
                    break;
                }
            SelectionReason = Options.RequireCpuDevice ? "CPU required" :
                              requested && *requested ? "KANS_VULKAN_DEVICE" :
                              "Ranked by device type (discrete first), ray tracing pipeline and local memory";
            if (Log::GetCoreLogger())
                CORE_INFO("Vulkan adapter {} ({})", Properties.deviceName, SelectionReason);
            VkPhysicalDeviceMaintenance3Properties memoryLimits {
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES};
            VkPhysicalDeviceVulkan13Properties limits {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES,
                                                       &memoryLimits};
            VkPhysicalDeviceProperties2 extendedProperties {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &limits};
            vkGetPhysicalDeviceProperties2(Physical, &extendedProperties);
            MaxBufferBytes                   = (std::min)(limits.maxBufferSize, memoryLimits.maxMemoryAllocationSize);
            float                   priority = 1;
            VkDeviceQueueCreateInfo queue {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
            queue.queueFamilyIndex = QueueFamily;
            queue.queueCount       = 1;
            queue.pQueuePriorities = &priority;
            VkPhysicalDeviceVulkan13Features enabled {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
            enabled.dynamicRendering = VK_TRUE;
            enabled.synchronization2 = VK_TRUE;
            VkPhysicalDeviceFeatures supportedFeatures {};
            vkGetPhysicalDeviceFeatures(Physical, &supportedFeatures);
            VkPhysicalDeviceFeatures graphics {};
            graphics.sampleRateShading              = supportedFeatures.sampleRateShading;
            BlockCompression              = supportedFeatures.textureCompressionBC && !options.DisableBlockCompression;
            graphics.textureCompressionBC = BlockCompression;
            graphics.fillModeNonSolid               = VK_TRUE;
            CubeArrays = supportedFeatures.imageCubeArray && !options.DisableCubeArrays;
            graphics.imageCubeArray                = CubeArrays;
            graphics.independentBlend               = VK_TRUE;
            graphics.vertexPipelineStoresAndAtomics    = supportedFeatures.vertexPipelineStoresAndAtomics;
            graphics.fragmentStoresAndAtomics          = supportedFeatures.fragmentStoresAndAtomics;
            graphics.multiDrawIndirect                 = supportedFeatures.multiDrawIndirect;
            graphics.drawIndirectFirstInstance         = supportedFeatures.drawIndirectFirstInstance;
            ExtendedStorageFormats =
                supportedFeatures.shaderStorageImageExtendedFormats && !Options.DisableExtendedStorageFormats;
            graphics.shaderStorageImageExtendedFormats    = ExtendedStorageFormats;
            graphics.shaderStorageImageReadWithoutFormat  = supportedFeatures.shaderStorageImageReadWithoutFormat;
            graphics.shaderStorageImageWriteWithoutFormat = supportedFeatures.shaderStorageImageWriteWithoutFormat;
            VkPhysicalDeviceVulkan12Features f12 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
            VkPhysicalDeviceFeatures2        features12 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            features12.pNext = &f12;
            vkGetPhysicalDeviceFeatures2(Physical, &features12);
            VkPhysicalDeviceVulkan12Features enabled12 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
            enabled12.drawIndirectCount = f12.drawIndirectCount && !options.DisableIndirectCount;
            MultiDrawIndirect           = graphics.multiDrawIndirect;
            DrawIndirectCount           = enabled12.drawIndirectCount;
            IndirectFirstInstance       = graphics.drawIndirectFirstInstance;
            const char* disableBindless = std::getenv("KANS_VULKAN_DISABLE_BINDLESS_MATERIAL");
            if (!options.DisableBindlessMaterial && !(disableBindless && std::strcmp(disableBindless, "1") == 0) &&
                graphics.drawIndirectFirstInstance && f12.descriptorIndexing && f12.runtimeDescriptorArray &&
                f12.shaderSampledImageArrayNonUniformIndexing && f12.descriptorBindingPartiallyBound &&
                f12.descriptorBindingSampledImageUpdateAfterBind && f12.descriptorBindingUpdateUnusedWhilePending &&
                Properties.limits.nonCoherentAtomSize <= 256)
            {
                VkPhysicalDeviceDescriptorIndexingProperties indexing {
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES};
                VkPhysicalDeviceProperties2 properties {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
                properties.pNext = &indexing;
                vkGetPhysicalDeviceProperties2(Physical, &properties);
                // Leave room for scene textures and uniform bindings and for multiple render asset caches.
                constexpr uint32_t sceneResources = 64, caches = 16;
                const auto         materialBudget = [sceneResources](uint32_t count) {
                    return count > sceneResources ? count - sceneResources : 0u;
                };
                BindlessTextureLimit =
                    (std::min)({4096u,
                                materialBudget(indexing.maxPerStageDescriptorUpdateAfterBindSampledImages),
                                materialBudget(indexing.maxPerStageDescriptorUpdateAfterBindSamplers),
                                materialBudget(indexing.maxDescriptorSetUpdateAfterBindSampledImages),
                                materialBudget(indexing.maxDescriptorSetUpdateAfterBindSamplers),
                                materialBudget(indexing.maxPerStageUpdateAfterBindResources),
                                materialBudget(indexing.maxUpdateAfterBindDescriptorsInAllPools / caches)});
                if (BindlessTextureLimit >= 64)
                {
                    enabled12.descriptorIndexing                           = VK_TRUE;
                    enabled12.runtimeDescriptorArray                       = VK_TRUE;
                    enabled12.shaderSampledImageArrayNonUniformIndexing    = VK_TRUE;
                    enabled12.descriptorBindingPartiallyBound              = VK_TRUE;
                    enabled12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
                    enabled12.descriptorBindingUpdateUnusedWhilePending    = VK_TRUE;
                }
                else
                    BindlessTextureLimit = 0;
            }
            enabled.pNext               = &enabled12;
            // Match the neutral one-pixel line contract used by the GL path.
            // The optional extension supplies diamond-exit/Bresenham rasterization.
            const auto  deviceExtensions = extensionsFor(Physical);
            const char* lineExtension = VK_EXT_LINE_RASTERIZATION_EXTENSION_NAME;
            bool hasLines = std::any_of(deviceExtensions.begin(), deviceExtensions.end(), [&](const auto& extension) {
                return std::strcmp(extension.extensionName, lineExtension) == 0;
            });
            VkPhysicalDeviceLineRasterizationFeaturesEXT lines {
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT};
            if (hasLines)
            {
                VkPhysicalDeviceFeatures2 lineSupport {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
                lineSupport.pNext = &lines;
                vkGetPhysicalDeviceFeatures2(Physical, &lineSupport);
                BresenhamLines       = lines.bresenhamLines;
                lines                = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT};
                lines.bresenhamLines = BresenhamLines;
                if (BresenhamLines)
                    enabled12.pNext = &lines;
            }
            VkDeviceCreateInfo device {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
            device.pNext                = &enabled;
            device.pEnabledFeatures     = &graphics;
            std::vector<const char*> enabledExtensions;
            if (BresenhamLines)
                enabledExtensions.push_back(lineExtension);
            if (Surface)
                enabledExtensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
            VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT presentation {
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT};
            if (surfaceMaintenance &&
                std::any_of(deviceExtensions.begin(), deviceExtensions.end(), [](const auto& extension) {
                    return std::strcmp(extension.extensionName, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME) == 0;
                }))
            {
                VkPhysicalDeviceFeatures2 support {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &presentation};
                vkGetPhysicalDeviceFeatures2(Physical, &support);
                PresentFences = presentation.swapchainMaintenance1;
                if (PresentFences)
                {
                    presentation.pNext = enabled12.pNext;
                    enabled12.pNext    = &presentation;
                    enabledExtensions.push_back(VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
                }
            }
            DriverMemoryBudget =
                std::any_of(deviceExtensions.begin(), deviceExtensions.end(), [](const auto& extension) {
                    return std::strcmp(extension.extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME) == 0;
                });
            if (DriverMemoryBudget)
                enabledExtensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
#ifdef TRACY_ENABLE
            // The KHR extension promotes the EXT commands with identical signatures.
            constexpr char khrCalibration[] = "VK_KHR_calibrated_timestamps";
            constexpr char extCalibration[] = VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME;
            const auto     supports         = [&](const char* name) {
                return std::any_of(deviceExtensions.begin(), deviceExtensions.end(), [name](const auto& extension) {
                    return std::strcmp(extension.extensionName, name) == 0;
                });
            };
            const char* calibration = nullptr;
            if (TimestampValidBits)
            {
                if (supports(khrCalibration))
                    calibration = khrCalibration;
                else if (supports(extCalibration))
                    calibration = extCalibration;
            }
            if (calibration)
                enabledExtensions.push_back(calibration);
#endif
            auto available = [&](const char* name) {
                return std::any_of(deviceExtensions.begin(), deviceExtensions.end(),
                                   [&](const auto& ext) { return !std::strcmp(name, ext.extensionName); });
            };
            VkPhysicalDeviceAccelerationStructureFeaturesKHR structures {
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
            VkPhysicalDeviceRayQueryFeaturesKHR queries {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
            VkPhysicalDeviceRayTracingPipelineFeaturesKHR rt {
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR};
            VkPhysicalDeviceRayTracingInvocationReorderFeaturesNV reorder {
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_FEATURES_NV};
            VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR executable {
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
            const char* setting = std::getenv("KANS_RAY_TRACING");
            if ((!setting || std::strcmp(setting, "0")) && f12.bufferDeviceAddress &&
                available(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) &&
                available(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME))
            {
                VkPhysicalDeviceFeatures2 support {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &structures};
                if (available(VK_KHR_RAY_QUERY_EXTENSION_NAME))
                    structures.pNext = &queries;
                if (available(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME))
                {
                    rt.pNext = structures.pNext;
                    structures.pNext = &rt;
                }
                vkGetPhysicalDeviceFeatures2(Physical, &support);
                if (structures.accelerationStructure && (queries.rayQuery || rt.rayTracingPipeline))
                {
                    structures = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, enabled12.pNext};
                    structures.accelerationStructure = VK_TRUE;
                    enabled12.pNext = &structures;
                    enabled12.bufferDeviceAddress = VK_TRUE;
                    enabledExtensions.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
                    enabledExtensions.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
                    if (queries.rayQuery)
                    {
                        queries.pNext = enabled12.pNext;
                        enabled12.pNext = &queries;
                        enabledExtensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
                    }
                    VkPhysicalDeviceAccelerationStructurePropertiesKHR limits {
                        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
                    VkPhysicalDeviceProperties2 props {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &limits};
                    vkGetPhysicalDeviceProperties2(Physical, &props);
                    Rays = {true, bool(queries.rayQuery), limits.maxInstanceCount, limits.maxPrimitiveCount,
                            limits.maxGeometryCount, limits.minAccelerationStructureScratchOffsetAlignment};
                    if (rt.rayTracingPipeline)
                    {
                        Rays.RayTracingPipeline = true;
                        Rays.TraceRaysIndirect = rt.rayTracingPipelineTraceRaysIndirect;
                        rt = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR, enabled12.pNext};
                        rt.rayTracingPipeline = VK_TRUE;
                        rt.rayTracingPipelineTraceRaysIndirect = Rays.TraceRaysIndirect;
                        enabled12.pNext = &rt;
                        enabledExtensions.push_back(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME);
                        // The pinned 1.3.243 shader compiler only supports the NV dialect.
                        const bool ext = available("VK_EXT_ray_tracing_invocation_reorder");
                        auto enable = [&](auto& feature, const char* extension, VkBool32& supported) {
                            if (!available(extension)) return false;
                            VkPhysicalDeviceFeatures2 query {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &feature};
                            vkGetPhysicalDeviceFeatures2(Physical, &query);
                            if (!supported) return false;
                            feature.pNext = enabled12.pNext;
                            enabled12.pNext = &feature;
                            enabledExtensions.push_back(extension);
                            return true;
                        };
                        VkPhysicalDeviceRayTracingInvocationReorderPropertiesNV hints {
                            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_PROPERTIES_NV};
                        props.pNext = &hints;
                        if (available(VK_NV_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME))
                            vkGetPhysicalDeviceProperties2(Physical, &props);
                        const char* ser = std::getenv("KANS_RAY_SER");
                        Rays.InvocationReorderNV = (!ser || std::strcmp(ser, "0")) &&
                            hints.rayTracingInvocationReorderReorderingHint == VK_RAY_TRACING_INVOCATION_REORDER_MODE_REORDER_NV &&
                            enable(reorder, VK_NV_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME,
                                                          reorder.rayTracingInvocationReorder);
                        CaptureRayStats = std::getenv("KANS_RP4_STATS") &&
                            enable(executable, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME, executable.pipelineExecutableInfo);
                        if (CaptureRayStats)
                            std::printf("SER EXT advertised %d NV enabled %d\n", int(ext), int(Rays.InvocationReorderNV));
                        Rays.PipelineLibrary = available(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
                        if (Rays.PipelineLibrary)
                            enabledExtensions.push_back(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
                        VkPhysicalDeviceRayTracingPipelinePropertiesKHR p {
                            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR};
                        props.pNext = &p;
                        vkGetPhysicalDeviceProperties2(Physical, &props);
                        Rays.ShaderGroupHandleSize = p.shaderGroupHandleSize;
                        Rays.ShaderGroupHandleAlignment = p.shaderGroupHandleAlignment;
                        Rays.ShaderGroupBaseAlignment = p.shaderGroupBaseAlignment;
                        Rays.MaxRecursionDepth = p.maxRayRecursionDepth;
                        Rays.MaxRayHitAttributeSize = p.maxRayHitAttributeSize;
                        Rays.MaxShaderGroupStride = p.maxShaderGroupStride;
                        Rays.MaxRayDispatchInvocationCount = p.maxRayDispatchInvocationCount;
                    }
                }
            }
            device.enabledExtensionCount   = uint32_t(enabledExtensions.size());
            device.ppEnabledExtensionNames = enabledExtensions.data();
            enabled12.timelineSemaphore            = f12.timelineSemaphore;
            auto transfer                          = queue;
            transfer.queueFamilyIndex              = TransferFamily;
            const VkDeviceQueueCreateInfo queueInfos[] = {queue, transfer};
            device.queueCreateInfoCount = enabled12.timelineSemaphore && TransferFamily != QueueFamily ? 2 : 1;
            device.pQueueCreateInfos                   = queueInfos;
            Check(vkCreateDevice(Physical, &device, nullptr, &Logical));
            vkGetDeviceQueue(Logical, QueueFamily, 0, &Queue);
            if (enabled12.timelineSemaphore)
                vkGetDeviceQueue(Logical, TransferFamily, 0, &TransferQueue);
#ifdef TRACY_ENABLE
            if (calibration)
            {
                const bool khr = calibration == khrCalibration;
                GetTimeDomains = reinterpret_cast<PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsEXT>(
                    vkGetInstanceProcAddr(Instance,
                                          khr ? "vkGetPhysicalDeviceCalibrateableTimeDomainsKHR" :
                                                "vkGetPhysicalDeviceCalibrateableTimeDomainsEXT"));
                GetCalibratedTimestamps = reinterpret_cast<PFN_vkGetCalibratedTimestampsEXT>(vkGetDeviceProcAddr(
                    Logical, khr ? "vkGetCalibratedTimestampsKHR" : "vkGetCalibratedTimestampsEXT"));
            }
#endif
            VmaAllocatorCreateInfo allocator {};
            allocator.instance         = Instance;
            allocator.physicalDevice   = Physical;
            allocator.device           = Logical;
            allocator.vulkanApiVersion = VK_API_VERSION_1_3;
            if (DriverMemoryBudget)
                allocator.flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;
            if (Rays.AccelerationStructures)
                allocator.flags |= VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
            Check(vmaCreateAllocator(&allocator, &Allocator));
        }
        catch (...)
        {
            Destroy();
            throw;
        }
    }
#ifdef TRACY_ENABLE
    bool Context::PrepareProfiler(bool forceRecording, const std::function<void()>& flush)
    {
        if (!TimestampValidBits || (!forceRecording && !KANS_PROFILE_CONNECTED()))
            return false;
        const auto connection = tracy::GetProfiler().ConnectionId();
        const bool reset      = TracyQueue && (TracyConnection != connection || TracyQueriesAbandoned);
        if (!TracyQueue || reset)
            flush();
        if (reset)
        {
            // A new capture has no zone records for queries submitted to the old one.
            // A failed submission can likewise leave a gap in Tracy's result ring.
            Check(vkQueueWaitIdle(Queue));
            DestroyProfiler();
        }
        if (!TracyQueue)
        {
            VkCommandPoolCreateInfo poolInfo {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            poolInfo.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
            poolInfo.queueFamilyIndex = QueueFamily;
            VkCommandPool pool        = VK_NULL_HANDLE;
            if (vkCreateCommandPool(Logical, &poolInfo, nullptr, &pool) != VK_SUCCESS)
                return false;
            VkCommandBufferAllocateInfo allocation {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            allocation.commandPool        = pool;
            allocation.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocation.commandBufferCount = 1;
            VkCommandBuffer commands      = VK_NULL_HANDLE;
            const auto      allocated     = vkAllocateCommandBuffers(Logical, &allocation, &commands);
            if (allocated == VK_SUCCESS)
            {
                TracyQueue = GetTimeDomains && GetCalibratedTimestamps ?
                                 TracyVkContextCalibrated(
                                     Physical, Logical, Queue, commands, GetTimeDomains, GetCalibratedTimestamps) :
                                 TracyVkContext(Physical, Logical, Queue, commands);
                TracyVkContextName(TracyQueue, "Graphics", 8);
            }
            vkDestroyCommandPool(Logical, pool, nullptr);
            if (allocated != VK_SUCCESS)
                return false;
            TracyConnection       = connection;
            TracyQueriesAbandoned = false;
        }
        return true;
    }

    void Context::DestroyProfiler()
    {
        if (TracyQueue)
        {
            TracyVkDestroy(TracyQueue);
            TracyQueue = nullptr;
        }
    }
#endif
    void Context::TrackSubmit(PendingSubmit submit) const
    {
        // Standalone devices retire by idle waits; the newest entries are the ones a report needs.
        constexpr size_t limit = 64;
        if (PendingSubmits.size() == limit)
            PendingSubmits.pop_front();
        PendingSubmits.push_back(std::move(submit));
    }
    void Context::CompleteSubmits(VkFence fence) const
    {
        const auto last = std::find_if(
            PendingSubmits.rbegin(), PendingSubmits.rend(), [fence](const auto& submit) { return submit.Fence == fence; });
        PendingSubmits.erase(PendingSubmits.begin(), last.base());
    }
    VkResult Context::WaitFenceFor(VkFence fence, uint64_t nanoseconds) const
    {
        if (!Injected.FenceWaits.empty())
        {
            const auto result = Injected.FenceWaits.front();
            Injected.FenceWaits.pop_front();
            if (result != VK_SUCCESS)
                return result;
        }
        // Retire the frame on its owner. Keep the original stall deadline across
        // short waits, including time spent dispatching window messages.
        if (StartupEvents::Current())
        {
            constexpr uint64_t slice  = 8'000'000;
            const auto         budget = nanoseconds;
            const auto         start  = std::chrono::steady_clock::now();
            while (nanoseconds > slice)
            {
                const auto result = vkWaitForFences(Logical, 1, &fence, VK_TRUE, slice);
                if (result != VK_TIMEOUT)
                    return result;
                StartupEvents::Poll();
                const auto elapsed =
                    std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start)
                        .count();
                if (uint64_t(elapsed) >= budget)
                    return VK_TIMEOUT;
                nanoseconds = budget - uint64_t(elapsed);
            }
        }
        return vkWaitForFences(Logical, 1, &fence, VK_TRUE, nanoseconds);
    }
    void Context::LogError(const std::string& message)
    {
        if (Log::GetCoreLogger())
            CORE_ERROR("{0}", message);
    }
    void Context::ReportStall(const char* wait) const
    {
        std::string report = fmt::format("The wait for {} takes longer than {} s and goes on. Unfinished submissions:",
                                         wait,
                                         StallNanoseconds / 1'000'000'000);
        for (const auto& submit : PendingSubmits)
        {
            report += "\n  " + (submit.Work.empty() ? std::string("unnamed work") : submit.Work);
            if (submit.Wait && submit.WaitValue)
            {
                uint64_t reached = 0;
                vkGetSemaphoreCounterValue(Logical, submit.Wait, &reached);
                report += fmt::format("; waits for upload {} (reached {})", submit.WaitValue, reached);
            }
            else if (submit.Wait)
                report += fmt::format("; waits for image semaphore {:#x}", uint64_t(submit.Wait));
            if (submit.Fence)
                report += vkGetFenceStatus(Logical, submit.Fence) == VK_SUCCESS ? "; fence signalled" : "; fence open";
        }
        report += "\nWindows:";
        for (const auto& window : PresentationWindows)
            report += "\n  " + window.second();
        LogError(report);
    }
    Context::~Context() { Destroy(); }
    void Context::Destroy()
    {
#ifdef TRACY_ENABLE
        DestroyProfiler();
#endif
        if (Allocator)
        {
            vmaDestroyAllocator(Allocator);
            Allocator = VK_NULL_HANDLE;
        }
        if (Logical)
        {
            for (const auto& present : StalledPresents)
            {
                vkDestroySemaphore(Logical, present.Semaphore, nullptr);
                vkDestroyFence(Logical, present.Fence, nullptr);
            }
            for (auto chain : StalledChains)
                vkDestroySwapchainKHR(Logical, chain, nullptr);
            for (auto surface : StalledSurfaces)
                vkDestroySurfaceKHR(Instance, surface, nullptr);
            vkDestroyDevice(Logical, nullptr);
            Logical = VK_NULL_HANDLE;
        }
        if (Messenger)
        {
            auto destroy = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(Instance, "vkDestroyDebugUtilsMessengerEXT"));
            destroy(Instance, Messenger, nullptr);
            Messenger = VK_NULL_HANDLE;
        }
        if (Surface)
        {
            vkDestroySurfaceKHR(Instance, Surface, nullptr);
            Surface = VK_NULL_HANDLE;
        }
        if (Instance)
        {
            vkDestroyInstance(Instance, nullptr);
            Instance = VK_NULL_HANDLE;
        }
    }
    FormatInfo Info(Format format)
    {
        switch (format)
        {
            case Format::RGBA8Unorm:
                return {VK_FORMAT_R8G8B8A8_UNORM, 4};
            case Format::RGBA8Srgb:
                return {VK_FORMAT_R8G8B8A8_SRGB, 4};
            case Format::RGBA16Float:
                return {VK_FORMAT_R16G16B16A16_SFLOAT, 8};
            case Format::RGBA32Float:
                return {VK_FORMAT_R32G32B32A32_SFLOAT, 16};
            case Format::R32Float:
                return {VK_FORMAT_R32_SFLOAT, 4};
            case Format::R16Float:
                return {VK_FORMAT_R16_SFLOAT, 2};
            case Format::RG16Float:
                return {VK_FORMAT_R16G16_SFLOAT, 4};
            case Format::RG8Unorm:
                return {VK_FORMAT_R8G8_UNORM, 2};
            case Format::R32Uint:
                return {VK_FORMAT_R32_UINT, 4};
            case Format::R8Unorm:
                return {VK_FORMAT_R8_UNORM, 1};
            case Format::BC1Unorm:
                return {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 8};
            case Format::BC1Srgb:
                return {VK_FORMAT_BC1_RGBA_SRGB_BLOCK, 8};
            case Format::BC4Unorm:
                return {VK_FORMAT_BC4_UNORM_BLOCK, 8};
            case Format::BC5Unorm:
                return {VK_FORMAT_BC5_UNORM_BLOCK, 16};
            case Format::BC3Unorm:
                return {VK_FORMAT_BC3_UNORM_BLOCK, 16};
            case Format::BC3Srgb:
                return {VK_FORMAT_BC3_SRGB_BLOCK, 16};
            case Format::BC7Unorm:
                return {VK_FORMAT_BC7_UNORM_BLOCK, 16};
            case Format::BC7Srgb:
                return {VK_FORMAT_BC7_SRGB_BLOCK, 16};
            case Format::BC6HUfloat:
                return {VK_FORMAT_BC6H_UFLOAT_BLOCK, 16};
            case Format::Depth32Float:
                return {VK_FORMAT_D32_SFLOAT, 4, VK_IMAGE_ASPECT_DEPTH_BIT};
            case Format::Depth24Stencil8:
                return {VK_FORMAT_D24_UNORM_S8_UINT, 4, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT};
        }
        throw std::invalid_argument("Unknown texture format");
    }
} // namespace Kans::RenderHardware::VulkanDetail
