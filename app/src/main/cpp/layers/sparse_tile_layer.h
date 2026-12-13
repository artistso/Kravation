#pragma once

#include "layers/tile_types.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <string>
#include <unordered_map>

struct TileHandle {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t slabIndex = 0;
    uint32_t slotIndex = 0;
    uint32_t generation = 0;

    bool valid() const { return image != VK_NULL_HANDLE; }
};

class VulkanTilePool;

// One raster layer as a sparse hash of 256x256 RGBA16F tiles.
// Empty regions are absent from `tiles` and cost no VRAM.
class SparseRasterLayer {
public:
    uint32_t layerId = 0;
    std::string name;
    float opacity = 1.0f;
    BlendMode blendMode = BlendMode::Normal;
    bool visible = true;
    bool alphaLock = false;
    bool clippingMask = false;
    uint32_t maskLayerId = kNoLayerId;
    std::unordered_map<TileCoord, TileHandle, TileCoordHash> tiles;

    explicit SparseRasterLayer(uint32_t id) : layerId(id) {}

    TileHandle getOrCreateTile(TileCoord coord, VulkanTilePool& pool, VkCommandBuffer cmd);
    void removeTile(TileCoord coord, VulkanTilePool& pool);
    // Frees the tile when every alpha sample is < 1e-5. existsAfter is false in that case.
    bool pruneIfEmpty(TileCoord coord, const void* rgba16f, VulkanTilePool& pool, uint64_t serial);
};
