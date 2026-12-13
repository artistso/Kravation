#include "layers/vulkan_tile_pool.h"

#include "core/vulkan_context.h"

#include <android/log.h>

#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "VulkanTilePool", __VA_ARGS__)
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "VulkanTilePool", __VA_ARGS__)

namespace {

void cmdBarrier(
    VkCommandBuffer cmd,
    VkImage image,
    VkImageLayout oldLayout,
    VkImageLayout newLayout,
    VkAccessFlags srcAccess,
    VkAccessFlags dstAccess,
    VkPipelineStageFlags srcStage,
    VkPipelineStageFlags dstStage
) {
    VkImageMemoryBarrier barrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = srcAccess,
        .dstAccessMask = dstAccess,
        .oldLayout = oldLayout,
        .newLayout = newLayout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

SlabSlot asSlot(const TileHandle& handle) {
    SlabSlot slot;
    slot.slabIndex = handle.slabIndex;
    slot.slotIndex = handle.slotIndex;
    slot.generation = handle.generation;
    slot.valid = handle.valid();
    return slot;
}

} // namespace

bool VulkanTilePool::queryTileStride() {
    VkFormatProperties props{};
    vkGetPhysicalDeviceFormatProperties(ctx_->physicalDevice, VK_FORMAT_R16G16B16A16_SFLOAT, &props);
    const VkFormatFeatureFlags need =
        VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
        VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
        VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    storageSupported_ = (props.optimalTilingFeatures & need) == need;
    if (!storageSupported_) {
        LOGE("RGBA16F storage+sampled+transfer is not supported");
        return false;
    }

    VkImageCreateInfo imageInfo = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R16G16B16A16_SFLOAT,
        .extent = {TILE_SIZE, TILE_SIZE, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_STORAGE_BIT |
                 VK_IMAGE_USAGE_SAMPLED_BIT |
                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                 VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    VkImage probe = VK_NULL_HANDLE;
    if (vkCreateImage(device_, &imageInfo, nullptr, &probe) != VK_SUCCESS) {
        LOGE("Probe tile image creation failed");
        return false;
    }
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device_, probe, &req);
    vkDestroyImage(device_, probe, nullptr);

    VkDeviceSize stride = TILE_BYTE_SIZE;
    if (req.size > stride) {
        stride = req.size;
    }
    if (req.alignment > 1 && (stride % req.alignment) != 0) {
        stride = (stride + req.alignment - 1) & ~(req.alignment - 1);
    }
    constexpr VkDeviceSize kSlabBytes = static_cast<VkDeviceSize>(SLAB_BYTE_SIZE);
    uint32_t tiles = static_cast<uint32_t>(kSlabBytes / stride);
    if (tiles == 0) {
        tiles = 1;
    }
    tileStride_ = stride;
    tilesPerSlab_ = tiles;
    memoryTypeIndex_ = ctx_->findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    slots_ = SlabSlotAllocator(tilesPerSlab_, slots_.maxSlabs());
    strideReady_ = true;
    LOGI("Tile stride %llu bytes, %u tiles/slab", static_cast<unsigned long long>(tileStride_), tilesPerSlab_);
    return true;
}

bool VulkanTilePool::init(const VulkanContext& ctx, uint32_t maxSlabs) {
    if (device_ != VK_NULL_HANDLE && strideReady_) {
        setMaxSlabs(maxSlabs);
        return storageSupported_;
    }
    ctx_ = &ctx;
    device_ = ctx.device;
    slots_.setMaxSlabs(std::max(1u, maxSlabs));
    if (device_ == VK_NULL_HANDLE) {
        return false;
    }
    return queryTileStride();
}

void VulkanTilePool::setMaxSlabs(uint32_t maxSlabs) {
    slots_.setMaxSlabs(std::max(1u, maxSlabs));
}

bool VulkanTilePool::createSlab() {
    VkMemoryAllocateInfo allocInfo = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = tileStride_ * tilesPerSlab_,
        .memoryTypeIndex = memoryTypeIndex_,
    };
    SlabMemory slab{};
    if (vkAllocateMemory(device_, &allocInfo, nullptr, &slab.memory) != VK_SUCCESS) {
        LOGE("64MB tile slab allocation failed");
        return false;
    }
    memories_.push_back(slab);
    images_.emplace_back(tilesPerSlab_);
    LOGI("Allocated tile slab %u (%u tiles)", static_cast<unsigned>(memories_.size() - 1), tilesPerSlab_);
    return true;
}

void VulkanTilePool::destroyLiveImage(LiveImage& image) {
    if (image.view != VK_NULL_HANDLE) {
        vkDestroyImageView(device_, image.view, nullptr);
        image.view = VK_NULL_HANDLE;
    }
    if (image.image != VK_NULL_HANDLE) {
        vkDestroyImage(device_, image.image, nullptr);
        image.image = VK_NULL_HANDLE;
    }
    image.live = false;
}

TileHandle VulkanTilePool::allocateTile() {
    TileHandle handle{};
    if (!strideReady_ || device_ == VK_NULL_HANDLE) {
        return handle;
    }
    SlabSlot slot = slots_.allocate();
    if (!slot.valid) {
        LOGE("Tile pool budget exhausted (%u slabs)", slots_.maxSlabs());
        return handle;
    }
    while (memories_.size() <= slot.slabIndex) {
        if (!createSlab()) {
            slots_.free(slot);
            return handle;
        }
    }

    VkImageCreateInfo imageInfo = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R16G16B16A16_SFLOAT,
        .extent = {TILE_SIZE, TILE_SIZE, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_STORAGE_BIT |
                 VK_IMAGE_USAGE_SAMPLED_BIT |
                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                 VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    VkImage image = VK_NULL_HANDLE;
    if (vkCreateImage(device_, &imageInfo, nullptr, &image) != VK_SUCCESS) {
        slots_.free(slot);
        return handle;
    }
    VkDeviceSize offset = tileStride_ * slot.slotIndex;
    if (vkBindImageMemory(device_, image, memories_[slot.slabIndex].memory, offset) != VK_SUCCESS) {
        vkDestroyImage(device_, image, nullptr);
        slots_.free(slot);
        return handle;
    }
    VkImageViewCreateInfo viewInfo = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_R16G16B16A16_SFLOAT,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(device_, &viewInfo, nullptr, &view) != VK_SUCCESS) {
        vkDestroyImage(device_, image, nullptr);
        slots_.free(slot);
        return handle;
    }
    LiveImage& live = images_[slot.slabIndex][slot.slotIndex];
    destroyLiveImage(live);
    live.image = image;
    live.view = view;
    live.live = true;

    handle.image = image;
    handle.view = view;
    handle.slabIndex = slot.slabIndex;
    handle.slotIndex = slot.slotIndex;
    handle.generation = slot.generation;
    return handle;
}

void VulkanTilePool::freeTile(const TileHandle& handle) {
    if (!handle.valid() || device_ == VK_NULL_HANDLE) {
        return;
    }
    if (!slots_.free(asSlot(handle))) {
        return;
    }
    if (handle.slabIndex < images_.size() && handle.slotIndex < images_[handle.slabIndex].size()) {
        destroyLiveImage(images_[handle.slabIndex][handle.slotIndex]);
    }
}

bool VulkanTilePool::freeIfSerial(const TileHandle& handle, uint64_t serial) {
    if (!slots_.matchesSerial(asSlot(handle), serial)) {
        return false;
    }
    freeTile(handle);
    return true;
}

void VulkanTilePool::noteUse(const TileHandle& handle, uint64_t serial) {
    slots_.noteUse(asSlot(handle), serial);
}

void VulkanTilePool::clearTile(VkCommandBuffer cmd, const TileHandle& handle) {
    if (cmd == VK_NULL_HANDLE || !handle.valid()) {
        return;
    }
    cmdBarrier(
        cmd,
        handle.image,
        VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        0,
        VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT
    );
    VkClearColorValue zero{};
    VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, handle.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &range);
    cmdBarrier(
        cmd,
        handle.image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_GENERAL,
        VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT
    );
}

void VulkanTilePool::destroyAll() {
    if (device_ != VK_NULL_HANDLE) {
        for (auto& slabImages : images_) {
            for (LiveImage& image : slabImages) {
                destroyLiveImage(image);
            }
        }
        for (SlabMemory& slab : memories_) {
            if (slab.memory != VK_NULL_HANDLE) {
                vkFreeMemory(device_, slab.memory, nullptr);
                slab.memory = VK_NULL_HANDLE;
            }
        }
    }
    images_.clear();
    memories_.clear();
    slots_.destroyAll();
}

TileHandle SparseRasterLayer::getOrCreateTile(TileCoord coord, VulkanTilePool& pool, VkCommandBuffer cmd) {
    auto it = tiles.find(coord);
    if (it != tiles.end()) {
        return it->second;
    }
    TileHandle handle = pool.allocateTile();
    if (!handle.valid()) {
        return handle;
    }
    pool.clearTile(cmd, handle);
    tiles.emplace(coord, handle);
    return handle;
}

void SparseRasterLayer::removeTile(TileCoord coord, VulkanTilePool& pool) {
    auto it = tiles.find(coord);
    if (it == tiles.end()) {
        return;
    }
    pool.freeTile(it->second);
    tiles.erase(it);
}

bool SparseRasterLayer::pruneIfEmpty(TileCoord coord, const void* rgba16f, VulkanTilePool& pool, uint64_t serial) {
    if (tileExistsAfterCommit(rgba16f, TILE_BYTE_SIZE)) {
        return false;
    }
    auto it = tiles.find(coord);
    if (it == tiles.end()) {
        return true;
    }
    if (pool.freeIfSerial(it->second, serial)) {
        tiles.erase(it);
    }
    return true;
}
