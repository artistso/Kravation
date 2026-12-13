#pragma once

#include "layers/slab_allocator.h"
#include "layers/sparse_tile_layer.h"

#include <vulkan/vulkan.h>

#include <cstddef>
#include <cstdint>
#include <vector>

class VulkanContext;

// 64 MB VkDeviceMemory slabs. Tiles are sub-allocated by offset so Android's
// maxMemoryAllocationCount is not spent on one allocation per 512 KB tile.
class VulkanTilePool {
public:
    bool init(const VulkanContext& ctx, uint32_t maxSlabs);
    void setMaxSlabs(uint32_t maxSlabs);
    TileHandle allocateTile();
    void freeTile(const TileHandle& handle);
    bool freeIfSerial(const TileHandle& handle, uint64_t serial);
    void noteUse(const TileHandle& handle, uint64_t serial);
    void clearTile(VkCommandBuffer cmd, const TileHandle& handle);
    void destroyAll();

    uint32_t slabCount() const { return slots_.slabCount(); }
    uint32_t liveTiles() const { return slots_.liveTiles(); }
    bool storageSupported() const { return storageSupported_; }
    VkDeviceSize tileStride() const { return tileStride_; }

private:
    struct SlabMemory {
        VkDeviceMemory memory = VK_NULL_HANDLE;
    };
    struct LiveImage {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        bool live = false;
    };

    bool queryTileStride();
    bool createSlab();
    void destroyLiveImage(LiveImage& image);

    const VulkanContext* ctx_ = nullptr;
    VkDevice device_ = VK_NULL_HANDLE;
    uint32_t memoryTypeIndex_ = 0;
    VkDeviceSize tileStride_ = TILE_BYTE_SIZE;
    uint32_t tilesPerSlab_ = TILES_PER_SLAB;
    bool storageSupported_ = false;
    bool strideReady_ = false;
    SlabSlotAllocator slots_{TILES_PER_SLAB, 1};
    std::vector<SlabMemory> memories_;
    std::vector<std::vector<LiveImage>> images_;
};
