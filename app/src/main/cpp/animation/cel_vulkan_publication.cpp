#include "animation/cel_vulkan_publication.h"
#include <algorithm>
#include <new>
#include <limits>

namespace animation {
CelVulkanPublication::CelVulkanPublication() noexcept
    : active_(new (std::nothrow) CelVulkanImageSet) {
    for (auto& item : retired_) item.images.reset(new (std::nothrow) CelVulkanImageSet);
}
CelVulkanPublication::~CelVulkanPublication() {
    // A forgotten shutdown cannot establish that GPU readers are finished.
    // Leak non-vacant owners rather than running their unsafe destructors.
    if (!closed_) {
        if (active_ && !active_->vacant()) (void)active_.release();
        for (auto& item : retired_)
            if (item.images && !item.images->vacant()) (void)item.images.release();
    }
}
CelVulkanPublication::Use::Use(CelVulkanPublication& owner) : owner_(owner), lock_(owner.mutex_) {}
CelVulkanPublication::Use::~Use() {
    if (exposed_ && !settled_) owner_.unsafe_ = true;
}
const CelVulkanImageSet* CelVulkanPublication::Use::images() noexcept {
    if (settled_ || owner_.closed_ || owner_.unsafe_ || !owner_.active_ || owner_.active_->vacant()) return nullptr;
    exposed_ = true; return owner_.active_.get();
}
CelUploadInfo CelVulkanPublication::Use::info() const noexcept { return owner_.info_; }
bool CelVulkanPublication::Use::submitted(std::uint64_t serial) noexcept {
    if (!exposed_ || settled_ || !serial || serial <= owner_.lastSubmitted_ || serial <= owner_.completed_) return false;
    owner_.activeLastUse_ = serial; owner_.lastSubmitted_ = serial; settled_ = true; return true;
}
void CelVulkanPublication::Use::discard() noexcept { if (!settled_) settled_ = true; }

CelVulkanPublication::Pin::~Pin() { finish(false); }
void CelVulkanPublication::Pin::finish(bool safe) noexcept {
    if (!owner_) return;
    std::lock_guard<std::mutex> lock(owner_->mutex_);
    if (!safe) owner_->unsafe_ = true;
    --owner_->pins_;
    owner_ = nullptr;
    images_ = nullptr;
}
std::unique_ptr<CelVulkanPublication::Pin> CelVulkanPublication::pinForSynchronousReadback() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (closed_ || unsafe_ || !active_ || active_->vacant() || pins_ >= kMaxPins) return nullptr;
    std::unique_ptr<Pin> pin(new (std::nothrow) Pin(*this, active_.get(), info_));
    if (pin) ++pins_;
    return pin;
}

bool CelVulkanPublication::snapshot(Snapshot& out) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (closed_ || unsafe_ || !active_) return false;
    out = {this, generation_, info_, !active_->vacant()};
    return true;
}
bool CelVulkanPublication::install(const CelUploadInfo& info, CelVulkanImageSet& ready) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return installLocked(info, ready);
}
bool CelVulkanPublication::installIfUnchanged(const Snapshot& expected, const CelUploadInfo& info,
                                              CelVulkanImageSet& ready) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (expected.owner != this || expected.generation != generation_) return false;
    return installLocked(info, ready);
}
bool CelVulkanPublication::installLocked(const CelUploadInfo& info, CelVulkanImageSet& ready) noexcept {
    if (closed_ || unsafe_ || pins_ || generation_ == std::numeric_limits<std::uint64_t>::max() || !active_ || ready.vacant() || !info.track || info.frame < 0 ||
        !info.width || !info.height || info.width > 16384 || info.height > 16384 ||
        info.tileCount != ready.size() || (!info.cel && info.tileCount)) return false;
    Retired* slot = nullptr;
    if (!active_->vacant()) {
        for (auto& item : retired_) {
            if (item.images && item.images->vacant()) { slot = &item; break; }
        }
        if (!slot) return false;
    }
    if (slot) { slot->images->swap(*active_); slot->serial = activeLastUse_; }
    active_->swap(ready); info_ = info; activeLastUse_ = 0; ++generation_;
    return true;
}
bool CelVulkanPublication::collectCompleted(std::uint64_t serial) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (closed_ || unsafe_ || serial < completed_) return false;
    completed_ = serial;
    for (auto& item : retired_) {
        if (item.images && !item.images->vacant() && item.serial <= serial) {
            item.images->reset(); item.serial = 0;
        }
    }
    return true;
}
bool CelVulkanPublication::recoverAfterQueueIdle() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (closed_ || pins_) return false;
    for (auto& item : retired_) { if (item.images) item.images->reset(); item.serial = 0; }
    completed_ = std::max(completed_, lastSubmitted_);
    activeLastUse_ = 0; unsafe_ = false;
    return true;
}
bool CelVulkanPublication::shutdownAfterQueueIdle() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (closed_ || pins_) return false;
    if (active_) active_->reset();
    for (auto& item : retired_) { if (item.images) item.images->reset(); item.serial = 0; }
    closed_ = true;
    return true;
}
bool CelVulkanPublication::unsafe() noexcept {
    std::lock_guard<std::mutex> lock(mutex_); return unsafe_;
}
} // namespace animation
