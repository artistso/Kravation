#pragma once

#include "sequence.h"
#include <algorithm>
#include <cstdint>

// A monotonic-time-to-frame calculator. It renders nothing and schedules no work.
namespace animation {
class PlaybackClock {
public:
    explicit PlaybackClock(SequenceSettings settings) : settings_(settings) {}

    bool start(Frame frame, std::int64_t nowNs, bool loop) {
        if (!validSettings(settings_) || frame < 0 || frame >= settings_.frameCount || nowNs < 0) return false;
        anchorFrame_ = frame;
        anchorNs_ = nowNs;
        looping_ = loop;
        playing_ = true;
        return true;
    }

    Frame frameAt(std::int64_t nowNs) const {
        if (!playing_ || nowNs <= anchorNs_) return anchorFrame_;
        // 128-bit arithmetic avoids drift and overflow for long sessions and rational rates.
        const __int128 elapsed = static_cast<__int128>(nowNs) - anchorNs_;
        const __int128 frames = elapsed * settings_.fpsNumerator /
            (static_cast<__int128>(1'000'000'000) * settings_.fpsDenominator);
        const __int128 position = static_cast<__int128>(anchorFrame_) + frames;
        if (looping_) return static_cast<Frame>(position % settings_.frameCount);
        return position >= settings_.frameCount ? settings_.frameCount - 1 : static_cast<Frame>(position);
    }

    Frame pause(std::int64_t nowNs) {
        anchorFrame_ = frameAt(nowNs);
        playing_ = false;
        return anchorFrame_;
    }
    bool playing() const { return playing_; }

private:
    SequenceSettings settings_;
    Frame anchorFrame_ = 0;
    std::int64_t anchorNs_ = 0;
    bool looping_ = false;
    bool playing_ = false;
};
} // namespace animation
