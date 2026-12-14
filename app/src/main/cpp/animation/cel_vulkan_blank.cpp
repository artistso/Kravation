#include "animation/cel_vulkan_blank.h"
#include <algorithm>
#include <vector>

namespace animation {
namespace {
CelBlankResult publishTiles(CelGpuWorkspace& workspace, CelVulkanPublication& publication,
    VkPhysicalDevice physical, VkDevice device, std::uint32_t family, VkQueue queue,
    std::mutex& queueMutex, VkDeviceSize budget, bool requireBlank) {
    ResolvedCel cel;
    if (!workspace.usable() || workspace.workspaceDirty() || workspace.gpuDirty() || workspace.writePending() ||
        workspace.readbackPending() || workspace.gpuUncertain() || !workspace.activeCel(cel) || !cel.id ||
        !physical || !device || !queue) return CelBlankResult::NotReady;
    if (requireBlank && !cel.tiles.empty()) return CelBlankResult::NotBlank;
    CelVulkanPublication::Snapshot before;
    if (!publication.snapshot(before)) return CelBlankResult::NotReady;
    if (before.hasActive && before.info.cel == cel.id) return CelBlankResult::NotReady;
    const auto width = workspace.width(), height = workspace.height();
    const auto cols = (width + TILE_SIZE - 1) / TILE_SIZE, rows = (height + TILE_SIZE - 1) / TILE_SIZE;
    const auto count = static_cast<std::size_t>(cols) * rows;
    if (!count || count > kMaxVulkanCelUploadTiles) return CelBlankResult::TooManyTiles;
    CelVulkanUploadBatch batch;
    VkResult result = batch.initialize(physical, device, family, width, height, count, budget);
    if (result == VK_ERROR_DEVICE_LOST) { workspace.markGpuUncertain(); return CelBlankResult::GpuUncertain; }
    if (result != VK_SUCCESS) return CelBlankResult::ResourceFailure;
    std::vector<std::uint8_t> raw(TILE_BYTE_SIZE, 0), compressed;
    for (std::uint32_t y = 0; y < rows; ++y) {
        for (std::uint32_t x = 0; x < cols; ++x) {
            if (!workspace.readSavedTile(x, y, compressed)) return CelBlankResult::DataFailure;
            if (compressed.empty()) {
                std::fill(raw.begin(), raw.end(), 0);
            } else if (LZ4_decompress_safe(reinterpret_cast<const char*>(compressed.data()),
                        reinterpret_cast<char*>(raw.data()), static_cast<int>(compressed.size()),
                        static_cast<int>(raw.size())) != static_cast<int>(TILE_BYTE_SIZE)) {
                return CelBlankResult::DataFailure;
            }
            if (!batch.stage(x, y, raw.data(), raw.size())) return CelBlankResult::ResourceFailure;
        }
    }
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        result = batch.submit(queue);
    }
    if (result != VK_SUCCESS) { workspace.markGpuUncertain(); return CelBlankResult::GpuUncertain; }
    result = batch.wait(UINT64_MAX);
    if (result != VK_SUCCESS) { workspace.markGpuUncertain(); return CelBlankResult::GpuUncertain; }
    CelVulkanImageSet ready;
    if (!batch.take(ready)) { workspace.markGpuUncertain(); return CelBlankResult::GpuUncertain; }
    const CelUploadInfo info{workspace.track(), workspace.frame(), cel.id, width, height, count};
    return publication.installIfUnchanged(before, info, ready) ? CelBlankResult::Published : CelBlankResult::PublicationChanged;
}
} // namespace
CelBlankResult publishBlankCelTiles(CelGpuWorkspace& workspace, CelVulkanPublication& publication,
    VkPhysicalDevice physical, VkDevice device, std::uint32_t family, VkQueue queue,
    std::mutex& queueMutex, VkDeviceSize budget) {
    return publishTiles(workspace, publication, physical, device, family, queue, queueMutex, budget, true);
}
CelBlankResult publishSavedCelTiles(CelGpuWorkspace& workspace, CelVulkanPublication& publication,
    VkPhysicalDevice physical, VkDevice device, std::uint32_t family, VkQueue queue,
    std::mutex& queueMutex, VkDeviceSize budget) {
    return publishTiles(workspace, publication, physical, device, family, queue, queueMutex, budget, false);
}
} // namespace animation
