#pragma once

#include "core/vulkan_queue_sync.h"
#include "interop/native_fence_import.h"
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>
#include <cstdint>
#include <string>
#include <vector>

class VulkanContext {
public:
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;

    uint32_t graphicsComputeQueueFamily = 0;
    VkQueue graphicsComputeQueue = VK_NULL_HANDLE;
    // Every host submitter to this queue, including cel workers, must use this
    // same lock. Command pools, shared semaphores and GPU dependencies still
    // require their own synchronization. Stop workers before device teardown.
    VulkanQueueSync queueSync;
    VkCommandPool commandPool = VK_NULL_HANDLE;

    // Reusable semaphore for importing OpenGL ES front-buffer stroke commit fences
    VkSemaphore strokeReadySemaphore = VK_NULL_HANDLE;
    // Exportable semaphore signaled when Vulkan finishes compositing a committed stroke
    VkSemaphore commitDoneSemaphore = VK_NULL_HANDLE;

    bool hasForeignQueueFamily = false;
    bool hasDescriptorIndexing = false;
    // Extension plus partially-bound and non-uniform sampled-image indexing.
    bool bindlessCompositeReady = false;
    std::string gpuName = "Uninitialized";

    // Dynamically loaded extension function pointers
    PFN_vkImportSemaphoreFdKHR pfnImportSemaphoreFdKHR = nullptr;
    PFN_vkGetSemaphoreFdKHR pfnGetSemaphoreFdKHR = nullptr;
    PFN_vkGetAndroidHardwareBufferPropertiesANDROID pfnGetAhbPropertiesANDROID = nullptr;

    bool initialize(bool enableValidationLayers = false);
    void destroy();

    // Consumes syncFd. Successful import requires a queue semaphore wait;
    // otherwise a checked, potentially blocking CPU fallback establishes
    // completion. Failed means the caller MUST NOT submit shared-surface work.
    NativeFenceImport importEglFenceIntoSemaphore(int syncFd);

    // Exports a Vulkan semaphore signal as a native Android sync FD for EGL / LiteRT handoff.
    int exportSemaphoreSyncFd(VkSemaphore semaphore);

    // Helper to find VRAM / Host-Visible memory type indices
    uint32_t findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags requiredFlags) const;

    // Single-time command buffer helpers for tile clear & layout transitions
    VkCommandBuffer beginSingleTimeCommands();
    void endSingleTimeCommands(VkCommandBuffer cmdBuf, VkSemaphore waitSem = VK_NULL_HANDLE);
};
