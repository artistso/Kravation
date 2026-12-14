#pragma once

#include "cel_store.h"

#include <algorithm>
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace animation {

// Experimental single-writer, off-render-thread editor for an *existing* cel
// project. It does not draw, schedule, own GPU resources, or provide undo. It
// must never be used concurrently with another editor, export, or gallery copy.
// Keeping a session alive is necessary to retry an unsuccessful save.
enum class EditCommitResult { Committed, NotCommitted, Conflict, DurabilityUncertain, Closed };

struct ResolvedCel {
    CelId id = kBlankCel;               // zero means an implicit blank frame
    std::vector<CelTileRef> tiles;       // immutable sparse tile references
};

// One staged sparse-tile replacement. blob == 0 and empty bytes means erase;
// otherwise bytes must contain one verified compressed RGBA16F tile.
struct CelTileUpdate {
    std::uint32_t x = 0, y = 0;
    std::uint64_t blob = 0;
    std::vector<std::uint8_t> bytes;
};

class CelEditSession {
public:
    static constexpr std::size_t kMaxStagedBytes = 32u << 20;
    CelEditSession(const CelEditSession&) = delete;
    CelEditSession& operator=(const CelEditSession&) = delete;
    CelEditSession(CelEditSession&&) = delete;
    CelEditSession& operator=(CelEditSession&&) = delete;

    // Opens only a fully validated existing index. Never creates or modifies a
    // painting, and never replaces an unsupported or corrupt animation index.
    static std::unique_ptr<CelEditSession> open(const fs::path& root) {
        ProjectIndex index;
        std::vector<std::uint8_t> original;
        if (!detail::readBounded(root / "animation" / "index.bin", kMaxAnimationIndexBytes, original) ||
            !decodeProjectIndex(original, index) || !detail::validateBlobs(root, index)) return nullptr;
        return std::unique_ptr<CelEditSession>(new CelEditSession(root, std::move(index), std::move(original)));
    }

    const ProjectIndex& index() const { return index_; }
    bool usable() const { return usable_; }

    // The caller supplies globally unique nonzero IDs. IDs are never removed or
    // recycled by this API; exposed empty cels differ from implicit blank frames.
    bool createCel(CelId id) {
        if (!usable_ || id == kBlankCel || findCel(id) || index_.cels.size() >= kMaxAnimationCels) return false;
        ProjectIndex next = index_;
        next.cels.push_back({id, {}});
        return replaceIfEncodable(std::move(next));
    }

    // Duplicates references, not blob bytes. Later edits to either cel replace
    // only that cel's references; exposures of the original remain unchanged.
    bool duplicateCel(CelId source, CelId destination) {
        const auto* cel = findCel(source);
        if (!usable_ || !cel || !destination || findCel(destination) || index_.cels.size() >= kMaxAnimationCels) return false;
        StoredCel copy = *cel;
        copy.id = destination;
        ProjectIndex next = index_;
        next.cels.push_back(std::move(copy));
        return replaceIfEncodable(std::move(next));
    }

    // Create a cel and expose it in one metadata operation. A zero source makes
    // an empty cel; a nonzero source shares immutable tile blobs initially.
    // Replacing one frame of a hold does not alter the other exposed frames.
    // On failure neither the new cel nor the exposure becomes visible.
    bool createExposedCel(TrackId trackId, Frame frame, CelId destination, CelId source = kBlankCel) {
        if (!usable_ || !destination || findCel(destination) || index_.cels.size() >= kMaxAnimationCels ||
            frame < 0 || frame >= index_.settings.frameCount) return false;
        const StoredCel* original = source ? findCel(source) : nullptr;
        if (source && !original) return false;
        ProjectIndex next = index_;
        auto track = std::find_if(next.tracks.begin(), next.tracks.end(),
            [trackId](const StoredTrack& t) { return t.id == trackId; });
        if (track == next.tracks.end()) return false;
        ExposureTrack timing;
        if (!timing.loadExposures(track->exposures) || !timing.setExposure(frame, 1, destination)) return false;
        track->exposures = timing.exposures();
        StoredCel created = original ? *original : StoredCel{};
        created.id = destination;
        next.cels.push_back(std::move(created));
        return replaceIfEncodable(std::move(next));
    }

    // Stages one complete LZ4-compressed RGBA16F tile. blobId must be unique
    // or refer to identical already-stored bytes. No GPU pixels cross JNI here.
    // Memory is bounded, and failure leaves index and staged blobs unchanged.
    bool setTile(CelId id, std::uint32_t x, std::uint32_t y, std::uint64_t blobId,
                 const std::vector<std::uint8_t>& bytes) {
        const auto* cel = findCel(id);
        if (!usable_ || !cel || !blobId || x >= (index_.width + 255) / 256 ||
            y >= (index_.height + 255) / 256 || !detail::validBlob(bytes)) return false;
        auto staged = staged_.find(blobId);
        if (staged != staged_.end() && staged->second != bytes) return false;
        if (staged == staged_.end()) {
            if (bytes.size() > kMaxStagedBytes - stagedBytes_) return false;
            // This also protects old, unreferenced recovery blobs from reuse.
            std::error_code ec;
            const auto status = fs::symlink_status(detail::blobPath(root_, blobId), ec);
            if (ec && ec != std::errc::no_such_file_or_directory) return false;
            if (status.type() != fs::file_type::not_found) {
                std::vector<std::uint8_t> existing;
                if (!detail::readBounded(detail::blobPath(root_, blobId), kMaxCelBlobBytes, existing) || existing != bytes) return false;
            }
        }
        CelTileRef ref{x, y, blobId, static_cast<std::uint32_t>(bytes.size()), animationCrc32(bytes.data(), bytes.size())};
        ProjectIndex next = index_;
        auto* edited = findCel(next, id);
        auto tile = std::find_if(edited->tiles.begin(), edited->tiles.end(),
            [x, y](const CelTileRef& t) { return t.x == x && t.y == y; });
        if (tile == edited->tiles.end()) edited->tiles.push_back(ref); else *tile = ref;
        if (!replaceIfEncodable(std::move(next))) return false;
        if (staged == staged_.end()) { stagedBytes_ += bytes.size(); staged_.emplace(blobId, bytes); }
        return true;
    }

    // All-or-nothing metadata/staging update for one completed readback batch.
    // Validates every tile, ID, disk collision, and limit before publication.
    // This is in-memory atomicity, not durability; commit() is still required.
    static constexpr std::size_t kMaxTileUpdates = 64;
    bool applyTileBatch(CelId id, const std::vector<CelTileUpdate>& updates) {
        if (!usable_ || !findCel(id) || updates.empty() || updates.size() > kMaxTileUpdates) return false;
        std::unordered_set<std::uint64_t> coordinates;
        std::unordered_map<std::uint64_t, std::vector<std::uint8_t>> additions;
        std::size_t addedBytes = 0;
        ProjectIndex next = index_;
        auto* edited = findCel(next, id);
        for (const auto& update : updates) {
            if (update.x >= (index_.width + 255) / 256 || update.y >= (index_.height + 255) / 256 ||
                !coordinates.insert((std::uint64_t(update.x) << 32) | update.y).second) return false;
            auto tile = std::find_if(edited->tiles.begin(), edited->tiles.end(),
                [&](const CelTileRef& t) { return t.x == update.x && t.y == update.y; });
            if (!update.blob) {
                if (!update.bytes.empty()) return false;
                if (tile != edited->tiles.end()) edited->tiles.erase(tile);
                continue;
            }
            if (!detail::validBlob(update.bytes)) return false;
            const auto staged = staged_.find(update.blob);
            const auto added = additions.find(update.blob);
            if ((staged != staged_.end() && staged->second != update.bytes) ||
                (added != additions.end() && added->second != update.bytes)) return false;
            if (staged == staged_.end() && added == additions.end()) {
                if (addedBytes > kMaxStagedBytes - stagedBytes_ ||
                    update.bytes.size() > kMaxStagedBytes - stagedBytes_ - addedBytes) return false;
                std::error_code ec;
                const auto status = fs::symlink_status(detail::blobPath(root_, update.blob), ec);
                if (ec && ec != std::errc::no_such_file_or_directory) return false;
                if (status.type() != fs::file_type::not_found) {
                    std::vector<std::uint8_t> existing;
                    if (!detail::readBounded(detail::blobPath(root_, update.blob), kMaxCelBlobBytes, existing) || existing != update.bytes) return false;
                }
                addedBytes += update.bytes.size();
                additions.emplace(update.blob, update.bytes);
            }
            CelTileRef ref{update.x, update.y, update.blob, static_cast<std::uint32_t>(update.bytes.size()),
                animationCrc32(update.bytes.data(), update.bytes.size())};
            if (tile == edited->tiles.end()) edited->tiles.push_back(ref); else *tile = ref;
        }
        std::vector<std::uint8_t> encoded;
        if (!encodeProjectIndex(next, encoded)) return false;
        for (auto& [blob, bytes] : additions) staged_.emplace(blob, std::move(bytes));
        stagedBytes_ += addedBytes;
        index_ = std::move(next);
        return true;
    }

    bool eraseTile(CelId id, std::uint32_t x, std::uint32_t y) {
        if (!usable_ || !findCel(id) || x >= (index_.width + 255) / 256 || y >= (index_.height + 255) / 256) return false;
        ProjectIndex next = index_;
        auto& tiles = findCel(next, id)->tiles;
        tiles.erase(std::remove_if(tiles.begin(), tiles.end(),
            [x, y](const CelTileRef& t) { return t.x == x && t.y == y; }), tiles.end());
        return replaceIfEncodable(std::move(next));
    }

    // Edits exposure timing; all frames referencing a cel share its artwork.
    // Duplicate the cel first when only one frame should diverge from a hold.
    bool setExposure(TrackId trackId, Frame start, Frame length, CelId cel) {
        if (!usable_ || (cel != kBlankCel && !findCel(cel)) || start < 0 || length <= 0 ||
            start >= index_.settings.frameCount || length > index_.settings.frameCount - start) return false;
        ProjectIndex next = index_;
        auto track = std::find_if(next.tracks.begin(), next.tracks.end(),
            [trackId](const StoredTrack& t) { return t.id == trackId; });
        if (track == next.tracks.end()) return false;
        ExposureTrack timing;
        if (!timing.loadExposures(track->exposures) || !timing.setExposure(start, length, cel)) return false;
        track->exposures = timing.exposures();
        return replaceIfEncodable(std::move(next));
    }

    // Invalid track/frame fails without modifying out; blank is a valid result.
    bool resolve(TrackId trackId, Frame frame, ResolvedCel& out) const {
        if (!usable_ || frame < 0 || frame >= index_.settings.frameCount) return false;
        const auto track = std::find_if(index_.tracks.begin(), index_.tracks.end(),
            [trackId](const StoredTrack& t) { return t.id == trackId; });
        if (track == index_.tracks.end()) return false;
        const auto after = std::upper_bound(track->exposures.begin(), track->exposures.end(), frame,
            [](Frame f, const Exposure& e) { return f < e.start; });
        ResolvedCel result;
        if (after != track->exposures.begin()) {
            const auto& e = *std::prev(after);
            if (frame < e.end) {
                const auto* cel = findCel(e.cel);
                if (!cel) return false;
                result.id = cel->id;
                result.tiles = cel->tiles;
            }
        }
        out = std::move(result);
        return true;
    }

    // Returns compressed bytes, or an empty vector for a missing sparse tile.
    // Output is unchanged on corruption/failure, and checks are repeated on read.
    bool readTile(CelId id, std::uint32_t x, std::uint32_t y, std::vector<std::uint8_t>& out) const {
        const auto* cel = findCel(id);
        if (!usable_ || !cel || x >= (index_.width + 255) / 256 || y >= (index_.height + 255) / 256) return false;
        auto tile = std::find_if(cel->tiles.begin(), cel->tiles.end(),
            [x, y](const CelTileRef& t) { return t.x == x && t.y == y; });
        if (tile == cel->tiles.end()) { out.clear(); return true; }
        std::vector<std::uint8_t> bytes;
        const auto staged = staged_.find(tile->blob);
        if (staged != staged_.end()) bytes = staged->second;
        else if (!detail::readBounded(detail::blobPath(root_, tile->blob), kMaxCelBlobBytes, bytes)) return false;
        if (bytes.size() != tile->bytes || animationCrc32(bytes.data(), bytes.size()) != tile->checksum ||
            !detail::validBlob(bytes)) return false;
        out = std::move(bytes);
        return true;
    }

    EditCommitResult commit() {
        if (!usable_) return EditCommitResult::Closed;
        std::vector<std::uint8_t> current;
        if (!detail::readBounded(root_ / "animation" / "index.bin", kMaxAnimationIndexBytes, current)) return EditCommitResult::NotCommitted;
        if (current != baseline_) return EditCommitResult::Conflict;
        std::unordered_set<std::uint64_t> referenced;
        for (const auto& cel : index_.cels) for (const auto& tile : cel.tiles) referenced.insert(tile.blob);
        for (const auto& [id, bytes] : staged_) {
            if (referenced.count(id) && !putCelBlob(root_, id, bytes)) return EditCommitResult::NotCommitted;
        }
        std::vector<std::uint8_t> encoded;
        if (!encodeProjectIndex(index_, encoded)) return EditCommitResult::NotCommitted;
        const auto result = commitCelProject(root_, index_);
        if (result == CommitResult::DurabilityUncertain) { usable_ = false; return EditCommitResult::DurabilityUncertain; }
        if (result != CommitResult::Committed) return EditCommitResult::NotCommitted;
        baseline_ = std::move(encoded);
        staged_.clear(); stagedBytes_ = 0;
        return EditCommitResult::Committed;
    }

private:
    CelEditSession(fs::path root, ProjectIndex index, std::vector<std::uint8_t> baseline)
        : root_(std::move(root)), index_(std::move(index)), baseline_(std::move(baseline)) {}
    static StoredCel* findCel(ProjectIndex& p, CelId id) {
        auto it = std::find_if(p.cels.begin(), p.cels.end(), [id](const StoredCel& cel) { return cel.id == id; });
        return it == p.cels.end() ? nullptr : &*it;
    }
    const StoredCel* findCel(CelId id) const {
        auto it = std::find_if(index_.cels.begin(), index_.cels.end(), [id](const StoredCel& cel) { return cel.id == id; });
        return it == index_.cels.end() ? nullptr : &*it;
    }
    bool replaceIfEncodable(ProjectIndex next) {
        std::vector<std::uint8_t> ignored;
        if (!encodeProjectIndex(next, ignored)) return false;
        index_ = std::move(next);
        return true;
    }

    fs::path root_;
    ProjectIndex index_;
    std::vector<std::uint8_t> baseline_;
    std::unordered_map<std::uint64_t, std::vector<std::uint8_t>> staged_;
    std::size_t stagedBytes_ = 0;
    bool usable_ = true;
};
} // namespace animation
