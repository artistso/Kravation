#pragma once

#include "animation/cel_workspace_session.h"
#include <array>
#include <limits>

namespace animation {

struct CelDirtyCoord {
    std::uint32_t x = 0, y = 0;
    bool operator==(const CelDirtyCoord&) const = default;
};

enum class GpuSaveResult { Committed, GpuDirty, WritePending, ReadbackPending, GpuUncertain, NotCommitted, Conflict, DurabilityUncertain, Closed };

// Experimental single-owner save gate for a GPU-backed cel. This object owns
// the workspace so callers cannot accidentally save/switch around the gate.
// All calls (including renderer write registration) MUST be serialized by the
// same external owner. This class does not synchronize Vulkan/GLES, own images,
// submit or wait on fences, detect unreported writes, or implement recovery.
// It must not be used on input/render threads for I/O or compression.
//
// Before recording/submitting ANY GPU write (including undo, erase or clear),
// atomically register ALL affected coordinates. If registration fails, the
// caller MUST NOT perform the write. The renderer must maintain image identity,
// order and lifetime, and must not let unregistered writes bypass this gate.
// Dirty state is intentionally retained after failed/cancelled operations.
class CelGpuWorkspace {
public:
    static constexpr std::size_t kMaxDirtyTiles = CelEditSession::kMaxTileUpdates;
    CelGpuWorkspace(const CelGpuWorkspace&) = delete;
    CelGpuWorkspace& operator=(const CelGpuWorkspace&) = delete;
    static std::unique_ptr<CelGpuWorkspace> open(const fs::path& root, TrackId track, Frame frame) {
        auto workspace = CelWorkspaceSession::open(root, track, frame);
        return workspace ? std::unique_ptr<CelGpuWorkspace>(new CelGpuWorkspace(std::move(workspace))) : nullptr;
    }
    TrackId track() const { return workspace_->track(); }
    Frame frame() const { return workspace_->frame(); }
    std::uint32_t width() const { return workspace_->width(); }
    std::uint32_t height() const { return workspace_->height(); }
    bool activeCel(ResolvedCel& out) const { return workspace_->activeCel(out); }
    bool gpuDirty() const { return dirtyCount_ != 0; }
    bool workspaceDirty() const { return workspace_->dirty(); }
    bool readbackPending() const { return pending_; }
    bool writePending() const { return writePending_; }
    bool gpuUncertain() const { return writeUncertain_; }
    bool usable() const { return workspace_->usable(); }
    // Read a saved compressed tile only when no CPU/GPU edits can be bypassed.
    // Output stays unchanged on error; an absent sparse tile yields empty bytes.
    // Caller must serialize this workspace, and this does synchronous disk I/O.
    bool readSavedTile(std::uint32_t x, std::uint32_t y, std::vector<std::uint8_t>& out) const {
        return workspace_->usable() && !workspace_->dirty() && !pending_ && !writePending_ &&
            !writeUncertain_ && !dirtyCount_ && workspace_->readTile(x, y, out);
    }

    // Creating/replacing the active cel while readback or GPU edits exist is
    // forbidden. A newly created cel must be saved before treating it as durable.
    bool makeCel(CelId id, bool duplicate) {
        return !pending_ && !writePending_ && !writeUncertain_ && !dirtyCount_ && workspace_->makeCel(id, duplicate);
    }

    // Transactionally mark the complete set of tiles a GPU operation may write.
    // One write transaction may be outstanding. Writes are refused while a
    // snapshot is outstanding; the renderer must freeze/reject writes then.
    struct WriteTicket { std::uint64_t session = 0, id = 0; };
    bool registerGpuWrite(const CelDirtyCoord* coords, std::size_t count, WriteTicket& ticket) {
        CelReadbackToken token;
        if (pending_ || writePending_ || writeUncertain_ || !workspace_->usable() ||
            !workspace_->captureReadbackToken(token) || !coords || !count || count > kMaxDirtyTiles ||
            epoch_ == std::numeric_limits<std::uint64_t>::max()) return false;
        auto next = dirty_;
        auto nextCount = dirtyCount_;
        const auto cols = (workspace_->width() + TILE_SIZE - 1) / TILE_SIZE;
        const auto rows = (workspace_->height() + TILE_SIZE - 1) / TILE_SIZE;
        for (std::size_t i = 0; i < count; ++i) {
            if (coords[i].x >= cols || coords[i].y >= rows) return false;
            bool found = false;
            for (std::size_t j = 0; j < nextCount; ++j) if (next[j] == coords[i]) { found = true; break; }
            if (!found) {
                if (nextCount == kMaxDirtyTiles) return false;
                next[nextCount++] = coords[i];
            }
        }
        dirty_ = next; dirtyCount_ = nextCount; ++epoch_; writePending_ = true;
        pendingWrite_ = {token.session, epoch_}; ticket = pendingWrite_;
        return true;
    }
    // True certifies that all writes are submitted/ordered before subsequent
    // readback and their dependencies are managed by the caller. False (or an
    // ambiguous outcome) permanently freezes this gate: do not save/switch or
    // treat GPU data as valid. Device/recovery handling is not implemented.
    bool finishGpuWrite(const WriteTicket& ticket, bool submittedAndOrdered) {
        if (!writePending_ || ticket.session != pendingWrite_.session || ticket.id != pendingWrite_.id) return false;
        writePending_ = false; pendingWrite_ = {};
        if (!submittedAndOrdered) writeUncertain_ = true;
        return true;
    }

    // Any device loss, fence/ownership uncertainty, or externally detected
    // untracked write freezes the gate. This is irreversible: this prototype
    // cannot reconcile or recover the authoritative GPU contents. Caller still
    // owns all pending GPU work and must safely resolve resource lifetimes.
    void markGpuUncertain() { writeUncertain_ = true; }

    struct Snapshot {
        // Opaque identity plus coordinates to copy in exactly this order.
        std::uint64_t session = 0, id = 0;
        std::size_t count = 0;
        std::array<CelDirtyCoord, kMaxDirtyTiles> coords{};
    };
    // Caller must obtain a consistent GPU image snapshot on its renderer queue.
    // False leaves the output unchanged. Only one readback may be outstanding.
    bool beginReadback(Snapshot& out) {
        CelReadbackToken token;
        if (pending_ || writePending_ || writeUncertain_ || !dirtyCount_ || !workspace_->usable() ||
            nextSnapshot_ == std::numeric_limits<std::uint64_t>::max() ||
            !workspace_->captureReadbackToken(token)) return false;
        pending_ = true; pendingToken_ = token; pendingEpoch_ = epoch_;
        pendingSnapshot_ = {}; pendingSnapshot_.session = token.session;
        pendingSnapshot_.id = ++nextSnapshot_; pendingSnapshot_.count = dirtyCount_;
        for (std::size_t i = 0; i < dirtyCount_; ++i) pendingSnapshot_.coords[i] = dirty_[i];
        out = pendingSnapshot_;
        return true;
    }
    // On a successful GPU fence and (if required) noncoherent invalidation,
    // pass all tiles in snapshot order. Zero blob with null/zero data denotes an
    // explicit erasure. All GPU writes must remain frozen until completion. False
    // never clears dirty work; caller may cancel and retry. A successful stage
    // still requires save() to make it durable.
    bool completeReadback(const Snapshot& snapshot, const std::vector<CelRawTileUpdate>& tiles) {
        if (writeUncertain_ || !matchesPending(snapshot) || pendingEpoch_ != epoch_ || tiles.size() != pendingSnapshot_.count) return false;
        for (std::size_t i = 0; i < tiles.size(); ++i)
            if (tiles[i].x != pendingSnapshot_.coords[i].x || tiles[i].y != pendingSnapshot_.coords[i].y) return false;
        if (!workspace_->stageReadback(pendingToken_, tiles)) return false;
        dirtyCount_ = 0; pending_ = false; pendingSnapshot_ = {};
        return true;
    }
    // Cancel only after the renderer has safely dealt with its GPU work and
    // resources; this method itself does not wait or release GPU resources.
    bool cancelReadback(const Snapshot& snapshot) {
        if (!matchesPending(snapshot)) return false;
        pending_ = false; pendingSnapshot_ = {};
        return true;
    }
    GpuSaveResult save() {
        if (!workspace_->usable()) return GpuSaveResult::Closed;
        if (writeUncertain_) return GpuSaveResult::GpuUncertain;
        if (writePending_) return GpuSaveResult::WritePending;
        if (pending_) return GpuSaveResult::ReadbackPending;
        if (dirtyCount_) return GpuSaveResult::GpuDirty;
        switch (workspace_->save()) {
            case EditCommitResult::Committed: return GpuSaveResult::Committed;
            case EditCommitResult::NotCommitted: return GpuSaveResult::NotCommitted;
            case EditCommitResult::Conflict: return GpuSaveResult::Conflict;
            case EditCommitResult::DurabilityUncertain: return GpuSaveResult::DurabilityUncertain;
            case EditCommitResult::Closed: return GpuSaveResult::Closed;
        }
        return GpuSaveResult::Closed;
    }
    // No selection changes or publication until every GPU edit is staged.
    SwitchResult switchWithPreparedTiles(TrackId track, Frame frame, CelTileUploadSink& sink) {
        if (!workspace_->usable()) return SwitchResult::Closed;
        if (pending_ || writePending_ || writeUncertain_ || dirtyCount_) return SwitchResult::GpuDirty;
        return workspace_->switchWithPreparedTiles(track, frame, sink);
    }
private:
    explicit CelGpuWorkspace(std::unique_ptr<CelWorkspaceSession> workspace) : workspace_(std::move(workspace)) {}
    bool matchesPending(const Snapshot& snapshot) const {
        if (!pending_ || snapshot.session != pendingSnapshot_.session || snapshot.id != pendingSnapshot_.id ||
            snapshot.count != pendingSnapshot_.count) return false;
        for (std::size_t i = 0; i < snapshot.count; ++i)
            if (!(snapshot.coords[i] == pendingSnapshot_.coords[i])) return false;
        return true;
    }
    std::unique_ptr<CelWorkspaceSession> workspace_;
    std::array<CelDirtyCoord, kMaxDirtyTiles> dirty_{};
    std::size_t dirtyCount_ = 0;
    std::uint64_t epoch_ = 0, nextSnapshot_ = 0, pendingEpoch_ = 0;
    bool pending_ = false, writePending_ = false, writeUncertain_ = false;
    WriteTicket pendingWrite_{};
    CelReadbackToken pendingToken_{};
    Snapshot pendingSnapshot_{};
};
} // namespace animation
