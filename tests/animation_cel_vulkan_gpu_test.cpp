#include "animation/cel_vulkan_upload.h"
#include "animation/cel_vulkan_batch.h"
#include "animation/cel_vulkan_sink.h"
#include "animation/cel_workspace_session.h"
#include "layers/tile_types.h"
#include <vulkan/vulkan.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

using namespace animation;
static unsigned errors = 0;
static VKAPI_ATTR VkBool32 VKAPI_CALL diagnostic(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        ++errors; std::fprintf(stderr, "Vulkan validation: %s\n", data->pMessage);
    }
    return VK_FALSE;
}
static uint32_t memoryType(VkPhysicalDevice physical, uint32_t bits, VkMemoryPropertyFlags flags) {
    VkPhysicalDeviceMemoryProperties properties{}; vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    for (uint32_t i = 0; i < properties.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (properties.memoryTypes[i].propertyFlags & flags) == flags) return i;
    assert(false && "required memory type absent"); return 0;
}
struct Buffer { VkBuffer buffer{}; VkDeviceMemory memory{}; void* mapped{}; };
static Buffer makeHostBuffer(VkPhysicalDevice physical, VkDevice device, VkBufferUsageFlags usage, VkDeviceSize size) {
    Buffer b;
    VkBufferCreateInfo info{}; info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size; info.usage = usage; info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    assert(vkCreateBuffer(device, &info, nullptr, &b.buffer) == VK_SUCCESS);
    VkMemoryRequirements req{}; vkGetBufferMemoryRequirements(device, b.buffer, &req);
    VkMemoryAllocateInfo alloc{}; alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO; alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = memoryType(physical, req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    assert(vkAllocateMemory(device, &alloc, nullptr, &b.memory) == VK_SUCCESS);
    assert(vkBindBufferMemory(device, b.buffer, b.memory, 0) == VK_SUCCESS);
    assert(vkMapMemory(device, b.memory, 0, size, 0, &b.mapped) == VK_SUCCESS);
    return b;
}
struct Image { VkImage image{}; VkDeviceMemory memory{}; };
static Image makeImage(VkPhysicalDevice physical, VkDevice device) {
    Image image;
    VkImageCreateInfo info{}; info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = VK_IMAGE_TYPE_2D; info.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    info.extent = {256, 256, 1}; info.mipLevels = 1; info.arrayLayers = 1; info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE; info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    assert(vkCreateImage(device, &info, nullptr, &image.image) == VK_SUCCESS);
    VkMemoryRequirements req{}; vkGetImageMemoryRequirements(device, image.image, &req);
    VkMemoryAllocateInfo alloc{}; alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc.allocationSize = req.size; alloc.memoryTypeIndex = memoryType(physical, req.memoryTypeBits, 0);
    assert(vkAllocateMemory(device, &alloc, nullptr, &image.memory) == VK_SUCCESS);
    assert(vkBindImageMemory(device, image.image, image.memory, 0) == VK_SUCCESS);
    return image;
}
// This publisher simulates renderer ownership and explicit retirement. It does
// not draw or represent the Android renderer's threading/interop behavior.
struct TestPublisher final : CelVulkanPublisher {
    CelVulkanImageSet visible, retired;
    CelUploadInfo info{};
    bool reject = false;
    bool install(const CelUploadInfo& next, CelVulkanImageSet& ready) noexcept override {
        if (reject || !retired.vacant()) return false;
        retired.swap(visible); visible.swap(ready); info = next;
        return true;
    }
};
static std::vector<std::uint8_t> encodeTile(const std::uint8_t* bytes) {
    std::vector<std::uint8_t> encoded(LZ4_compressBound(TILE_BYTE_SIZE));
    const int n = LZ4_compress_default(reinterpret_cast<const char*>(bytes), reinterpret_cast<char*>(encoded.data()),
        static_cast<int>(TILE_BYTE_SIZE), static_cast<int>(encoded.size()));
    assert(n > 0); encoded.resize(static_cast<std::size_t>(n)); return encoded;
}
static void verifyImage(VkPhysicalDevice physical, VkDevice device, VkQueue queue, VkCommandPool pool,
                        VkImage image, const std::uint8_t* expected) {
    Buffer output = makeHostBuffer(physical, device, VK_BUFFER_USAGE_TRANSFER_DST_BIT, TILE_BYTE_SIZE);
    VkCommandBufferAllocateInfo alloc{}; alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc.commandPool = pool; alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; alloc.commandBufferCount = 1;
    VkCommandBuffer cmd{}; assert(vkAllocateCommandBuffers(device, &alloc, &cmd) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin{}; begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; assert(vkBeginCommandBuffer(cmd, &begin) == VK_SUCCESS);
    VkBufferImageCopy copy{}; copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; copy.imageExtent = {256, 256, 1};
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_GENERAL, output.buffer, 1, &copy);
    VkBufferMemoryBarrier barrier{}; barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = output.buffer; barrier.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &barrier, 0, nullptr);
    assert(vkEndCommandBuffer(cmd) == VK_SUCCESS);
    VkFenceCreateInfo fi{}; fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence{}; assert(vkCreateFence(device, &fi, nullptr, &fence) == VK_SUCCESS);
    VkSubmitInfo submit{}; submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO; submit.commandBufferCount = 1; submit.pCommandBuffers = &cmd;
    assert(vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    assert(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
    assert(std::memcmp(output.mapped, expected, TILE_BYTE_SIZE) == 0);
    vkDestroyFence(device, fence, nullptr);
    vkUnmapMemory(device, output.memory); vkDestroyBuffer(device, output.buffer, nullptr); vkFreeMemory(device, output.memory, nullptr);
    vkFreeCommandBuffers(device, pool, 1, &cmd);
}
static void testStorageToGpu(VkPhysicalDevice physical, VkDevice device, std::uint32_t family,
    VkQueue queue, VkCommandPool pool, const std::uint8_t* raw) {
    char temp[] = "/tmp/kravation-storage-vulkan-XXXXXX"; assert(mkdtemp(temp));
    std::filesystem::path root(temp);
    ProjectIndex index; index.width = 256; index.height = 256; index.settings = {4, 24, 1};
    index.tracks = {{1, "Ink", {}}};
    assert(commitCelProject(root, index) == CommitResult::Committed);
    auto first = encodeTile(raw), second = encodeTile(raw + TILE_BYTE_SIZE);
    auto editor = CelEditSession::open(root);
    assert(editor && editor->createCel(10) && editor->createCel(11));
    assert(editor->setTile(10, 0, 0, 1, first) && editor->setTile(11, 0, 0, 2, second));
    assert(editor->setExposure(1, 0, 1, 10) && editor->setExposure(1, 1, 1, 11));
    assert(editor->commit() == EditCommitResult::Committed); editor.reset();
    auto workspace = CelWorkspaceSession::open(root, 1, 0); assert(workspace);
    TestPublisher publisher; std::mutex queueMutex; std::atomic_bool cancelled{false};
    auto change = [&](Frame frame, VkDeviceSize budget) {
        SwitchResult result = SwitchResult::Closed;
        std::thread worker([&] {
            CelVulkanTileSink sink(physical, device, family, queue, queueMutex, budget, publisher, &cancelled);
            result = workspace->switchWithPreparedTiles(1, frame, sink);
        });
        worker.join(); return result;
    };
    constexpr VkDeviceSize budget = 64u * 1024u * 1024u;
    assert(change(0, budget) == SwitchResult::Switched && publisher.info.cel == 10 && publisher.visible.size() == 1);
    verifyImage(physical, device, queue, pool, publisher.visible.tiles()[0].image, raw);
    assert(change(1, 0) == SwitchResult::RendererFailed && workspace->frame() == 0 && publisher.info.cel == 10);
    cancelled = true;
    assert(change(1, budget) == SwitchResult::RendererFailed && workspace->frame() == 0 && publisher.info.cel == 10);
    cancelled = false;
    assert(workspace->setTile(0, 0, 3, second));
    publisher.reject = true;
    assert(change(1, budget) == SwitchResult::RendererFailed);
    assert(workspace->frame() == 0 && !workspace->dirty() && publisher.info.cel == 10);
    auto saved = CelEditSession::open(root); std::vector<std::uint8_t> disk;
    assert(saved && saved->readTile(10, 0, 0, disk) && disk == second); saved.reset();
    verifyImage(physical, device, queue, pool, publisher.visible.tiles()[0].image, raw);
    publisher.reject = false;
    assert(change(1, budget) == SwitchResult::Switched && publisher.info.cel == 11 && workspace->frame() == 1);
    assert(!publisher.retired.vacant()); publisher.retired.reset(); // earlier readback has completed
    verifyImage(physical, device, queue, pool, publisher.visible.tiles()[0].image, raw + TILE_BYTE_SIZE);
    { std::ofstream file(root / "animation/blobs/3.lz4", std::ios::binary | std::ios::trunc); file << "bad"; }
    assert(change(0, budget) == SwitchResult::InvalidTarget && workspace->frame() == 1 && publisher.info.cel == 11);
    std::filesystem::remove(root / "animation/blobs/3.lz4"); assert(putCelBlob(root, 3, second));
    assert(change(0, budget) == SwitchResult::Switched && publisher.info.cel == 10);
    publisher.retired.reset();
    verifyImage(physical, device, queue, pool, publisher.visible.tiles()[0].image, raw + TILE_BYTE_SIZE);
    assert(change(2, budget) == SwitchResult::Switched && publisher.info.cel == kBlankCel && publisher.visible.size() == 0);
    publisher.retired.reset(); publisher.visible.reset(); workspace.reset();
    std::filesystem::remove_all(root);
}

int main() {
    const char* layer = "VK_LAYER_KHRONOS_validation";
    const char* extension = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    VkApplicationInfo application{}; application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    application.pApplicationName = "Kravation cel upload test"; application.apiVersion = VK_API_VERSION_1_1;
    VkDebugUtilsMessengerCreateInfoEXT debug{}; debug.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    debug.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    debug.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
        VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    debug.pfnUserCallback = diagnostic;
    VkInstanceCreateInfo instanceInfo{}; instanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instanceInfo.pNext = &debug; instanceInfo.pApplicationInfo = &application;
    instanceInfo.enabledLayerCount = 1; instanceInfo.ppEnabledLayerNames = &layer;
    instanceInfo.enabledExtensionCount = 1; instanceInfo.ppEnabledExtensionNames = &extension;
    VkInstance instance{}; assert(vkCreateInstance(&instanceInfo, nullptr, &instance) == VK_SUCCESS);
    auto createMessenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
    auto destroyMessenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
    assert(createMessenger && destroyMessenger);
    VkDebugUtilsMessengerEXT messenger{}; assert(createMessenger(instance, &debug, nullptr, &messenger) == VK_SUCCESS);
    uint32_t physicalCount = 0; assert(vkEnumeratePhysicalDevices(instance, &physicalCount, nullptr) == VK_SUCCESS && physicalCount);
    std::vector<VkPhysicalDevice> physicals(physicalCount);
    assert(vkEnumeratePhysicalDevices(instance, &physicalCount, physicals.data()) == VK_SUCCESS);
    VkPhysicalDevice physical = physicals[0];
    VkFormatProperties format{}; vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R16G16B16A16_SFLOAT, &format);
    assert((format.optimalTilingFeatures & (VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
        VK_FORMAT_FEATURE_TRANSFER_DST_BIT)) == (VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
        VK_FORMAT_FEATURE_TRANSFER_DST_BIT));
    uint32_t familyCount = 0; vkGetPhysicalDeviceQueueFamilyProperties(physical, &familyCount, nullptr);
    std::vector<VkQueueFamilyProperties> families(familyCount); vkGetPhysicalDeviceQueueFamilyProperties(physical, &familyCount, families.data());
    uint32_t family = 0;
    while (family < familyCount && (families[family].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) !=
        (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ++family;
    assert(family < familyCount);
    float priority = 1.f;
    VkDeviceQueueCreateInfo queueInfo{}; queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queueInfo.queueFamilyIndex = family; queueInfo.queueCount = 1; queueInfo.pQueuePriorities = &priority;
    VkDeviceCreateInfo deviceInfo{}; deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    deviceInfo.queueCreateInfoCount = 1; deviceInfo.pQueueCreateInfos = &queueInfo;
    VkDevice device{}; assert(vkCreateDevice(physical, &deviceInfo, nullptr, &device) == VK_SUCCESS);
    VkQueue queue{}; vkGetDeviceQueue(device, family, 0, &queue);
    Buffer source = makeHostBuffer(physical, device, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 2 * TILE_BYTE_SIZE);
    Buffer dest = makeHostBuffer(physical, device, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 2 * TILE_BYTE_SIZE);
    auto* src = static_cast<std::uint8_t*>(source.mapped);
    for (std::size_t i = 0; i < 2 * TILE_BYTE_SIZE; ++i) src[i] = static_cast<std::uint8_t>((i * 37 + i / 17) & 255);
    std::memset(dest.mapped, 0, 2 * TILE_BYTE_SIZE);
    Image a = makeImage(physical, device), b = makeImage(physical, device);
    VkCommandPoolCreateInfo poolInfo{}; poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.queueFamilyIndex = family; VkCommandPool pool{}; assert(vkCreateCommandPool(device, &poolInfo, nullptr, &pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo commandInfo{}; commandInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    commandInfo.commandPool = pool; commandInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; commandInfo.commandBufferCount = 1;
    VkCommandBuffer cmd{}; assert(vkAllocateCommandBuffers(device, &commandInfo, &cmd) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin{}; begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; assert(vkBeginCommandBuffer(cmd, &begin) == VK_SUCCESS);
    VulkanCelUploadTile tiles[] = {{0, 0, a.image, 0}, {1, 0, b.image, TILE_BYTE_SIZE}};
    assert(recordVulkanCelUpload(cmd, source.buffer, 2 * TILE_BYTE_SIZE, 512, 256, tiles, 2));
    for (int i = 0; i < 2; ++i) {
        VkBufferImageCopy region{}; region.bufferOffset = static_cast<VkDeviceSize>(i) * TILE_BYTE_SIZE;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; region.imageExtent = {256, 256, 1};
        vkCmdCopyImageToBuffer(cmd, tiles[i].image, VK_IMAGE_LAYOUT_GENERAL, dest.buffer, 1, &region);
    }
    VkBufferMemoryBarrier host{}; host.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    host.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host.buffer = dest.buffer; host.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &host, 0, nullptr);
    assert(vkEndCommandBuffer(cmd) == VK_SUCCESS);
    VkFenceCreateInfo fenceInfo{}; fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence{}; assert(vkCreateFence(device, &fenceInfo, nullptr, &fence) == VK_SUCCESS);
    VkSubmitInfo submit{}; submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO; submit.commandBufferCount = 1; submit.pCommandBuffers = &cmd;
    assert(vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    assert(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
    assert(std::memcmp(source.mapped, dest.mapped, 2 * TILE_BYTE_SIZE) == 0);

    // Exercise the real resource-owning batch on the software Vulkan driver.
    {
        CelVulkanImageSet ready;
        CelVulkanUploadBatch batch;
        assert(batch.initialize(physical, device, family, 512, 256, 2, 64u * 1024u * 1024u) == VK_SUCCESS);
        assert(!batch.take(ready) && batch.poll() == VK_ERROR_INITIALIZATION_FAILED);
        assert(!batch.stage(0, 0, nullptr, TILE_BYTE_SIZE));
        assert(!batch.stage(2, 0, src, TILE_BYTE_SIZE));
        assert(!batch.stage(0, 0, src, TILE_BYTE_SIZE - 1));
        assert(batch.stage(0, 0, src, TILE_BYTE_SIZE));
        assert(!batch.stage(0, 0, src, TILE_BYTE_SIZE));
        assert(batch.submit(queue) == VK_ERROR_INITIALIZATION_FAILED); // incomplete, retryable
        assert(batch.stage(1, 0, src + TILE_BYTE_SIZE, TILE_BYTE_SIZE));
        assert(batch.submit(queue) == VK_SUCCESS);
        assert(!batch.stage(0, 0, src, TILE_BYTE_SIZE));
        assert(!batch.take(ready)); // only wait/poll can mark completion
        assert(batch.wait(UINT64_MAX) == VK_SUCCESS);
        assert(batch.take(ready) && ready.size() == 2 && !ready.vacant());
        assert(!batch.take(ready));
        assert(ready.tiles()[0].x == 0 && ready.tiles()[1].x == 1);
        // An allocation failure must not touch the prior published set.
        CelVulkanUploadBatch tooSmall;
        assert(tooSmall.initialize(physical, device, family, 256, 256, 1, 0) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
        assert(ready.size() == 2 && ready.tiles()[0].image != VK_NULL_HANDLE);
        // Copy the owned images back to verify both tile contents byte-for-byte.
        Buffer result = makeHostBuffer(physical, device, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 2 * TILE_BYTE_SIZE);
        VkCommandBuffer cmd2{}; assert(vkAllocateCommandBuffers(device, &commandInfo, &cmd2) == VK_SUCCESS);
        assert(vkBeginCommandBuffer(cmd2, &begin) == VK_SUCCESS);
        for (int i = 0; i < 2; ++i) {
            VkBufferImageCopy region{}; region.bufferOffset = static_cast<VkDeviceSize>(i) * TILE_BYTE_SIZE;
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; region.imageExtent = {256, 256, 1};
            vkCmdCopyImageToBuffer(cmd2, ready.tiles()[i].image, VK_IMAGE_LAYOUT_GENERAL, result.buffer, 1, &region);
        }
        VkBufferMemoryBarrier host2 = host; host2.buffer = result.buffer;
        vkCmdPipelineBarrier(cmd2, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &host2, 0, nullptr);
        assert(vkEndCommandBuffer(cmd2) == VK_SUCCESS);
        VkFence fence2{}; assert(vkCreateFence(device, &fenceInfo, nullptr, &fence2) == VK_SUCCESS);
        VkSubmitInfo submit2 = submit; submit2.pCommandBuffers = &cmd2;
        assert(vkQueueSubmit(queue, 1, &submit2, fence2) == VK_SUCCESS);
        assert(vkWaitForFences(device, 1, &fence2, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
        assert(std::memcmp(source.mapped, result.mapped, 2 * TILE_BYTE_SIZE) == 0);
        vkDestroyFence(device, fence2, nullptr);
        vkUnmapMemory(device, result.memory); vkDestroyBuffer(device, result.buffer, nullptr); vkFreeMemory(device, result.memory, nullptr);
        ready.reset(); // consumer fence has completed
        CelVulkanUploadBatch blank; CelVulkanImageSet empty;
        assert(blank.initialize(physical, device, family, 512, 256, 0, 0) == VK_SUCCESS);
        assert(blank.submit(VK_NULL_HANDLE) == VK_SUCCESS && blank.take(empty) && empty.size() == 0);
        empty.reset();
        // A pending batch may be abandoned; its destructor waits for its fence.
        CelVulkanUploadBatch pending;
        assert(pending.initialize(physical, device, family, 256, 256, 1, 64u * 1024u * 1024u) == VK_SUCCESS);
        assert(pending.stage(0, 0, src, TILE_BYTE_SIZE) && pending.submit(queue) == VK_SUCCESS);
    }
    testStorageToGpu(physical, device, family, queue, pool, src);
    vkDestroyFence(device, fence, nullptr); vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyImage(device, a.image, nullptr); vkFreeMemory(device, a.memory, nullptr);
    vkDestroyImage(device, b.image, nullptr); vkFreeMemory(device, b.memory, nullptr);
    vkUnmapMemory(device, source.memory); vkDestroyBuffer(device, source.buffer, nullptr); vkFreeMemory(device, source.memory, nullptr);
    vkUnmapMemory(device, dest.memory); vkDestroyBuffer(device, dest.buffer, nullptr); vkFreeMemory(device, dest.memory, nullptr);
    vkDestroyDevice(device, nullptr);
    destroyMessenger(instance, messenger, nullptr); vkDestroyInstance(instance, nullptr);
    assert(errors == 0);
    std::cout << "animation cel Vulkan GPU upload/readback passed with validation\n";
}
