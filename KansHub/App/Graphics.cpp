// Check the editor requirements through GLFW's optional Vulkan loader.
// The Hub never links to Vulkan or creates a Vulkan device.
#define VK_NO_PROTOTYPES
#define GLFW_INCLUDE_VULKAN
#include <cstring>
#include <vector>
#include <GLFW/glfw3.h>
#include "Window.h"

namespace Kans::Hub
{
    bool EditorSupported()
    {
        if (!glfwVulkanSupported())
            return false;
        uint32_t   count      = 0;
        const auto extensions = glfwGetRequiredInstanceExtensions(&count);
        if (!extensions)
            return false;
        VkApplicationInfo app {VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.apiVersion = VK_API_VERSION_1_3;
        VkInstanceCreateInfo info {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        info.pApplicationInfo        = &app;
        info.enabledExtensionCount   = count;
        info.ppEnabledExtensionNames = extensions;
        VkInstance instance          = nullptr;
        auto create = reinterpret_cast<PFN_vkCreateInstance>(glfwGetInstanceProcAddress(nullptr, "vkCreateInstance"));
        if (!create || create(&info, nullptr, &instance) != VK_SUCCESS)
            return false;
        struct Guard
        {
            VkInstance Handle;
            ~Guard()
            {
                reinterpret_cast<PFN_vkDestroyInstance>(glfwGetInstanceProcAddress(Handle, "vkDestroyInstance"))(
                    Handle, nullptr);
            }
        } guard {instance};
        auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
            glfwGetInstanceProcAddress(instance, "vkEnumeratePhysicalDevices"));
        auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
            glfwGetInstanceProcAddress(instance, "vkGetPhysicalDeviceProperties"));
        auto features = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
            glfwGetInstanceProcAddress(instance, "vkGetPhysicalDeviceFeatures2"));
        auto queues = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
            glfwGetInstanceProcAddress(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
        auto available = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
            glfwGetInstanceProcAddress(instance, "vkEnumerateDeviceExtensionProperties"));
        if (!features || enumerate(instance, &count, nullptr) != VK_SUCCESS)
            return false;
        std::vector<VkPhysicalDevice> devices(count);
        if (enumerate(instance, &count, devices.data()) != VK_SUCCESS)
            return false;
        for (auto device : devices)
        {
            VkPhysicalDeviceProperties props {};
            properties(device, &props);
            if (props.apiVersion < VK_API_VERSION_1_3)
                continue;
            VkPhysicalDeviceVulkan13Features modern {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
            VkPhysicalDeviceFeatures2        caps {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &modern};
            features(device, &caps);
            if (!modern.dynamicRendering || !modern.synchronization2 || !caps.features.independentBlend ||
                !caps.features.fillModeNonSolid)
                continue;
            if (available(device, nullptr, &count, nullptr) != VK_SUCCESS)
                continue;
            std::vector<VkExtensionProperties> names(count);
            if (available(device, nullptr, &count, names.data()) != VK_SUCCESS)
                continue;
            bool swap = false;
            for (const auto& name : names)
                if (std::strcmp(name.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0)
                    swap = true;
            if (!swap)
                continue;
            queues(device, &count, nullptr);
            std::vector<VkQueueFamilyProperties> families(count);
            queues(device, &count, families.data());
            constexpr auto required = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
            for (uint32_t i = 0; i < count; ++i)
                if (families[i].queueCount && (families[i].queueFlags & required) == required &&
                    glfwGetPhysicalDevicePresentationSupport(instance, device, i))
                    return true;
        }
        return false;
    }
} // namespace Kans::Hub
