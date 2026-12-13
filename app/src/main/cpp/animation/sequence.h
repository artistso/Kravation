#pragma once

#include "exposure_track.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// In-memory timing model only: cel IDs are references supplied by a future
// artwork store. No renderer, persistence, pixel ownership, or JNI is implied.
namespace animation {
using TrackId = std::uint64_t;
constexpr TrackId kInvalidTrack = 0;

struct SequenceSettings {
    Frame frameCount = 120;
    std::uint32_t fpsNumerator = 24;
    std::uint32_t fpsDenominator = 1;
};

inline bool validSettings(const SequenceSettings& s) {
    return s.frameCount >= 1 && s.frameCount <= 1'000'000 &&
        s.fpsNumerator >= 1 && s.fpsNumerator <= 120'000 &&
        s.fpsDenominator >= 1 && s.fpsDenominator <= 10'000 &&
        static_cast<std::uint64_t>(s.fpsNumerator) <= 240ULL * s.fpsDenominator;
}

struct SequenceTrack {
    TrackId id;
    std::string name;
    std::shared_ptr<const ExposureTrack> timing;
};

struct SequenceState {
    SequenceSettings settings;
    std::vector<SequenceTrack> tracks;
};

class Sequence {
public:
    static constexpr std::size_t kMaxTracks = 256;
    static constexpr std::size_t kMaxHistory = 128;

    const SequenceState& state() const { return state_; }
    bool canUndo() const { return !undo_.empty(); }
    bool canRedo() const { return !redo_.empty(); }

    // Refuse to trim occupied frames: a future UI must choose how to handle them.
    bool setSettings(const SequenceSettings& settings) {
        if (!validSettings(settings)) return false;
        for (const auto& track : state_.tracks) {
            if (!track.timing->exposures().empty() &&
                track.timing->exposures().back().end > settings.frameCount) return false;
        }
        if (state_.settings.frameCount == settings.frameCount &&
            state_.settings.fpsNumerator == settings.fpsNumerator &&
            state_.settings.fpsDenominator == settings.fpsDenominator) return true;
        SequenceState next = state_;
        next.settings = settings;
        commit(std::move(next));
        return true;
    }

    TrackId addTrack(const std::string& name) {
        if (name.empty() || name.size() > 128 || state_.tracks.size() >= kMaxTracks ||
            nextTrackId_ == kInvalidTrack) return kInvalidTrack;
        SequenceState next = state_;
        const auto id = nextTrackId_++;
        next.tracks.push_back({id, name, std::make_shared<ExposureTrack>()});
        commit(std::move(next));
        return id;
    }

    bool removeTrack(TrackId id) {
        const auto index = findTrack(id);
        if (index == state_.tracks.size()) return false;
        SequenceState next = state_;
        next.tracks.erase(next.tracks.begin() + static_cast<std::ptrdiff_t>(index));
        commit(std::move(next));
        return true;
    }

    bool renameTrack(TrackId id, const std::string& name) {
        const auto index = findTrack(id);
        if (index == state_.tracks.size() || name.empty() || name.size() > 128) return false;
        if (state_.tracks[index].name == name) return true;
        SequenceState next = state_;
        next.tracks[index].name = name;
        commit(std::move(next));
        return true;
    }

    // Half-open range [start, start+length); zero clears to an implicit blank.
    // The caller is responsible for validating cel IDs against its artwork store.
    bool setExposure(TrackId id, Frame start, Frame length, CelId cel) {
        const auto index = findTrack(id);
        if (index == state_.tracks.size() || start < 0 || length <= 0 ||
            start >= state_.settings.frameCount || length > state_.settings.frameCount - start) return false;
        SequenceState next = state_;
        auto timing = std::make_shared<ExposureTrack>(*next.tracks[index].timing);
        if (!timing->setExposure(start, length, cel)) return false;
        const auto& before = state_.tracks[index].timing->exposures();
        const auto& after = timing->exposures();
        if (before.size() == after.size() && std::equal(before.begin(), before.end(), after.begin(),
            [](const Exposure& a, const Exposure& b) {
                return a.start == b.start && a.end == b.end && a.cel == b.cel;
            })) return true;
        next.tracks[index].timing = std::move(timing);
        commit(std::move(next));
        return true;
    }

    CelId celAt(TrackId id, Frame frame) const {
        const auto index = findTrack(id);
        if (index == state_.tracks.size() || frame < 0 || frame >= state_.settings.frameCount) return kBlankCel;
        return state_.tracks[index].timing->celAt(frame);
    }

    bool undo() {
        if (undo_.empty()) return false;
        redo_.push_back(std::move(state_));
        state_ = std::move(undo_.back());
        undo_.pop_back();
        return true;
    }

    bool redo() {
        if (redo_.empty()) return false;
        pushUndo(std::move(state_));
        state_ = std::move(redo_.back());
        redo_.pop_back();
        return true;
    }

private:
    std::size_t findTrack(TrackId id) const {
        const auto it = std::find_if(state_.tracks.begin(), state_.tracks.end(),
                                     [id](const SequenceTrack& track) { return track.id == id; });
        return static_cast<std::size_t>(it - state_.tracks.begin());
    }
    void pushUndo(SequenceState value) {
        if (undo_.size() == kMaxHistory) undo_.erase(undo_.begin());
        undo_.push_back(std::move(value));
    }
    void commit(SequenceState next) {
        pushUndo(std::move(state_));
        state_ = std::move(next);
        redo_.clear();
    }
    SequenceState state_;
    TrackId nextTrackId_ = 1; // IDs are never reused after undo.
    std::vector<SequenceState> undo_;
    std::vector<SequenceState> redo_;
};
} // namespace animation
