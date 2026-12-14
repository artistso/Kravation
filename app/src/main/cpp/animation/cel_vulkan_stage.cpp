#include "animation/cel_vulkan_stage.h"
#include <array>
#include <vector>

namespace animation {
CelVulkanStageResult stageCelVulkanDirtyTiles(CelGpuWorkspace& workspace,
    VkPhysicalDevice physical, VkDevice device, std::uint32_t family, VkQueue queue, std::mutex& queueMutex,
    const CelVulkanStageSource* sources, std::size_t count, VkDeviceSize budget) {
    if (!sources || !count || count > CelGpuWorkspace::kMaxDirtyTiles) return CelVulkanStageResult::InvalidSources;
    CelGpuWorkspace::Snapshot snapshot;
    if (!workspace.beginReadback(snapshot)) return CelVulkanStageResult::NotReady;
    auto cancel = [&](CelVulkanStageResult result) { workspace.cancelReadback(snapshot); return result; };
    if (count != snapshot.count) return cancel(CelVulkanStageResult::InvalidSources);
    std::array<CelVulkanStageSource, CelGpuWorkspace::kMaxDirtyTiles> ordered{};
    std::array<CelVulkanReadbackBatch::Source, CelGpuWorkspace::kMaxDirtyTiles> gpuSources{};
    std::array<std::size_t, CelGpuWorkspace::kMaxDirtyTiles> gpuIndex{};
    std::size_t gpuCount = 0;
    for (std::size_t i = 0; i < count; ++i) {
        std::size_t found = count;
        for (std::size_t j = 0; j < count; ++j) if (sources[j].coord == snapshot.coords[i]) {
            if (found != count) return cancel(CelVulkanStageResult::InvalidSources);
            found = j;
        }
        if (found == count) return cancel(CelVulkanStageResult::InvalidSources);
        const auto& source = sources[found];
        if ((source.blob == 0) != (source.image == VK_NULL_HANDLE)) return cancel(CelVulkanStageResult::InvalidSources);
        ordered[i] = source;
        if (source.blob) {
            gpuIndex[i] = gpuCount;
            gpuSources[gpuCount++] = {source.coord.x, source.coord.y, source.image};
        }
    }
    std::vector<CelRawTileUpdate> updates;
    updates.reserve(count);
    CelVulkanReadbackBatch batch;
    if (gpuCount) {
        VkResult result = batch.initialize(physical, device, family, workspace.width(), workspace.height(),
                                           gpuSources.data(), gpuCount, budget);
        if (result == VK_ERROR_DEVICE_LOST) { workspace.markGpuUncertain(); return CelVulkanStageResult::GpuUncertain; }
        if (result != VK_SUCCESS) return cancel(CelVulkanStageResult::ResourceFailure);
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            result = batch.submit(queue);
        }
        if (result != VK_SUCCESS) { workspace.markGpuUncertain(); return CelVulkanStageResult::GpuUncertain; }
        result = batch.wait(UINT64_MAX);
        if (result != VK_SUCCESS) { workspace.markGpuUncertain(); return CelVulkanStageResult::GpuUncertain; }
    }
    for (std::size_t i = 0; i < count; ++i) {
        const auto& source = ordered[i];
        const std::uint8_t* pixels = nullptr;
        if (source.blob && !batch.pixels(gpuIndex[i], pixels)) {
            workspace.markGpuUncertain(); return CelVulkanStageResult::GpuUncertain;
        }
        updates.push_back({source.coord.x, source.coord.y, source.blob, pixels, source.blob ? TILE_BYTE_SIZE : 0});
    }
    if (!workspace.completeReadback(snapshot, updates)) return cancel(CelVulkanStageResult::StagingFailure);
    return CelVulkanStageResult::Staged;
}
CelVulkanStageResult stagePublishedCelDirtyTiles(CelGpuWorkspace& workspace,
    CelVulkanPublication& publication, VkPhysicalDevice physical, VkDevice device,
    std::uint32_t family, VkQueue queue, std::mutex& queueMutex,
    const CelPublishedStageTile* tiles, std::size_t count, VkDeviceSize budget) {
    if (!tiles || !count || count > CelGpuWorkspace::kMaxDirtyTiles) return CelVulkanStageResult::InvalidSources;
    auto use = publication.lockForRecording();
    const CelUploadInfo info = use.info();
    ResolvedCel active;
    if (!workspace.usable() || !workspace.activeCel(active) || !active.id ||
        info.track != workspace.track() || info.frame != workspace.frame() || info.cel != active.id ||
        info.width != workspace.width() || info.height != workspace.height()) return CelVulkanStageResult::NotReady;
    const auto* images = use.images();
    if (!images) return CelVulkanStageResult::NotReady;
    if (!images->belongsToDevice(device)) { use.discard(); return CelVulkanStageResult::NotReady; }
    std::array<CelVulkanStageSource, CelGpuWorkspace::kMaxDirtyTiles> sources{};
    for (std::size_t i = 0; i < count; ++i) {
        const auto* tile = images->find(tiles[i].coord.x, tiles[i].coord.y);
        if ((tile == nullptr) != (tiles[i].blob == 0)) {
            use.discard(); return CelVulkanStageResult::InvalidSources;
        }
        sources[i] = {tiles[i].coord, tile ? tile->image : VK_NULL_HANDLE, tiles[i].blob};
    }
    const auto result = stageCelVulkanDirtyTiles(workspace, physical, device, family, queue, queueMutex,
                                                  sources.data(), count, budget);
    // All non-uncertain paths either submitted nothing or observed the fence
    // before staging. On uncertainty leave the borrow unresolved: publication
    // will fail closed and retain its image set.
    if (result != CelVulkanStageResult::GpuUncertain) use.completedSynchronously();
    return result;
}
} // namespace animation
