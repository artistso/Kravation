#include "core/vulkan_context.h"
#include "interop/sync_file_wait.h"

#include "diag/diag_android.h"

#include <unistd.h>
#include <cstdio>
#include <cstring>

#define LOGI(...) KLOG_I("VulkanContext", __VA_ARGS__)
#define LOGW(...) KLOG_W("VulkanContext", __VA_ARGS__)
#define LOGE(...) KLOG_E("VulkanContext", __VA_ARGS__)

namespace {

bool hasExtension(const std::vector<VkExtensionProperties>& props, const char* name) {
    for (const auto& p : props) {
        if (std::strcmp(p.extensionName, name) == 0) {
            return true;
        }
    }
    return false;
}

} // namespace

bool VulkanContext::initialize(bool enableValidationLayers) {
    if (device != VK_NULL_HANDLE) {
        return true;
    }

    // 1. Enumerate available instance extensions and create Vulkan 1.1 Instance
    uint32_t availInstExtCount = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &availInstExtCount, nullptr);
    std::vector<VkExtensionProperties> availInstExts(availInstExtCount);
    if (availInstExtCount > 0) {
        vkEnumerateInstanceExtensionProperties(nullptr, &availInstExtCount, availInstExts.data());
    }

    const char* desiredInstExts[] = {
        VK_KHR_SURFACE_EXTENSION_NAME,
        VK_KHR_ANDROID_SURFACE_EXTENSION_NAME,
        VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME,
        VK_KHR_EXTERNAL_SEMAPHORE_CAPABILITIES_EXTENSION_NAME,
    };
    std::vector<const char*> instanceExts;
    for (const char* ext : desiredInstExts) {
        if (hasExtension(availInstExts, ext)) {
            instanceExts.push_back(ext);
        }
    }

    std::vector<const char*> validationLayers;
    if (enableValidationLayers) {
        uint32_t layerCount = 0;
        vkEnumerateInstanceLayerProperties(&layerCount, nullptr);
        std::vector<VkLayerProperties> layers(layerCount);
        if (layerCount > 0) {
            vkEnumerateInstanceLayerProperties(&layerCount, layers.data());
        }
        for (const auto& l : layers) {
            if (std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation") == 0) {
                validationLayers.push_back("VK_LAYER_KHRONOS_validation");
                break;
            }
        }
    }

    VkApplicationInfo appInfo = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "Kravation",
        .applicationVersion = VK_MAKE_VERSION(0, 1, 0),
        .pEngineName = "KravationValkyrie",
        .engineVersion = VK_MAKE_VERSION(0, 1, 0),
        .apiVersion = VK_API_VERSION_1_1,
    };

    VkInstanceCreateInfo instInfo = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &appInfo,
        .enabledLayerCount = static_cast<uint32_t>(validationLayers.size()),
        .ppEnabledLayerNames = validationLayers.data(),
        .enabledExtensionCount = static_cast<uint32_t>(instanceExts.size()),
        .ppEnabledExtensionNames = instanceExts.data(),
    };

    if (vkCreateInstance(&instInfo, nullptr, &instance) != VK_SUCCESS) {
        LOGE("Failed to create VkInstance");
        return false;
    }

    // 2. Select Physical GPU (Adreno / Mali / Xclipse)
    uint32_t gpuCount = 0;
    vkEnumeratePhysicalDevices(instance, &gpuCount, nullptr);
    if (gpuCount == 0) {
        LOGE("No Vulkan physical devices found");
        return false;
    }
    std::vector<VkPhysicalDevice> gpus(gpuCount);
    vkEnumeratePhysicalDevices(instance, &gpuCount, gpus.data());
    physicalDevice = gpus[0];

    for (VkPhysicalDevice candidate : gpus) {
        VkPhysicalDeviceProperties candidateProps{};
        vkGetPhysicalDeviceProperties(candidate, &candidateProps);
        if (candidateProps.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ||
            candidateProps.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            physicalDevice = candidate;
            break;
        }
    }

    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(physicalDevice, &props);
    char gpuLabel[256];
    std::snprintf(
        gpuLabel,
        sizeof(gpuLabel),
        "%s (VK %u.%u)",
        props.deviceName,
        VK_VERSION_MAJOR(props.apiVersion),
        VK_VERSION_MINOR(props.apiVersion)
    );
    gpuName = gpuLabel;
    LOGI("Selected Tablet GPU: %s", gpuName.c_str());

    // 3. Find Unified Graphics + Compute Queue Family
    uint32_t qFamilyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &qFamilyCount, nullptr);
    std::vector<VkQueueFamilyProperties> qFamilies(qFamilyCount);
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &qFamilyCount, qFamilies.data());

    bool foundQueue = false;
    for (uint32_t i = 0; i < qFamilyCount; ++i) {
        constexpr VkQueueFlags kRequiredFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
        if ((qFamilies[i].queueFlags & kRequiredFlags) == kRequiredFlags) {
            graphicsComputeQueueFamily = i;
            foundQueue = true;
            break;
        }
    }
    if (!foundQueue) {
        LOGE("No combined Graphics + Compute queue family found");
        return false;
    }

    // 4. Enumerate Device Extensions & Enable AHardwareBuffer Interop + Bindless Indexing
    uint32_t devExtCount = 0;
    vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &devExtCount, nullptr);
    std::vector<VkExtensionProperties> availDevExts(devExtCount);
    if (devExtCount > 0) {
        vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &devExtCount, availDevExts.data());
    }

    if (!hasExtension(availDevExts, VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME) ||
        !hasExtension(availDevExts, VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME)) {
        LOGE("Required Android AHardwareBuffer / External Semaphore FD Vulkan extensions missing");
        return false;
    }

    const char* desiredDevExts[] = {
        VK_KHR_SWAPCHAIN_EXTENSION_NAME,
        VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME,
        VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME,
        VK_KHR_EXTERNAL_SEMAPHORE_EXTENSION_NAME,
        VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME,
        VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME,
        VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME,
        VK_KHR_SAMPLER_YCBCR_CONVERSION_EXTENSION_NAME,
        VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME,
        VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME,
    };

    std::vector<const char*> enabledDevExts;
    for (const char* ext : desiredDevExts) {
        if (hasExtension(availDevExts, ext)) {
            enabledDevExts.push_back(ext);
        }
    }

    hasForeignQueueFamily = hasExtension(availDevExts, VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME);
    hasDescriptorIndexing = hasExtension(availDevExts, VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME);

    VkPhysicalDeviceDescriptorIndexingFeaturesEXT supportedIndexing = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES_EXT,
    };
    VkPhysicalDeviceFeatures2 supportedFeatures2 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = hasDescriptorIndexing ? &supportedIndexing : nullptr,
    };
    vkGetPhysicalDeviceFeatures2(physicalDevice, &supportedFeatures2);
    bindlessCompositeReady = hasDescriptorIndexing &&
        supportedIndexing.shaderSampledImageArrayNonUniformIndexing &&
        supportedIndexing.descriptorBindingPartiallyBound;

    VkPhysicalDeviceDescriptorIndexingFeaturesEXT enabledIndexing = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES_EXT,
        .shaderSampledImageArrayNonUniformIndexing = supportedIndexing.shaderSampledImageArrayNonUniformIndexing,
        .descriptorBindingPartiallyBound = supportedIndexing.descriptorBindingPartiallyBound,
        .runtimeDescriptorArray = supportedIndexing.runtimeDescriptorArray,
    };

    VkPhysicalDeviceFeatures2 enabledFeatures2 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = hasDescriptorIndexing ? &enabledIndexing : nullptr,
    };

    float queuePriority = 1.0f;
    VkDeviceQueueCreateInfo queueInfo = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = graphicsComputeQueueFamily,
        .queueCount = 1,
        .pQueuePriorities = &queuePriority,
    };

    VkDeviceCreateInfo devInfo = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext = &enabledFeatures2,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &queueInfo,
        .enabledExtensionCount = static_cast<uint32_t>(enabledDevExts.size()),
        .ppEnabledExtensionNames = enabledDevExts.data(),
    };

    if (vkCreateDevice(physicalDevice, &devInfo, nullptr, &device) != VK_SUCCESS) {
        LOGE("Failed to create VkDevice with AHardwareBuffer & Bindless extensions");
        return false;
    }

    vkGetDeviceQueue(device, graphicsComputeQueueFamily, 0, &graphicsComputeQueue);

    // 5. Load External Sync FD & AHardwareBuffer Extension Entrypoints
    pfnImportSemaphoreFdKHR = reinterpret_cast<PFN_vkImportSemaphoreFdKHR>(
        vkGetDeviceProcAddr(device, "vkImportSemaphoreFdKHR"));
    pfnGetSemaphoreFdKHR = reinterpret_cast<PFN_vkGetSemaphoreFdKHR>(
        vkGetDeviceProcAddr(device, "vkGetSemaphoreFdKHR"));
    pfnGetAhbPropertiesANDROID = reinterpret_cast<PFN_vkGetAndroidHardwareBufferPropertiesANDROID>(
        vkGetDeviceProcAddr(device, "vkGetAndroidHardwareBufferPropertiesANDROID"));

    if (!pfnImportSemaphoreFdKHR || !pfnGetSemaphoreFdKHR || !pfnGetAhbPropertiesANDROID) {
        LOGE("Failed to resolve Vulkan external FD / AHardwareBuffer proc addresses");
        return false;
    }

    // 6. Create Resettable Command Pool & Sync Semaphores
    VkCommandPoolCreateInfo poolInfo = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = graphicsComputeQueueFamily,
    };
    if (vkCreateCommandPool(device, &poolInfo, nullptr, &commandPool) != VK_SUCCESS) {
        LOGE("Failed to create VkCommandPool");
        return false;
    }

    VkSemaphoreCreateInfo importSemInfo = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
    };
    if (vkCreateSemaphore(device, &importSemInfo, nullptr, &strokeReadySemaphore) != VK_SUCCESS) {
        LOGE("Failed to create strokeReadySemaphore");
        return false;
    }

    VkExportSemaphoreCreateInfo exportSemExt = {
        .sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
    };
    VkSemaphoreCreateInfo exportSemInfo = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
        .pNext = &exportSemExt,
    };
    if (vkCreateSemaphore(device, &exportSemInfo, nullptr, &commitDoneSemaphore) != VK_SUCCESS) {
        LOGW("Exportable SYNC_FD semaphore unavailable on driver; creating standard semaphore");
        exportSemInfo.pNext = nullptr;
        if (vkCreateSemaphore(device, &exportSemInfo, nullptr, &commitDoneSemaphore) != VK_SUCCESS) {
            LOGE("Failed to create commitDoneSemaphore");
            return false;
        }
    }

    LOGI("VulkanContext initialized successfully (foreignQueue=%d, bindless=%d, composite=%d)",
         hasForeignQueueFamily ? 1 : 0,
         hasDescriptorIndexing ? 1 : 0,
         bindlessCompositeReady ? 1 : 0);
    return true;
}

NativeFenceImport VulkanContext::importEglFenceIntoSemaphore(int syncFd) {
    auto result = importNativeFenceOrWait(syncFd,
        [&](int fd) {
            if (device == VK_NULL_HANDLE) return NativeFenceImportAttempt::Fatal;
            if (!pfnImportSemaphoreFdKHR || strokeReadySemaphore == VK_NULL_HANDLE) return NativeFenceImportAttempt::RetryOnCpu;
            VkImportSemaphoreFdInfoKHR info = {
                .sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR,
                .semaphore = strokeReadySemaphore,
                .flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT,
                .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
                .fd = fd,
            };
            VkResult imported = pfnImportSemaphoreFdKHR(device, &info);
            if (imported != VK_SUCCESS) LOGE("vkImportSemaphoreFdKHR failed (%d); waiting on fd", static_cast<int>(imported));
            if (imported == VK_SUCCESS) return NativeFenceImportAttempt::Transferred;
            return imported == VK_ERROR_DEVICE_LOST ? NativeFenceImportAttempt::Fatal : NativeFenceImportAttempt::RetryOnCpu;
        }, waitForSuccessfulSyncFile, [](int fd) { close(fd); });
    if (result == NativeFenceImport::Failed) LOGE("GLES fence completion could not be established");
    return result;
}

int VulkanContext::exportSemaphoreSyncFd(VkSemaphore semaphore) {
    if (!pfnGetSemaphoreFdKHR || device == VK_NULL_HANDLE || semaphore == VK_NULL_HANDLE) {
        return -1;
    }

    VkSemaphoreGetFdInfoKHR getFdInfo = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,
        .semaphore = semaphore,
        .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
    };

    int exportedFd = -1;
    if (pfnGetSemaphoreFdKHR(device, &getFdInfo, &exportedFd) != VK_SUCCESS) {
        return -1;
    }
    return exportedFd;
}

uint32_t VulkanContext::findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags requiredFlags) const {
    VkPhysicalDeviceMemoryProperties memProps{};
    vkGetPhysicalDeviceMemoryProperties(physicalDevice, &memProps);
    for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) != 0 &&
            (memProps.memoryTypes[i].propertyFlags & requiredFlags) == requiredFlags) {
            return i;
        }
    }
    // Fallback to first compatible bit if exact property flags weren't matched
    if (typeBits != 0) {
        return static_cast<uint32_t>(__builtin_ctz(typeBits));
    }
    return 0;
}

VkCommandBuffer VulkanContext::beginSingleTimeCommands() {
    VkCommandBufferAllocateInfo allocInfo = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = commandPool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };

    VkCommandBuffer cmdBuf = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(device, &allocInfo, &cmdBuf);

    VkCommandBufferBeginInfo beginInfo = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    vkBeginCommandBuffer(cmdBuf, &beginInfo);
    return cmdBuf;
}

void VulkanContext::endSingleTimeCommands(VkCommandBuffer cmdBuf, VkSemaphore waitSem) {
    vkEndCommandBuffer(cmdBuf);

    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo submitInfo = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount = (waitSem != VK_NULL_HANDLE) ? 1u : 0u,
        .pWaitSemaphores = (waitSem != VK_NULL_HANDLE) ? &waitSem : nullptr,
        .pWaitDstStageMask = (waitSem != VK_NULL_HANDLE) ? &waitStage : nullptr,
        .commandBufferCount = 1,
        .pCommandBuffers = &cmdBuf,
    };

    VkFenceCreateInfo fenceInfo = {
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
    };
    VkFence fence = VK_NULL_HANDLE;
    vkCreateFence(device, &fenceInfo, nullptr, &fence);

    queueSync.submit(graphicsComputeQueue, 1, &submitInfo, fence);
    vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX);

    vkDestroyFence(device, fence, nullptr);
    vkFreeCommandBuffers(device, commandPool, 1, &cmdBuf);
}

void VulkanContext::destroy() {
    if (device != VK_NULL_HANDLE) {
        queueSync.waitDeviceIdle(device);

        if (commitDoneSemaphore != VK_NULL_HANDLE) {
            vkDestroySemaphore(device, commitDoneSemaphore, nullptr);
            commitDoneSemaphore = VK_NULL_HANDLE;
        }
        if (strokeReadySemaphore != VK_NULL_HANDLE) {
            vkDestroySemaphore(device, strokeReadySemaphore, nullptr);
            strokeReadySemaphore = VK_NULL_HANDLE;
        }
        if (commandPool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(device, commandPool, nullptr);
            commandPool = VK_NULL_HANDLE;
        }
        vkDestroyDevice(device, nullptr);
        device = VK_NULL_HANDLE;
    }

    if (instance != VK_NULL_HANDLE) {
        vkDestroyInstance(instance, nullptr);
        instance = VK_NULL_HANDLE;
    }
    physicalDevice = VK_NULL_HANDLE;
}
