#include "animation/cel_vulkan_batch.h"
#include "animation/cel_vulkan_readback_batch.h"
#include "animation/cel_vulkan_sink.h"
#include "animation/cel_vulkan_publication.h"
#include "animation/cel_vulkan_stage.h"
#include "animation/cel_vulkan_stroke.h"
#include "animation/cel_vulkan_blank.h"
#include "animation/cel_vulkan_composite.h"
#include "layers/tile_types.h"
#include <cassert>
#include <algorithm>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <vector>
using namespace animation;
template<class T> T id(std::uintptr_t n) { if constexpr (std::is_pointer_v<T>) return reinterpret_cast<T>(n); else return static_cast<T>(n); }
static uintptr_t nextId = 100;
static int failAt = 0, calls = 0, images = 0, buffers = 0, pools = 0, fences = 0, waits = 0;
static bool pending = false;
static VkResult waitOverride = VK_SUCCESS;
static std::mutex waitGateMutex;
static std::condition_variable waitGateCv;
static bool blockNextWait = false, waitEntered = false, releaseWait = false;
static std::unordered_map<VkImageView, VkImage> imageViews;
static std::unordered_map<VkBuffer, VkDeviceSize> bufferSizes;
static std::unordered_map<VkBuffer, VkDeviceMemory> bufferMemory;
static bool checkBlankUpload = false;
static int blankCopies = 0;
static std::string strokeCommands;
static VkImageView recordedTarget = VK_NULL_HANDLE;
static FallbackCompositePush recordedComposite{};
static std::unordered_map<VkDeviceMemory, std::vector<std::uint8_t>> allocations;
static bool fail() { return ++calls == failAt; }
extern "C" {
VKAPI_ATTR void VKAPI_CALL vkUpdateDescriptorSets(VkDevice, uint32_t count, const VkWriteDescriptorSet* writes,
    uint32_t copies, const VkCopyDescriptorSet*) {
    assert((count == 2 || count == 4) && copies == 0 && writes[0].dstBinding == 0 && writes[1].dstBinding == 1);
    if (count == 2) {
        assert(writes[0].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && writes[1].descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
    } else {
        assert(writes[0].descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER &&
               writes[2].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && writes[3].dstBinding == 3 &&
               writes[0].pImageInfo->imageView == writes[1].pImageInfo->imageView);
    }
    recordedTarget = writes[0].pImageInfo->imageView;
    assert(imageViews.count(recordedTarget)); strokeCommands += 'u';
}
VKAPI_ATTR void VKAPI_CALL vkCmdBindPipeline(VkCommandBuffer, VkPipelineBindPoint, VkPipeline) { strokeCommands += 'p'; }
VKAPI_ATTR void VKAPI_CALL vkCmdBindDescriptorSets(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout,
    uint32_t, uint32_t, const VkDescriptorSet*, uint32_t, const uint32_t*) { strokeCommands += 'd'; }
VKAPI_ATTR void VKAPI_CALL vkCmdPushConstants(VkCommandBuffer, VkPipelineLayout, VkShaderStageFlags,
    uint32_t, uint32_t size, const void* data) {
    assert(size == sizeof(StrokeCommitPush) || size == sizeof(FallbackCompositePush));
    if (size == sizeof(FallbackCompositePush)) std::memcpy(&recordedComposite, data, size);
    strokeCommands += 'c';
}
VKAPI_ATTR void VKAPI_CALL vkCmdDispatch(VkCommandBuffer, uint32_t x, uint32_t y, uint32_t z) {
    assert(((x == 32 && y == 32) || (x == 16 && y == 16)) && z == 1); strokeCommands += 's';
}
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice, VkFormat, VkFormatProperties* p) {
    *p = {}; p->optimalTilingFeatures = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
        VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
}
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* p) {
    *p = {}; p->memoryTypeCount = 1; p->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateImage(VkDevice, const VkImageCreateInfo*, const VkAllocationCallbacks*, VkImage* out) {
    if (fail()) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *out = id<VkImage>(nextId++); ++images; return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyImage(VkDevice, VkImage image, const VkAllocationCallbacks*) {
    assert(!pending); for (const auto& view : imageViews) assert(view.second != image); --images;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateImageView(VkDevice, const VkImageViewCreateInfo* info, const VkAllocationCallbacks*, VkImageView* out) {
    if (fail()) return VK_ERROR_OUT_OF_HOST_MEMORY;
    assert(info->format == VK_FORMAT_R16G16B16A16_SFLOAT && info->image != VK_NULL_HANDLE);
    *out = id<VkImageView>(nextId++); imageViews.emplace(*out, info->image); return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyImageView(VkDevice, VkImageView view, const VkAllocationCallbacks*) {
    assert(!pending && imageViews.erase(view) == 1);
}
VKAPI_ATTR void VKAPI_CALL vkGetImageMemoryRequirements(VkDevice, VkImage, VkMemoryRequirements* r) {
    *r = {}; r->size = TILE_BYTE_SIZE; r->alignment = 256; r->memoryTypeBits = 1;
}
VKAPI_ATTR VkResult VKAPI_CALL vkAllocateMemory(VkDevice, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks*, VkDeviceMemory* out) {
    if (fail()) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *out = id<VkDeviceMemory>(nextId++); allocations.emplace(*out, std::vector<std::uint8_t>(info->allocationSize)); return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkFreeMemory(VkDevice, VkDeviceMemory mem, const VkAllocationCallbacks*) { assert(!pending); assert(allocations.erase(mem) == 1); }
VKAPI_ATTR VkResult VKAPI_CALL vkBindImageMemory(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize) { return fail() ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateBuffer(VkDevice, const VkBufferCreateInfo* info, const VkAllocationCallbacks*, VkBuffer* out) {
    if (fail()) return VK_ERROR_OUT_OF_HOST_MEMORY;
    *out = id<VkBuffer>(nextId++); bufferSizes[*out] = info->size; ++buffers; return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyBuffer(VkDevice, VkBuffer buffer, const VkAllocationCallbacks*) { assert(!pending); assert(bufferSizes.erase(buffer) == 1); bufferMemory.erase(buffer); --buffers; }
VKAPI_ATTR void VKAPI_CALL vkGetBufferMemoryRequirements(VkDevice, VkBuffer buffer, VkMemoryRequirements* r) {
    *r = {}; r->size = bufferSizes.at(buffer); r->alignment = 256; r->memoryTypeBits = 1;
}
VKAPI_ATTR VkResult VKAPI_CALL vkBindBufferMemory(VkDevice, VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize) {
    if (fail()) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    bufferMemory[buffer] = memory; return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkMapMemory(VkDevice, VkDeviceMemory mem, VkDeviceSize, VkDeviceSize, VkMemoryMapFlags, void** out) {
    if (fail()) return VK_ERROR_MEMORY_MAP_FAILED;
    if (checkBlankUpload) std::fill(allocations.at(mem).begin(), allocations.at(mem).end(), 0xa5);
    *out = allocations.at(mem).data(); return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkUnmapMemory(VkDevice, VkDeviceMemory) { assert(!pending); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateCommandPool(VkDevice, const VkCommandPoolCreateInfo*, const VkAllocationCallbacks*, VkCommandPool* out) {
    if (fail()) return VK_ERROR_OUT_OF_HOST_MEMORY;
    *out = id<VkCommandPool>(nextId++); ++pools; return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyCommandPool(VkDevice, VkCommandPool, const VkAllocationCallbacks*) { assert(!pending); --pools; }
VKAPI_ATTR VkResult VKAPI_CALL vkAllocateCommandBuffers(VkDevice, const VkCommandBufferAllocateInfo*, VkCommandBuffer* out) {
    if (fail()) return VK_ERROR_OUT_OF_HOST_MEMORY;
    *out = id<VkCommandBuffer>(nextId++); return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateFence(VkDevice, const VkFenceCreateInfo*, const VkAllocationCallbacks*, VkFence* out) {
    if (fail()) return VK_ERROR_OUT_OF_HOST_MEMORY;
    *out = id<VkFence>(nextId++); ++fences; return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyFence(VkDevice, VkFence, const VkAllocationCallbacks*) { assert(!pending); --fences; }
VKAPI_ATTR VkResult VKAPI_CALL vkBeginCommandBuffer(VkCommandBuffer, const VkCommandBufferBeginInfo*) { return fail() ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL vkEndCommandBuffer(VkCommandBuffer) { return fail() ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS; }
VKAPI_ATTR void VKAPI_CALL vkCmdPipelineBarrier(VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags, VkDependencyFlags,
    uint32_t, const VkMemoryBarrier*, uint32_t, const VkBufferMemoryBarrier*, uint32_t, const VkImageMemoryBarrier*) {}
VKAPI_ATTR void VKAPI_CALL vkCmdCopyBufferToImage(VkCommandBuffer, VkBuffer buffer, VkImage, VkImageLayout,
    uint32_t count, const VkBufferImageCopy* regions) {
    if (!checkBlankUpload) return;
    const auto& bytes = allocations.at(bufferMemory.at(buffer));
    for (uint32_t i = 0; i < count; ++i) {
        const auto offset = static_cast<std::size_t>(regions[i].bufferOffset);
        assert(offset <= bytes.size() && TILE_BYTE_SIZE <= bytes.size() - offset);
        assert(std::all_of(bytes.begin() + offset, bytes.begin() + offset + TILE_BYTE_SIZE,
                           [](std::uint8_t b) { return b == 0; }));
        ++blankCopies;
    }
}
VKAPI_ATTR void VKAPI_CALL vkCmdCopyImageToBuffer(VkCommandBuffer, VkImage, VkImageLayout, VkBuffer, uint32_t, const VkBufferImageCopy*) {}
VKAPI_ATTR VkResult VKAPI_CALL vkQueueSubmit(VkQueue, uint32_t, const VkSubmitInfo*, VkFence) {
    if (fail()) return VK_ERROR_OUT_OF_HOST_MEMORY;
    pending = true; return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkGetFenceStatus(VkDevice, VkFence) { return pending ? VK_NOT_READY : VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL vkWaitForFences(VkDevice, uint32_t, const VkFence*, VkBool32, uint64_t timeout) {
    ++waits;
    {
        std::unique_lock<std::mutex> lock(waitGateMutex);
        if (blockNextWait) {
            blockNextWait = false; waitEntered = true; waitGateCv.notify_all();
            waitGateCv.wait(lock, [] { return releaseWait; });
        }
    }
    if (waitOverride != VK_SUCCESS) {
        const VkResult result = waitOverride;
        waitOverride = VK_SUCCESS;
        if (result == VK_ERROR_DEVICE_LOST) pending = false;
        return result;
    }
    if (timeout == 0 && pending) return VK_TIMEOUT;
    pending = false; return VK_SUCCESS;
}
}
struct MockPublisher final : CelVulkanPublisher {
    CelVulkanImageSet visible, retired;
    CelUploadInfo current{};
    bool reject = false, doNotConsume = false;
    bool install(const CelUploadInfo& info, CelVulkanImageSet& ready) noexcept override {
        if (reject || !retired.vacant()) return false;
        if (doNotConsume) return true; // intentionally violate contract to test fail-closed check
        retired.swap(visible); visible.swap(ready); current = info;
        return true;
    }
};

static void clean() { assert(!pending && images == 0 && buffers == 0 && pools == 0 && fences == 0 && allocations.empty() && imageViews.empty() && bufferSizes.empty() && bufferMemory.empty()); }
int main() {
    auto physical = id<VkPhysicalDevice>(1); auto device = id<VkDevice>(2); auto queue = id<VkQueue>(3);
    std::vector<std::uint8_t> raw(TILE_BYTE_SIZE, 42);
    CelVulkanReadbackBatch::Source source{0, 0, id<VkImage>(44)};
    // All partially initialized readback resources must be reclaimed.
    for (int point = 1; point <= 10; ++point) {
        calls = 0; failAt = point;
        {
            CelVulkanReadbackBatch batch;
            VkResult result = batch.initialize(physical, device, 0, 256, 256, &source, 1, 8 * TILE_BYTE_SIZE);
            if (result == VK_SUCCESS) result = batch.submit(queue);
            assert(result != VK_SUCCESS);
        }
        clean();
    }
    failAt = 0; calls = 0;
    {
        CelVulkanReadbackBatch batch;
        assert(batch.initialize(physical, device, 0, 256, 256, &source, 1, TILE_BYTE_SIZE - 1) == VK_ERROR_OUT_OF_HOST_MEMORY);
    }
    clean();
    {
        CelVulkanReadbackBatch batch;
        CelVulkanReadbackBatch::Source duplicate[]{{0, 0, id<VkImage>(44)}, {0, 0, id<VkImage>(45)}};
        assert(batch.initialize(physical, device, 0, 512, 256, duplicate, 2, 8 * TILE_BYTE_SIZE) == VK_ERROR_INITIALIZATION_FAILED);
        assert(batch.initialize(physical, device, 0, 256, 256, &source, 1, 8 * TILE_BYTE_SIZE) == VK_SUCCESS);
        const std::uint8_t* pixels = reinterpret_cast<const std::uint8_t*>(1);
        assert(!batch.pixels(0, pixels) && pixels == reinterpret_cast<const std::uint8_t*>(1));
        assert(batch.submit(queue) == VK_SUCCESS && batch.poll() == VK_NOT_READY && batch.wait(0) == VK_TIMEOUT);
        assert(!batch.pixels(0, pixels));
        waitOverride = VK_ERROR_OUT_OF_HOST_MEMORY;
        assert(batch.wait(UINT64_MAX) == VK_ERROR_OUT_OF_HOST_MEMORY && !batch.pixels(0, pixels));
        waitOverride = VK_SUCCESS;
        assert(batch.wait(UINT64_MAX) == VK_SUCCESS && batch.pixels(0, pixels) && pixels && !batch.pixels(1, pixels));
    }
    clean();
    {
        CelVulkanReadbackBatch batch;
        assert(batch.initialize(physical, device, 0, 256, 256, &source, 1, 8 * TILE_BYTE_SIZE) == VK_SUCCESS);
        assert(batch.submit(queue) == VK_SUCCESS);
        const std::uint8_t* pixels = nullptr;
        waitOverride = VK_ERROR_DEVICE_LOST;
        assert(batch.wait(UINT64_MAX) == VK_ERROR_DEVICE_LOST && !batch.pixels(0, pixels));
        waitOverride = VK_SUCCESS;
        assert(batch.wait(UINT64_MAX) == VK_ERROR_DEVICE_LOST && !batch.pixels(0, pixels));
    }
    clean();
    const int beforeReadbackWait = waits;
    {
        CelVulkanReadbackBatch batch;
        assert(batch.initialize(physical, device, 0, 256, 256, &source, 1, 8 * TILE_BYTE_SIZE) == VK_SUCCESS);
        assert(batch.submit(queue) == VK_SUCCESS);
    }
    assert(waits == beforeReadbackWait + 1); clean();
    // Inject failure at every allocation, bind, map, record and submission step.
    for (int point = 1; point <= 14; ++point) {
        calls = 0; failAt = point;
        {
            CelVulkanUploadBatch batch;
            VkResult result = batch.initialize(physical, device, 0, 256, 256, 1, 8 * TILE_BYTE_SIZE);
            if (result == VK_SUCCESS) {
                assert(batch.stage(0, 0, raw.data(), raw.size()));
                result = batch.submit(queue);
            }
            assert(result != VK_SUCCESS);
        }
        clean();
    }
    // The second view can fail after an earlier view was already created.
    calls = 0; failAt = 7;
    {
        CelVulkanUploadBatch batch;
        assert(batch.initialize(physical, device, 0, 512, 256, 2, 8 * TILE_BYTE_SIZE) != VK_SUCCESS);
    }
    clean();
    failAt = 0; calls = 0;
    {
        CelVulkanUploadBatch batch; CelVulkanImageSet result;
        assert(batch.initialize(physical, device, 0, 256, 256, 1, 8 * TILE_BYTE_SIZE) == VK_SUCCESS);
        assert(batch.stage(0, 0, raw.data(), raw.size()) && batch.submit(queue) == VK_SUCCESS);
        assert(batch.poll() == VK_NOT_READY && batch.wait(0) == VK_TIMEOUT && !batch.take(result));
        assert(batch.wait(UINT64_MAX) == VK_SUCCESS && batch.take(result));
        assert(result.size() == 1 && result.tiles()[0].image != VK_NULL_HANDLE && result.tiles()[0].view != VK_NULL_HANDLE);
        assert(result.find(0, 0) == &result.tiles()[0] && result.find(1, 0) == nullptr);
        result.reset();
    }
    clean();
    const int beforeWait = waits;
    {
        CelVulkanUploadBatch batch;
        assert(batch.initialize(physical, device, 0, 256, 256, 1, 8 * TILE_BYTE_SIZE) == VK_SUCCESS);
        assert(batch.stage(0, 0, raw.data(), raw.size()) && batch.submit(queue) == VK_SUCCESS);
    }
    assert(waits == beforeWait + 1); clean();
    {
        MockPublisher publisher;
        std::mutex queueMutex;
        std::atomic_bool cancelled{false};
        CelUploadInfo info{1, 0, 10, 256, 256, 1};
        {
            CelVulkanTileSink sink(physical, device, 0, queue, queueMutex, 8 * TILE_BYTE_SIZE, publisher, &cancelled);
            assert(sink.begin(info) && sink.stage(0, 0, raw.data(), raw.size()) && sink.publish());
            assert(!sink.begin(info));
        }
        assert(publisher.current.cel == 10 && !publisher.visible.vacant() && images == 1);
        publisher.reject = true; info.frame = 1; info.cel = 11;
        {
            CelVulkanTileSink sink(physical, device, 0, queue, queueMutex, 8 * TILE_BYTE_SIZE, publisher);
            assert(sink.begin(info) && sink.stage(0, 0, raw.data(), raw.size()) && !sink.publish());
            sink.abort();
        }
        assert(publisher.current.cel == 10 && images == 1 && publisher.retired.vacant());
        publisher.reject = false; publisher.doNotConsume = true;
        {
            CelVulkanTileSink sink(physical, device, 0, queue, queueMutex, 8 * TILE_BYTE_SIZE, publisher);
            assert(sink.begin(info) && sink.stage(0, 0, raw.data(), raw.size()) && !sink.publish());
        }
        assert(publisher.current.cel == 10 && images == 1);
        publisher.doNotConsume = false;
        {
            CelVulkanTileSink sink(physical, device, 0, queue, queueMutex, 8 * TILE_BYTE_SIZE, publisher, &cancelled);
            assert(sink.begin(info) && sink.stage(0, 0, raw.data(), raw.size()));
            cancelled = true;
            assert(!sink.publish()); sink.abort();
        }
        assert(publisher.current.cel == 10 && images == 1);
        cancelled = false;
        {
            CelVulkanTileSink sink(physical, device, 0, queue, queueMutex, 8 * TILE_BYTE_SIZE, publisher);
            assert(sink.begin(info) && sink.stage(0, 0, raw.data(), raw.size()) && sink.publish());
        }
        assert(publisher.current.cel == 11 && images == 2 && !publisher.retired.vacant());
        // In a real renderer, this reset is permitted only after old readers finish.
        publisher.retired.reset(); publisher.visible.reset();
    }
    clean();
    {
        CelVulkanPublication publication;
        std::mutex queueMutex;
        CelUploadInfo info{1, 0, 100, 256, 256, 1};
        auto install = [&]() {
            CelVulkanTileSink sink(physical, device, 0, queue, queueMutex, 8 * TILE_BYTE_SIZE, publication);
            return sink.begin(info) && sink.stage(0, 0, raw.data(), raw.size()) && sink.publish();
        };
        assert(install() && images == 1);
        {
            std::vector<std::unique_ptr<CelVulkanPublication::Pin>> pins;
            for (std::size_t i = 0; i < CelVulkanPublication::kMaxPins; ++i) {
                auto pin = publication.pinForSynchronousReadback();
                assert(pin && pin->images() && pin->info().cel == 100);
                pins.push_back(std::move(pin));
            }
            assert(!publication.pinForSynchronousReadback());
            { auto use = publication.lockForRecording(); assert(use.images()); use.discard(); }
            assert(!install() && images == 1);
            assert(!publication.shutdownAfterQueueIdle() && !publication.recoverAfterQueueIdle());
            for (auto& pin : pins) { pin->finish(true); assert(!pin->images()); }
        }
        { auto pin = publication.pinForSynchronousReadback(); assert(pin); } // unresolved is unsafe
        assert(publication.unsafe() && !publication.pinForSynchronousReadback());
        assert(publication.recoverAfterQueueIdle());
        {
            auto use = publication.lockForRecording();
            assert(use.images() && use.info().cel == 100 && use.submitted(1));
        }
        info.cel = 101; info.frame = 1; assert(install() && images == 2);
        assert(publication.collectCompleted(0) && images == 2); // old GPU reader remains in flight
        {
            auto use = publication.lockForRecording();
            assert(use.images() && use.info().cel == 101 && use.submitted(2));
        }
        info.cel = 102; info.frame = 2; assert(install() && images == 3);
        {
            auto use = publication.lockForRecording();
            assert(use.images() && use.info().cel == 102 && use.submitted(3));
        }
        info.cel = 103; info.frame = 3; assert(install() && images == 4);
        info.cel = 104; info.frame = 4; assert(!install() && images == 4); // bounded retirement queue
        {
            auto use = publication.lockForRecording();
            assert(use.images() && use.info().cel == 103); use.discard();
        }
        assert(publication.collectCompleted(1) && images == 3);
        assert(!publication.collectCompleted(0)); // completion cannot go backwards
        assert(install() && images == 4);
        {
            auto use = publication.lockForRecording();
            assert(use.images() && use.info().cel == 104);
            assert(!use.submitted(2)); // invalid serial: unresolved borrow is unsafe
        }
        assert(publication.unsafe());
        assert(!publication.collectCompleted(3));
        info.cel = 105; info.frame = 5; assert(!install());
        publication.recoverAfterQueueIdle(); // test has no outstanding GPU work
        assert(!publication.unsafe() && images == 1);
        {
            auto use = publication.lockForRecording();
            assert(use.images() && use.info().cel == 104); use.discard();
        }
        publication.shutdownAfterQueueIdle();
        assert(images == 0 && !install());
    }
    clean();
    // Bridge test: a missing source or budget failure is retryable; a failed
    // GPU wait freezes the owner and never stages the mapped output.
    {
        char temp[] = "/tmp/kravation-vk-stage-XXXXXX"; assert(mkdtemp(temp));
        std::filesystem::path root(temp);
        ProjectIndex project; project.width = 512; project.height = 256; project.settings = {2, 24, 1};
        project.tracks = {{1, "Ink", {}}};
        assert(commitCelProject(root, project) == CommitResult::Committed);
        auto editor = CelEditSession::open(root);
        std::vector<std::uint8_t> encoded(LZ4_compressBound(static_cast<int>(raw.size())));
        const int compressed = LZ4_compress_default(reinterpret_cast<const char*>(raw.data()),
            reinterpret_cast<char*>(encoded.data()), static_cast<int>(raw.size()), static_cast<int>(encoded.size()));
        assert(compressed > 0); encoded.resize(static_cast<std::size_t>(compressed));
        assert(editor && editor->createCel(10) && editor->setTile(10, 1, 0, 100, encoded) && editor->setExposure(1, 0, 1, 10));
        assert(editor->commit() == EditCommitResult::Committed); editor.reset();
        auto workspace = CelGpuWorkspace::open(root, 1, 0); assert(workspace);
        CelDirtyCoord coords[]{{0, 0}, {1, 0}}; CelGpuWorkspace::WriteTicket write;
        assert(workspace->registerGpuWrite(coords, 2, write) && workspace->finishGpuWrite(write, true));
        // Reverse the inputs: one readback plus an explicit sparse erasure.
        CelVulkanStageSource sources[]{{coords[1], VK_NULL_HANDLE, 0}, {coords[0], id<VkImage>(55), 101}};
        std::mutex queueMutex;
        auto invalid = sources[1]; invalid.coord = coords[1];
        CelVulkanStageSource duplicates[]{sources[0], invalid};
        assert(stageCelVulkanDirtyTiles(*workspace, physical, device, 0, queue, queueMutex, duplicates, 2, 8 * TILE_BYTE_SIZE)
            == CelVulkanStageResult::InvalidSources);
        assert(workspace->gpuDirty() && !workspace->readbackPending());
        assert(stageCelVulkanDirtyTiles(*workspace, physical, device, 0, queue, queueMutex, sources, 2, 0)
            == CelVulkanStageResult::ResourceFailure);
        assert(workspace->gpuDirty() && !workspace->readbackPending());
        assert(stageCelVulkanDirtyTiles(*workspace, physical, device, 0, queue, queueMutex, sources, 2, 8 * TILE_BYTE_SIZE)
            == CelVulkanStageResult::Staged);
        assert(!workspace->gpuDirty() && workspace->workspaceDirty() && workspace->save() == GpuSaveResult::Committed);
        auto reopened = CelWorkspaceSession::open(root, 1, 0); std::vector<std::uint8_t> bytes;
        assert(reopened && reopened->readTile(1, 0, bytes) && bytes.empty()); reopened.reset();
        assert(workspace->registerGpuWrite(coords, 1, write) && workspace->finishGpuWrite(write, true));
        CelVulkanPublication publication;
        CelUploadInfo info{1, 1, 10, 512, 256, 1}; // wrong frame
        auto install = [&] {
            CelVulkanTileSink sink(physical, device, 0, queue, queueMutex, 8 * TILE_BYTE_SIZE, publication);
            return sink.begin(info) && sink.stage(0, 0, raw.data(), raw.size()) && sink.publish();
        };
        assert(install());
        CelPublishedStageTile tile{coords[0], 102};
        assert(stagePublishedCelDirtyTiles(*workspace, publication, physical, device, 0, queue, queueMutex, &tile, 1, 8 * TILE_BYTE_SIZE)
            == CelVulkanStageResult::NotReady);
        assert(!publication.unsafe() && workspace->gpuDirty());
        info.frame = 0; assert(install() && publication.collectCompleted(0));
        // Hold a real stage operation at its mocked GPU wait. A renderer can
        // still take a short Use lock, while replacement and shutdown refuse.
        CelVulkanUploadBatch alternativeBatch; CelVulkanImageSet alternative;
        assert(alternativeBatch.initialize(physical, device, 0, 512, 256, 1, 8 * TILE_BYTE_SIZE) == VK_SUCCESS);
        assert(alternativeBatch.stage(0, 0, raw.data(), raw.size()) && alternativeBatch.submit(queue) == VK_SUCCESS);
        assert(alternativeBatch.wait(UINT64_MAX) == VK_SUCCESS && alternativeBatch.take(alternative));
        { std::lock_guard<std::mutex> lock(waitGateMutex); blockNextWait = true; waitEntered = false; releaseWait = false; }
        CelVulkanStageResult stageResult = CelVulkanStageResult::NotReady;
        std::thread worker([&] {
            stageResult = stagePublishedCelDirtyTiles(*workspace, publication, physical, device, 0, queue,
                                                       queueMutex, &tile, 1, 8 * TILE_BYTE_SIZE);
        });
        {
            std::unique_lock<std::mutex> lock(waitGateMutex);
            assert(waitGateCv.wait_for(lock, std::chrono::seconds(5), [] { return waitEntered; }));
        }
        { auto use = publication.lockForRecording(); assert(use.images() && use.info().cel == 10); use.discard(); }
        assert(!publication.install(info, alternative) && !alternative.vacant());
        assert(!publication.shutdownAfterQueueIdle() && !publication.recoverAfterQueueIdle());
        { std::lock_guard<std::mutex> lock(waitGateMutex); releaseWait = true; }
        waitGateCv.notify_all(); worker.join();
        assert(stageResult == CelVulkanStageResult::Staged && !publication.unsafe());
        alternative.reset();
        assert(workspace->save() == GpuSaveResult::Committed);
        assert(workspace->registerGpuWrite(coords, 1, write) && workspace->finishGpuWrite(write, true));
        tile.blob = 103;
        waitOverride = VK_ERROR_OUT_OF_HOST_MEMORY;
        assert(stagePublishedCelDirtyTiles(*workspace, publication, physical, device, 0, queue, queueMutex, &tile, 1, 8 * TILE_BYTE_SIZE)
            == CelVulkanStageResult::GpuUncertain);
        assert(publication.unsafe());
        assert(workspace->gpuUncertain() && workspace->gpuDirty() && workspace->readbackPending());
        assert(workspace->save() == GpuSaveResult::GpuUncertain);
        // The mock batch destructor's second wait completed the only submission.
        publication.recoverAfterQueueIdle(); publication.shutdownAfterQueueIdle();
        workspace.reset(); std::filesystem::remove_all(root);
    }
    clean();
    // Entire blank cels have bounded, zeroed private images; publication is
    // transactional even if another install occurs while upload is waiting.
    for (int scenario = 0; scenario < 7; ++scenario) {
        char temp[] = "/tmp/kravation-vk-blank-XXXXXX"; assert(mkdtemp(temp));
        std::filesystem::path root(temp);
        ProjectIndex project; project.width = scenario == 3 ? 2304 : 513;
        project.height = scenario == 3 ? 2048 : 256; project.settings = {2, 24, 1};
        project.tracks = {{1, "Ink", {}}}; assert(commitCelProject(root, project) == CommitResult::Committed);
        auto editor = CelEditSession::open(root);
        assert(editor && editor->createCel(10) && editor->setExposure(1, 0, 1, 10));
        if (scenario == 4 || scenario == 6) {
            std::vector<std::uint8_t> encoded(LZ4_compressBound(static_cast<int>(raw.size())));
            const int compressed = LZ4_compress_default(reinterpret_cast<const char*>(raw.data()),
                reinterpret_cast<char*>(encoded.data()), static_cast<int>(raw.size()), static_cast<int>(encoded.size()));
            assert(compressed > 0); encoded.resize(static_cast<std::size_t>(compressed));
            assert(editor->setTile(10, 0, 0, 250, encoded));
        }
        assert(editor->commit() == EditCommitResult::Committed); editor.reset();
        auto workspace = CelGpuWorkspace::open(root, 1, 0); assert(workspace);
        if (scenario == 5) assert(workspace->makeCel(11, false)); // unsaved selection
        CelVulkanPublication publication; std::mutex mutex;
        auto prepare = [&](VkDeviceSize budget) { return publishBlankCelTiles(*workspace, publication, physical, device, 0, queue, mutex, budget); };
        const auto expectedFailure = scenario == 3 ? CelBlankResult::TooManyTiles : (scenario == 4 || scenario == 6) ? CelBlankResult::NotBlank :
            scenario == 5 ? CelBlankResult::NotReady : CelBlankResult::ResourceFailure;
        assert(prepare(0) == expectedFailure);
        assert(!workspace->gpuDirty() && !workspace->gpuUncertain());
        if (scenario == 0) {
            checkBlankUpload = true; blankCopies = 0;
            assert(prepare(8 * TILE_BYTE_SIZE) == CelBlankResult::Published);
            checkBlankUpload = false; assert(blankCopies == 3);
            { auto use = publication.lockForRecording();
              assert(use.images() && use.images()->size() == 3 && use.images()->find(2, 0)); use.discard(); }
            assert(prepare(8 * TILE_BYTE_SIZE) == CelBlankResult::NotReady); // never replace same cel
            auto reopened = CelWorkspaceSession::open(root, 1, 0); ResolvedCel cel;
            assert(reopened && reopened->activeCel(cel) && cel.tiles.empty()); // blank GPU allocation not persisted
        } else if (scenario == 1) {
            // Prepare an alternative before starting the worker; install it while
            // the blank upload is blocked at its fence, invalidating its snapshot.
            CelVulkanUploadBatch otherBatch; CelVulkanImageSet other;
            assert(otherBatch.initialize(physical, device, 0, 513, 256, 1, 8 * TILE_BYTE_SIZE) == VK_SUCCESS);
            assert(otherBatch.stage(0, 0, raw.data(), raw.size()) && otherBatch.submit(queue) == VK_SUCCESS);
            assert(otherBatch.wait(UINT64_MAX) == VK_SUCCESS && otherBatch.take(other));
            { std::lock_guard<std::mutex> lock(waitGateMutex); blockNextWait = true; waitEntered = false; releaseWait = false; }
            CelBlankResult status = CelBlankResult::NotReady;
            std::thread worker([&] { status = prepare(8 * TILE_BYTE_SIZE); });
            { std::unique_lock<std::mutex> lock(waitGateMutex);
              assert(waitGateCv.wait_for(lock, std::chrono::seconds(5), [] { return waitEntered; })); }
            assert(publication.install({1, 1, 11, 513, 256, 1}, other));
            { std::lock_guard<std::mutex> lock(waitGateMutex); releaseWait = true; }
            waitGateCv.notify_all(); worker.join();
            assert(status == CelBlankResult::PublicationChanged);
            { auto use = publication.lockForRecording(); assert(use.images() && use.info().cel == 11); use.discard(); }
        } else if (scenario == 2) {
            waitOverride = VK_ERROR_OUT_OF_HOST_MEMORY;
            assert(prepare(8 * TILE_BYTE_SIZE) == CelBlankResult::GpuUncertain);
            assert(workspace->gpuUncertain());
            CelVulkanPublication::Snapshot snapshot;
            assert(publication.snapshot(snapshot) && !snapshot.hasActive);
        } else if (scenario == 4) {
            assert(publishSavedCelTiles(*workspace, publication, physical, device, 0, queue, mutex, 8 * TILE_BYTE_SIZE)
                == CelBlankResult::Published);
            auto use = publication.lockForRecording();
            assert(use.images() && use.images()->size() == 3 && use.images()->find(2, 0)); use.discard();
        } else if (scenario == 5) {
            std::vector<std::uint8_t> untouched{7};
            assert(!workspace->readSavedTile(0, 0, untouched) && untouched == std::vector<std::uint8_t>{7});
        } else if (scenario == 6) {
            { CelVulkanTileSink sink(physical, device, 0, queue, mutex, 8 * TILE_BYTE_SIZE, publication);
              assert(sink.begin({1, 1, 11, 513, 256, 1}) && sink.stage(0, 0, raw.data(), raw.size()) && sink.publish()); }
            // Simulate corruption after opening, when reads must still recheck CRC.
            { std::ofstream file(root / "animation" / "blobs" / "250.lz4", std::ios::binary | std::ios::trunc);
              file << "broken"; assert(file.good()); }
            std::vector<std::uint8_t> untouched{7};
            assert(!workspace->readSavedTile(0, 0, untouched) && untouched == std::vector<std::uint8_t>{7});
            assert(publishSavedCelTiles(*workspace, publication, physical, device, 0, queue, mutex, 8 * TILE_BYTE_SIZE)
                == CelBlankResult::DataFailure);
            auto use = publication.lockForRecording(); assert(use.images() && use.info().cel == 11); use.discard();
        }
        assert(publication.shutdownAfterQueueIdle()); workspace.reset(); std::filesystem::remove_all(root);
        clean();
    }
    // A writable switch fills sparse holes privately, saves the old cel first,
    // and never advances selection/publication on failures.
    {
        auto encode = [&](const std::vector<std::uint8_t>& bytes) {
            std::vector<std::uint8_t> result(LZ4_compressBound(static_cast<int>(bytes.size())));
            const int n = LZ4_compress_default(reinterpret_cast<const char*>(bytes.data()), reinterpret_cast<char*>(result.data()),
                static_cast<int>(bytes.size()), static_cast<int>(result.size()));
            assert(n > 0); result.resize(static_cast<std::size_t>(n)); return result;
        };
        char temp[] = "/tmp/kravation-vk-switch-XXXXXX"; assert(mkdtemp(temp));
        std::filesystem::path root(temp);
        ProjectIndex project; project.width = 512; project.height = 256; project.settings = {5, 24, 1};
        project.tracks = {{1, "Ink", {}}}; assert(commitCelProject(root, project) == CommitResult::Committed);
        auto editor = CelEditSession::open(root); assert(editor);
        assert(editor->createCel(10) && editor->createCel(11) && editor->createCel(12));
        assert(editor->setExposure(1, 0, 1, 10) && editor->setExposure(1, 1, 2, 11) && editor->setExposure(1, 3, 1, 12));
        assert(editor->setTile(11, 1, 0, 140, encode(raw)));
        assert(editor->commit() == EditCommitResult::Committed); editor.reset();
        auto workspace = CelGpuWorkspace::open(root, 1, 0); assert(workspace);
        CelVulkanPublication publication; std::mutex mutex;
        constexpr VkDeviceSize budget = 8 * TILE_BYTE_SIZE;
        assert(publishBlankCelTiles(*workspace, publication, physical, device, 0, queue, mutex, budget) == CelBlankResult::Published);
        auto change = [&](Frame frame, VkDeviceSize limit = 8 * TILE_BYTE_SIZE) {
            return switchWithWritableCelTiles(*workspace, publication, 1, frame, physical, device, 0, queue, mutex, limit);
        };
        auto active = [&] {
            auto use = publication.lockForRecording(); auto info = use.info(); assert(use.images()); use.discard(); return info;
        };
        CelDirtyCoord pos{0, 0}; CelGpuWorkspace::WriteTicket ticket;
        assert(workspace->registerGpuWrite(&pos, 1, ticket) && workspace->finishGpuWrite(ticket, true));
        assert(change(1) == SwitchResult::GpuDirty && workspace->frame() == 0 && active().cel == 10);
        CelGpuWorkspace::Snapshot snapshot; assert(workspace->beginReadback(snapshot));
        assert(workspace->completeReadback(snapshot, {{0, 0, 130, raw.data(), raw.size()}}));
        assert(putCelBlob(root, 130, encode(std::vector<std::uint8_t>(TILE_BYTE_SIZE, 99)))); // force source save failure
        assert(change(1) == SwitchResult::SaveFailed && workspace->frame() == 0 && active().cel == 10);
        assert(workspace->workspaceDirty());
        assert(workspace->registerGpuWrite(&pos, 1, ticket) && workspace->finishGpuWrite(ticket, true));
        assert(workspace->beginReadback(snapshot));
        assert(workspace->completeReadback(snapshot, {{0, 0, 131, raw.data(), raw.size()}}));
        assert(change(1, 0) == SwitchResult::RendererFailed && workspace->frame() == 0 && active().cel == 10);
        assert(workspace->workspaceDirty());
        assert(change(1) == SwitchResult::Switched && workspace->frame() == 1);
        assert(active().cel == 11 && active().tileCount == 2 && !workspace->workspaceDirty());
        { auto use = publication.lockForRecording(); assert(use.images()->find(0, 0) && use.images()->find(1, 0)); use.discard(); }
        auto saved = CelWorkspaceSession::open(root, 1, 0); std::vector<std::uint8_t> encoded;
        assert(saved && saved->readTile(0, 0, encoded) && encoded == encode(raw)); saved.reset();
        assert(publication.collectCompleted(0));
        assert(change(2) == SwitchResult::Switched && workspace->frame() == 2 && active().cel == 11);
        assert(publication.collectCompleted(0));
        assert(change(4) == SwitchResult::RendererFailed && workspace->frame() == 2 && active().cel == 11);
        checkBlankUpload = true; blankCopies = 0;
        assert(change(3) == SwitchResult::Switched && workspace->frame() == 3 && active().cel == 12);
        checkBlankUpload = false; assert(blankCopies == 2 && publication.collectCompleted(0));
        waitOverride = VK_ERROR_OUT_OF_HOST_MEMORY;
        assert(change(1) == SwitchResult::RendererFailed && workspace->frame() == 3 && active().cel == 12);
        assert(workspace->gpuUncertain() && workspace->save() == GpuSaveResult::GpuUncertain);
        assert(publication.shutdownAfterQueueIdle()); workspace.reset(); std::filesystem::remove_all(root); clean();
    }
    // Real publication and workspace gate around mocked Vulkan command recording.
    for (int failureMode = 0; failureMode < 4; ++failureMode) {
        char temp[] = "/tmp/kravation-vk-stroke-XXXXXX"; assert(mkdtemp(temp));
        std::filesystem::path root(temp);
        ProjectIndex project; project.width = 256; project.height = 256; project.settings = {2, 24, 1};
        project.tracks = {{1, "Ink", {}}}; assert(commitCelProject(root, project) == CommitResult::Committed);
        auto editor = CelEditSession::open(root);
        assert(editor && editor->createCel(10) && editor->setExposure(1, 0, 1, 10));
        assert(editor->commit() == EditCommitResult::Committed); editor.reset();
        auto workspace = CelGpuWorkspace::open(root, 1, 0); assert(workspace);
        CelVulkanPublication publication; std::mutex mutex;
        CelUploadInfo info{1, 0, 10, 256, 256, 1};
        {
            CelVulkanTileSink sink(physical, device, 0, queue, mutex, 8 * TILE_BYTE_SIZE, publication);
            assert(sink.begin(info) && sink.stage(0, 0, raw.data(), raw.size()) && sink.publish());
        }
        VkImageView actualView;
        { auto use = publication.lockForRecording(); actualView = use.images()->find(0, 0)->view; use.discard(); }
        const auto cmd = id<VkCommandBuffer>(200); const auto pipeline = id<VkPipeline>(201);
        const auto layout = id<VkPipelineLayout>(202); const auto view = id<VkImageView>(203);
        const auto sampler = id<VkSampler>(204); CelStrokeTile tile{{0, 0}, id<VkDescriptorSet>(205)};
        auto record = [&](const CelStrokeStyle& style, const CelStrokeTile* data, std::size_t count) {
            return CelPublishedStroke::record(*workspace, publication, device, cmd, pipeline, layout,
                view, sampler, VK_IMAGE_LAYOUT_GENERAL, style, data, count);
        };
        strokeCommands.clear();
        CelStrokeTile missing{{1, 0}, tile.descriptor};
        assert(!record({}, &missing, 1) && strokeCommands.empty() && !workspace->gpuDirty());
        CelStrokeTile duplicate[]{tile, tile};
        assert(!record({}, duplicate, 2) && strokeCommands.empty() && !workspace->gpuDirty());
        CelStrokeStyle invalid; invalid.opacity = std::numeric_limits<float>::quiet_NaN();
        assert(!record(invalid, &tile, 1) && strokeCommands.empty() && !workspace->gpuDirty());
        assert(!CelPublishedStroke::record(*workspace, publication, device, cmd, pipeline, layout,
            actualView, sampler, VK_IMAGE_LAYOUT_GENERAL, {}, &tile, 1));
        assert(strokeCommands.empty() && !workspace->gpuDirty() && !publication.unsafe());
        auto recording = record({}, &tile, 1);
        assert(recording && strokeCommands == "updcs" && recordedTarget == actualView);
        assert(workspace->save() == GpuSaveResult::WritePending);
        if (failureMode == 0) assert(recording->completeSubmission(true, 1));
        if (failureMode == 1) assert(!recording->completeSubmission(false, 0));
        if (failureMode == 3) assert(!recording->completeSubmission(true, 0)); // invalid serial
        // failureMode 2 deliberately abandons a registered recording.
        recording.reset();
        if (failureMode == 0) {
            assert(!publication.unsafe() && workspace->save() == GpuSaveResult::GpuDirty);
        } else {
            assert(publication.unsafe() && workspace->gpuUncertain());
            assert(workspace->save() == GpuSaveResult::GpuUncertain);
            assert(publication.recoverAfterQueueIdle()); // mock submitted no GPU work
        }
        assert(publication.shutdownAfterQueueIdle()); workspace.reset();
        std::filesystem::remove_all(root);
        clean();
    }
    // Composite recording borrows the published image, never a painting pool
    // handle, and requires a reported serial for its GPU use.
    for (int failure = 0; failure < 4; ++failure) {
        CelVulkanPublication publication; std::mutex mutex;
        const CelUploadInfo info{1, 0, 10, 256, 256, 1};
        { CelVulkanTileSink sink(physical, device, 0, queue, mutex, 8 * TILE_BYTE_SIZE, publication);
          assert(sink.begin(info) && sink.stage(0, 0, raw.data(), raw.size()) && sink.publish()); }
        VkImageView actual;
        { auto use = publication.lockForRecording(); actual = use.images()->find(0, 0)->view; use.discard(); }
        const auto cmd = id<VkCommandBuffer>(200); const auto pipeline = id<VkPipeline>(201);
        const auto layout = id<VkPipelineLayout>(202); const auto desc = id<VkDescriptorSet>(203);
        const auto sampler = id<VkSampler>(204); const auto accum = id<VkImageView>(205);
        const auto clip = id<VkImageView>(206);
        auto record = [&](const CelUploadInfo& identity, std::uint32_t x, float opacity, VkImageView out) {
            return CelPublishedComposite::record(publication, identity, x, 0, device, cmd, pipeline,
                layout, desc, sampler, out, clip, opacity);
        };
        strokeCommands.clear(); auto wrong = info; wrong.cel = 11;
        assert(!record(wrong, 0, .5f, accum) && strokeCommands.empty());
        assert(!record(info, 1, .5f, accum) && strokeCommands.empty());
        assert(!record(info, 0, std::numeric_limits<float>::quiet_NaN(), accum) && strokeCommands.empty());
        assert(!record(info, 0, .5f, clip) && strokeCommands.empty());
        auto composite = record(info, 0, .5f, accum);
        assert(composite && strokeCommands == "updcs" && recordedTarget == actual);
        assert(recordedComposite.blendMode == 0 && recordedComposite.opacity == .5f &&
               recordedComposite.isClippingMask == 0 && recordedComposite.hasMask == 0);
        if (failure == 0) assert(composite->completeSubmission(true, 1));
        if (failure == 1) assert(!composite->completeSubmission(false, 0));
        if (failure == 3) assert(!composite->completeSubmission(true, 0));
        composite.reset(); // failure == 2 deliberately leaves use unresolved
        if (failure == 0) assert(!publication.unsafe() && publication.collectCompleted(1));
        else { assert(publication.unsafe()); assert(publication.recoverAfterQueueIdle()); }
        assert(publication.shutdownAfterQueueIdle()); clean();
    }
    // Multi-tile preflight must reject the entire batch before descriptor writes
    // or commands. A single publication use then covers the ordered submit.
    {
        CelVulkanPublication publication; std::mutex mutex;
        const CelUploadInfo info{1, 0, 10, 512, 256, 2};
        { CelVulkanTileSink sink(physical, device, 0, queue, mutex, 8 * TILE_BYTE_SIZE, publication);
          assert(sink.begin(info) && sink.stage(0, 0, raw.data(), raw.size()) &&
              sink.stage(1, 0, raw.data(), raw.size()) && sink.publish()); }
        VkImageView source;
        { auto use = publication.lockForRecording(); source = use.images()->find(1, 0)->view; use.discard(); }
        const auto cmd = id<VkCommandBuffer>(300); const auto pipeline = id<VkPipeline>(301);
        const auto layout = id<VkPipelineLayout>(302); const auto sampler = id<VkSampler>(303);
        CelPublishedComposite::Tile tiles[] = {
            {0, 0, id<VkDescriptorSet>(304), id<VkImageView>(305), id<VkImageView>(306)},
            {1, 0, id<VkDescriptorSet>(307), id<VkImageView>(308), id<VkImageView>(309)},
        };
        auto record = [&](std::span<const CelPublishedComposite::Tile> list) {
            return CelPublishedComposite::recordTiles(publication, info, list, device, cmd, pipeline, layout, sampler, .5f);
        };
        strokeCommands.clear(); assert(!record({}) && strokeCommands.empty());
        std::array<CelPublishedComposite::Tile, kMaxVulkanCelUploadTiles + 1> tooMany{};
        assert(!record(tooMany) && strokeCommands.empty());
        auto second = tiles[1]; tiles[1].descriptor = tiles[0].descriptor;
        assert(!record(tiles) && strokeCommands.empty()); tiles[1] = second;
        tiles[1].x = 0; assert(!record(tiles) && strokeCommands.empty()); tiles[1] = second;
        tiles[1].x = 2; assert(!record(tiles) && strokeCommands.empty()); tiles[1] = second;
        tiles[1].clipView = tiles[0].accumView; assert(!record(tiles) && strokeCommands.empty()); tiles[1] = second;
        tiles[0].accumView = source; assert(!record(tiles) && strokeCommands.empty()); tiles[0].accumView = id<VkImageView>(305);
        auto composite = record(tiles); assert(composite && strokeCommands == "updcsupdcs" && recordedTarget == source);
        assert(composite->completeSubmission(true, 1)); composite.reset();
        assert(!publication.unsafe() && publication.collectCompleted(1));
        assert(publication.shutdownAfterQueueIdle()); clean();
    }
    std::cout << "animation Vulkan batch failure/lifetime tests passed\n";
}
