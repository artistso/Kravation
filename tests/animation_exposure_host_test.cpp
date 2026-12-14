#include "animation/exposure_track.h"

#include <cstdint>
#include <iostream>
#include <limits>
#include <random>
#include <vector>

using namespace animation;

int main() {
    int failures = 0;
    const auto check = [&](bool ok, const char* message) {
        if (!ok) { std::cerr << "FAIL: " << message << '\n'; ++failures; }
    };
    ExposureTrack track;
    check(track.celAt(0) == kBlankCel && track.celAt(-1) == kBlankCel, "empty track");
    check(track.setExposure(2, 6, 1), "set exposure");
    check(track.celAt(1) == 0 && track.celAt(2) == 1 && track.celAt(7) == 1 && track.celAt(8) == 0,
          "half-open exposure boundaries");
    check(track.setExposure(4, 2, 2), "replace middle");
    check(track.celAt(3) == 1 && track.celAt(4) == 2 && track.celAt(5) == 2 && track.celAt(6) == 1,
          "replacement preserves both sides");
    check(track.setExposure(4, 2, 1) && track.exposures().size() == 1, "adjacent same-cel holds coalesce");
    check(track.setExposure(3, 4, kBlankCel), "clear exposure");
    check(track.celAt(2) == 1 && track.celAt(3) == 0 && track.celAt(6) == 0 && track.celAt(7) == 1,
          "blank cells preserve surrounding exposures");
    check(!track.setExposure(-1, 1, 3) && !track.setExposure(0, 0, 3) &&
          !track.setExposure(std::numeric_limits<Frame>::max() - 1, 2, 3), "reject invalid ranges");
    check(track.celAt(2) == 1 && track.celAt(7) == 1, "invalid ranges do not mutate");

    ExposureTrack loaded;
    check(loaded.loadExposures({{1, 3, 8}, {3, 5, 9}, {8, 10, 8}}), "load canonical exposure list");
    check(loaded.celAt(1) == 8 && loaded.celAt(3) == 9 && loaded.celAt(5) == 0, "loaded boundaries");
    check(!loaded.loadExposures({{-1, 2, 1}}) && !loaded.loadExposures({{0, 2, 0}}) &&
          !loaded.loadExposures({{1, 3, 1}, {2, 4, 2}}) &&
          !loaded.loadExposures({{1, 3, 1}, {3, 4, 1}}), "reject invalid loaded spans");
    check(loaded.celAt(1) == 8 && loaded.celAt(3) == 9, "failed load preserves previous timing");

    // Compare range edits to a simple per-frame oracle, including gaps and overlaps.
    ExposureTrack randomTrack;
    std::vector<CelId> expected(100, 0);
    std::mt19937 rng(0x5eed);
    for (int i = 0; i < 5000; ++i) {
        const int start = static_cast<int>(rng() % expected.size());
        const int length = 1 + static_cast<int>(rng() % (expected.size() - start));
        const CelId cel = rng() % 5;
        check(randomTrack.setExposure(start, length, cel), "random edit accepted");
        std::fill(expected.begin() + start, expected.begin() + start + length, cel);
        for (int frame = 0; frame < static_cast<int>(expected.size()); ++frame) {
            check(randomTrack.celAt(frame) == expected[frame], "random edit matches oracle");
        }
        const auto& spans = randomTrack.exposures();
        for (size_t n = 0; n < spans.size(); ++n) {
            check(spans[n].start >= 0 && spans[n].start < spans[n].end && spans[n].cel != 0,
                  "spans are nonempty and nonblank");
            if (n) check(spans[n-1].end <= spans[n].start &&
                         !(spans[n-1].end == spans[n].start && spans[n-1].cel == spans[n].cel),
                         "spans sorted, disjoint and coalesced");
        }
    }
    if (failures) return 1;
    std::cout << "Animation exposure tests passed\n";
}
