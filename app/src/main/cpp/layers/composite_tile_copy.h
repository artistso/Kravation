#pragma once
#include <vulkan/vulkan.h>
#include <cstdint>

// Copy a 256x256 composited tile into its clipped canvas position. Returns false
// without recording if the tile origin is outside the canvas. Negative tile
// coordinates clamp to zero, matching the painting compositor's existing path.
// Caller owns valid images/command buffer, non-aliasing resources, transitions,
// barriers, queue ownership, submission and lifetimes. Source must be in
// TRANSFER_SRC_OPTIMAL and destination in TRANSFER_DST_OPTIMAL. No clearing,
// synchronization, device failure handling or GLES interop is performed here.
bool recordCompositeTileCopy(VkCommandBuffer cmd, VkImage source, VkImage canvas,
    std::uint32_t canvasWidth, std::uint32_t canvasHeight, std::int32_t tileX, std::int32_t tileY) noexcept;
