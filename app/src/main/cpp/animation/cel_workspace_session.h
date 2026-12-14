#pragma once

#include "cel_edit_session.h"
#include "cel_tile_upload.h"

namespace animation {

// Offline, single-threaded prototype for the save-before-switch contract.
// It owns its editor exclusively. None of its synchronous I/O belongs on a
// render/input thread. It is not a project lock and does not wire up a GPU.
enum class SwitchResult { Switched, InvalidTarget, SaveFailed, Conflict, DurabilityUncertain, Closed, RendererFailed, TooManyTiles };

class CelWorkspaceSession {
public:
    // This is a temporary bound for one prepared cel, not a project/cel limit.
    // A full transaction needs private staging resources in addition to the
    // currently visible cel; adapters must impose their own tighter budgets.
    static constexpr std::size_t kMaxPreparedTiles = 64;
    CelWorkspaceSession(const CelWorkspaceSession&) = delete;
    CelWorkspaceSession& operator=(const CelWorkspaceSession&) = delete;

    // Opening only reads an existing validated project; it creates no sidecar.
    static std::unique_ptr<CelWorkspaceSession> open(const fs::path& root, TrackId track, Frame frame) {
        auto editor = CelEditSession::open(root);
        if (!editor || !validateTarget(*editor, track, frame)) return nullptr;
        return std::unique_ptr<CelWorkspaceSession>(new CelWorkspaceSession(std::move(editor), track, frame));
    }

    TrackId track() const { return track_; }
    Frame frame() const { return frame_; }
    bool dirty() const { return dirty_; }
    bool usable() const { return editor_->usable(); }

    bool activeCel(ResolvedCel& out) const { return editor_->resolve(track_, frame_, out); }

    // Create either an empty cel or a copy of the active cel at this one frame.
    // A duplicate from a blank frame is rejected; use an explicit empty cel.
    bool makeCel(CelId destination, bool duplicateActive) {
        ResolvedCel active;
        if (!activeCel(active) || (duplicateActive && active.id == kBlankCel)) return false;
        if (!editor_->createExposedCel(track_, frame_, destination, duplicateActive ? active.id : kBlankCel)) return false;
        dirty_ = true;
        return true;
    }

    // These accept complete compressed sparse tiles, not a full image. Callers
    // provide unique IDs; failed operations preserve all previous staged work.
    bool setTile(std::uint32_t x, std::uint32_t y, std::uint64_t blobId,
                 const std::vector<std::uint8_t>& bytes) {
        ResolvedCel active;
        if (!activeCel(active) || !active.id || !editor_->setTile(active.id, x, y, blobId, bytes)) return false;
        dirty_ = true;
        return true;
    }
    bool eraseTile(std::uint32_t x, std::uint32_t y) {
        ResolvedCel active;
        if (!activeCel(active) || !active.id || !editor_->eraseTile(active.id, x, y)) return false;
        dirty_ = true;
        return true;
    }
    bool readTile(std::uint32_t x, std::uint32_t y, std::vector<std::uint8_t>& out) const {
        ResolvedCel active;
        if (!activeCel(active) || !active.id) return false;
        return editor_->readTile(active.id, x, y, out);
    }

    // Successful save clears dirty. Failures retain the current selection and
    // staged edits; uncertain durability freezes the underlying editor.
    EditCommitResult save() {
        if (!editor_->usable()) return EditCommitResult::Closed;
        if (!dirty_) return EditCommitResult::Committed;
        const auto result = editor_->commit();
        if (result == EditCommitResult::Committed) dirty_ = false;
        return result;
    }

    // Resolve and verify the entire destination before changing selection or
    // publishing pending edits. A failed save never discards the source cel.
    SwitchResult switchTo(TrackId track, Frame frame) {
        if (!editor_->usable()) return SwitchResult::Closed;
        if (!validateTarget(*editor_, track, frame)) return SwitchResult::InvalidTarget;
        if (track == track_ && frame == frame_) return SwitchResult::Switched;
        switch (save()) {
            case EditCommitResult::Committed: break;
            case EditCommitResult::NotCommitted: return SwitchResult::SaveFailed;
            case EditCommitResult::Conflict: return SwitchResult::Conflict;
            case EditCommitResult::DurabilityUncertain: return SwitchResult::DurabilityUncertain;
            case EditCommitResult::Closed: return SwitchResult::Closed;
        }
        track_ = track;
        frame_ = frame;
        return SwitchResult::Switched;
    }

    // Prepare one cel into a sink's private staging area. Decode only one tile
    // at a time, and never expose partial results. Pending edits are saved after
    // staging succeeds but before publish. If publication fails, selection and
    // the previously displayed cel remain unchanged (the save may have worked).
    // This is a synchronous experimental adapter contract, not GPU wiring.
    SwitchResult switchWithPreparedTiles(TrackId track, Frame frame, CelTileUploadSink& sink) {
        if (!editor_->usable()) return SwitchResult::Closed;
        ResolvedCel cel;
        if (!editor_->resolve(track, frame, cel)) return SwitchResult::InvalidTarget;
        if (cel.tiles.size() > kMaxPreparedTiles) return SwitchResult::TooManyTiles;
        const auto& project = editor_->index();
        CelUploadInfo info{track, frame, cel.id, project.width, project.height, cel.tiles.size()};
        struct Transaction {
            CelTileUploadSink& sink;
            bool published = false;
            ~Transaction() { if (!published) sink.abort(); }
        } transaction{sink};
        if (!sink.begin(info)) return SwitchResult::RendererFailed;
        std::vector<std::uint8_t> compressed;
        std::vector<std::uint8_t> raw(cel.tiles.empty() ? 0 : TILE_BYTE_SIZE);
        for (const auto& ref : cel.tiles) {
            if (!editor_->readTile(cel.id, ref.x, ref.y, compressed) || compressed.empty() ||
                LZ4_decompress_safe(reinterpret_cast<const char*>(compressed.data()),
                    reinterpret_cast<char*>(raw.data()), static_cast<int>(compressed.size()),
                    static_cast<int>(raw.size())) != static_cast<int>(TILE_BYTE_SIZE)) return SwitchResult::InvalidTarget;
            if (!sink.stage(ref.x, ref.y, raw.data(), raw.size())) return SwitchResult::RendererFailed;
        }
        // A repeated selection is still useful to refresh its staged pixels;
        // do not force a save simply because a preview was requested.
        if (track != track_ || frame != frame_) {
            switch (save()) {
                case EditCommitResult::Committed: break;
                case EditCommitResult::NotCommitted: return SwitchResult::SaveFailed;
                case EditCommitResult::Conflict: return SwitchResult::Conflict;
                case EditCommitResult::DurabilityUncertain: return SwitchResult::DurabilityUncertain;
                case EditCommitResult::Closed: return SwitchResult::Closed;
            }
        }
        if (!sink.publish()) return SwitchResult::RendererFailed;
        transaction.published = true;
        track_ = track;
        frame_ = frame;
        return SwitchResult::Switched;
    }

private:
    CelWorkspaceSession(std::unique_ptr<CelEditSession> editor, TrackId track, Frame frame)
        : editor_(std::move(editor)), track_(track), frame_(frame) {}
    static bool validateTarget(const CelEditSession& editor, TrackId track, Frame frame) {
        ResolvedCel cel;
        if (!editor.resolve(track, frame, cel)) return false;
        std::vector<std::uint8_t> tile;
        for (const auto& ref : cel.tiles) {
            if (!editor.readTile(cel.id, ref.x, ref.y, tile) || tile.empty()) return false;
        }
        return true;
    }
    std::unique_ptr<CelEditSession> editor_;
    TrackId track_;
    Frame frame_;
    bool dirty_ = false;
};
} // namespace animation
