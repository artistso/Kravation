#include "animation/cel_vulkan_blank.h"
#include <algorithm>
#include <array>
#include <optional>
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

namespace animation {
namespace {
class WritableCelSwitchSink final : public CelTileUploadSink {
public:
    WritableCelSwitchSink(CelVulkanPublication& publication, VkPhysicalDevice physical, VkDevice device,
        std::uint32_t family, VkQueue queue, std::mutex& mutex, VkDeviceSize budget)
        : publication_(publication), physical_(physical), device_(device), family_(family),
          queue_(queue), mutex_(mutex), budget_(budget) {}
    bool uncertain() const { return uncertain_; }
    bool begin(const CelUploadInfo& info) noexcept override {
        if (used_ || !physical_ || !device_ || !queue_ || !info.track || !info.cel ||
            !info.width || !info.height || info.width > 16384 || info.height > 16384) return false;
        used_ = true;
        columns_ = (info.width + TILE_SIZE - 1) / TILE_SIZE;
        rows_ = (info.height + TILE_SIZE - 1) / TILE_SIZE;
        const std::size_t count = static_cast<std::size_t>(columns_) * rows_;
        if (!count || count > kMaxVulkanCelUploadTiles || info.tileCount > count || !publication_.snapshot(snapshot_)) return false;
        info_ = info; sparseCount_ = info.tileCount; info_.tileCount = count;
        batch_.emplace();
        const VkResult result = batch_->initialize(physical_, device_, family_, info.width, info.height, count, budget_);
        if (result == VK_ERROR_DEVICE_LOST) uncertain_ = true;
        return result == VK_SUCCESS;
    }
    bool stage(std::uint32_t x, std::uint32_t y, const std::uint8_t* bytes, std::size_t size) noexcept override {
        if (!batch_ || x >= columns_ || y >= rows_ || staged_ >= sparseCount_) return false;
        const std::size_t i = static_cast<std::size_t>(y) * columns_ + x;
        if (present_[i] || !batch_->stage(x, y, bytes, size)) return false;
        present_[i] = true; ++staged_; return true;
    }
    bool publish() noexcept override {
        if (!batch_ || staged_ != sparseCount_) return false;
        std::vector<std::uint8_t> blank(TILE_BYTE_SIZE, 0);
        for (std::uint32_t y = 0; y < rows_; ++y) for (std::uint32_t x = 0; x < columns_; ++x) {
            const std::size_t i = static_cast<std::size_t>(y) * columns_ + x;
            if (!present_[i] && !batch_->stage(x, y, blank.data(), blank.size())) return false;
        }
        VkResult result;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            result = batch_->submit(queue_);
        }
        if (result != VK_SUCCESS) { uncertain_ = true; return false; }
        result = batch_->wait(UINT64_MAX);
        if (result != VK_SUCCESS) { uncertain_ = true; return false; }
        CelVulkanImageSet ready;
        if (!batch_->take(ready)) { uncertain_ = true; return false; }
        return publication_.installIfUnchanged(snapshot_, info_, ready);
    }
    void abort() noexcept override { batch_.reset(); }
private:
    CelVulkanPublication& publication_;
    VkPhysicalDevice physical_; VkDevice device_; std::uint32_t family_; VkQueue queue_;
    std::mutex& mutex_; VkDeviceSize budget_;
    CelVulkanPublication::Snapshot snapshot_{};
    CelUploadInfo info_{};
    std::optional<CelVulkanUploadBatch> batch_;
    std::array<bool, kMaxVulkanCelUploadTiles> present_{};
    std::uint32_t columns_ = 0, rows_ = 0;
    std::size_t sparseCount_ = 0, staged_ = 0;
    bool used_ = false, uncertain_ = false;
};
}
SwitchResult switchWithWritableCelTiles(CelGpuWorkspace& workspace, CelVulkanPublication& publication,
    TrackId track, Frame frame, VkPhysicalDevice physical, VkDevice device,
    std::uint32_t family, VkQueue queue, std::mutex& queueMutex, VkDeviceSize budget) {
    if (!workspace.usable()) return SwitchResult::Closed;
    if (workspace.track() == track && workspace.frame() == frame && workspace.workspaceDirty())
        return SwitchResult::GpuDirty;
    WritableCelSwitchSink sink(publication, physical, device, family, queue, queueMutex, budget);
    const auto result = workspace.switchWithPreparedTiles(track, frame, sink);
    if (sink.uncertain()) workspace.markGpuUncertain();
    return result;
}
} // namespace animation
