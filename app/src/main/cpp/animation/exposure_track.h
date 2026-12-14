#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <iterator>
#include <vector>

// Time is measured in whole frames. Intervals are half-open [start, end).
// A cel ID identifies shared artwork, not a copy per exposed frame. Zero is
// reserved for an empty cell. This model owns timing only, not cel pixels.
namespace animation {
using Frame = std::int64_t;
using CelId = std::uint64_t;
constexpr CelId kBlankCel = 0;

struct Exposure {
    Frame start;
    Frame end;
    CelId cel;
};

class ExposureTrack {
public:
    const std::vector<Exposure>& exposures() const { return exposures_; }

    // Load canonical timing without quadratic repeated insertion. A rejected
    // input never modifies the existing track; sequence bounds and cel ownership
    // are validated separately by the project index.
    bool loadExposures(const std::vector<Exposure>& exposures) {
        Frame previousEnd = 0;
        CelId previousCel = kBlankCel;
        for (const auto& exposure : exposures) {
            if (exposure.start < previousEnd || exposure.end <= exposure.start ||
                exposure.cel == kBlankCel ||
                (exposure.start == previousEnd && exposure.cel == previousCel)) return false;
            previousEnd = exposure.end;
            previousCel = exposure.cel;
        }
        exposures_ = exposures;
        return true;
    }

    CelId celAt(Frame frame) const {
        if (frame < 0) return kBlankCel;
        const auto it = std::upper_bound(exposures_.begin(), exposures_.end(), frame,
            [](Frame f, const Exposure& exposure) { return f < exposure.start; });
        if (it == exposures_.begin()) return kBlankCel;
        const Exposure& previous = *std::prev(it);
        return frame < previous.end ? previous.cel : kBlankCel;
    }

    // Replace [start, start + length), preserving material outside the range.
    // Blank exposures are implicit. Invalid or overflowing ranges do nothing.
    bool setExposure(Frame start, Frame length, CelId cel) {
        if (start < 0 || length <= 0 || start > std::numeric_limits<Frame>::max() - length) {
            return false;
        }
        const Frame end = start + length;
        std::vector<Exposure> next;
        next.reserve(exposures_.size() + 2);
        bool inserted = false;
        const auto insertReplacement = [&]() {
            if (!inserted) {
                if (cel != kBlankCel) next.push_back({start, end, cel});
                inserted = true;
            }
        };
        for (const auto& exposure : exposures_) {
            if (exposure.end <= start) {
                next.push_back(exposure);
            } else if (exposure.start >= end) {
                insertReplacement();
                next.push_back(exposure);
            } else {
                if (exposure.start < start) {
                    next.push_back({exposure.start, start, exposure.cel});
                }
                insertReplacement();
                if (exposure.end > end) {
                    next.push_back({end, exposure.end, exposure.cel});
                }
            }
        }
        insertReplacement();
        std::vector<Exposure> merged;
        merged.reserve(next.size());
        for (const auto& exposure : next) {
            if (!merged.empty() && merged.back().end == exposure.start &&
                merged.back().cel == exposure.cel) {
                merged.back().end = exposure.end;
            } else {
                merged.push_back(exposure);
            }
        }
        exposures_.swap(merged);
        return true;
    }

private:
    std::vector<Exposure> exposures_;
};
} // namespace animation
