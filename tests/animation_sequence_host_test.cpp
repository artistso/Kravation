#include "animation/sequence.h"
#include "animation/playback_clock.h"
#include <cstdint>
#include <iostream>
#include <limits>
#include <random>
#include <vector>

using namespace animation;

int main() {
    int failures = 0;
    auto check = [&](bool ok, const char* text) {
        if (!ok) { ++failures; std::cerr << "FAIL: " << text << '\n'; }
    };
    Sequence seq;
    check(validSettings(seq.state().settings), "default settings");
    check(!seq.setSettings({0, 24, 1}) && !seq.setSettings({120, 0, 1}) &&
          !seq.setSettings({120, 241, 1}) && !seq.setSettings({120, 24, 0}), "invalid settings");
    check(!seq.canUndo(), "invalid edits do not alter history");
    check(seq.setSettings({120, 24, 1}) && !seq.canUndo(), "unchanged settings do not add history");
    Sequence noOp;
    auto noOpId = noOp.addTrack("Ink");
    check(noOp.setExposure(noOpId, 0, 1, 0) && noOp.renameTrack(noOpId, "Ink") && noOp.undo() &&
          noOp.state().tracks.empty(), "unchanged edits do not consume undo slots");
    auto a = seq.addTrack("Ink");
    auto b = seq.addTrack("Color");
    check(a && b && a != b, "distinct tracks");
    check(seq.setExposure(a, 0, 4, 10) && seq.setExposure(b, 2, 3, 20), "separate exposures");
    check(seq.celAt(a, 2) == 10 && seq.celAt(b, 2) == 20 && seq.celAt(a, 4) == 0, "independent tracks and half-open spans");
    check(!seq.setExposure(a, 119, 2, 4) && !seq.setExposure(a, 0, std::numeric_limits<Frame>::max(), 4) &&
          !seq.setExposure(999, 0, 1, 4), "reject invalid ranges and IDs");
    check(!seq.setSettings({4, 24, 1}) && seq.state().settings.frameCount == 120, "do not silently trim occupied frames");
    check(seq.setExposure(a, 1, 2, 0) && seq.celAt(a, 1) == 0 && seq.celAt(a, 3) == 10, "blank edit");
    check(seq.undo() && seq.celAt(a, 1) == 10 && seq.celAt(b, 2) == 20, "undo timing without affecting other track");
    check(seq.redo() && seq.celAt(a, 1) == 0, "redo timing");
    check(seq.undo() && seq.renameTrack(a, "Lines") && !seq.canRedo(), "new edit clears redo");
    check(seq.removeTrack(a) && seq.celAt(a, 0) == 0 && seq.undo() && seq.celAt(a, 0) == 10, "undo track removal");
    check(seq.undo() && seq.state().tracks[0].name == "Ink", "undo rename");
    check(seq.addTrack("") == kInvalidTrack && !seq.renameTrack(b, ""), "invalid names");
    Sequence ids;
    auto first = ids.addTrack("A");
    check(ids.undo(), "undo added track");
    auto second = ids.addTrack("B");
    check(first != second && !ids.canRedo(), "never reuse IDs after undo");

    // Compare a series of multi-track exposure edits to a simple frame oracle.
    Sequence randomSeq;
    auto x = randomSeq.addTrack("X"), y = randomSeq.addTrack("Y");
    std::vector<CelId> oracleX(120, 0), oracleY(120, 0);
    std::mt19937 rng(12345);
    for (int i = 0; i < 1000; ++i) {
        bool which = (rng() & 1) != 0;
        int start = static_cast<int>(rng() % 120), len = 1 + static_cast<int>(rng() % (120 - start));
        CelId id = rng() % 8;
        check(randomSeq.setExposure(which ? x : y, start, len, id), "random edit accepted");
        auto& values = which ? oracleX : oracleY;
        std::fill(values.begin() + start, values.begin() + start + len, id);
        for (int f = 0; f < 120; ++f) {
            check(randomSeq.celAt(x, f) == oracleX[f] && randomSeq.celAt(y, f) == oracleY[f], "random multi-track oracle");
        }
    }
    Sequence bounded;
    auto tid = bounded.addTrack("bounded");
    for (int i = 0; i < 150; ++i) check(bounded.setExposure(tid, 0, 1, i + 1), "bounded history edit");
    int undos = 0; while (bounded.undo()) ++undos;
    check(undos == static_cast<int>(Sequence::kMaxHistory), "history bounded");

    PlaybackClock clock({120, 24, 1});
    check(!clock.start(120, 0, true) && !clock.start(0, -1, true), "reject invalid playback start");
    check(clock.start(0, 1'000'000'000LL, false), "start playback");
    check(clock.frameAt(999'000'000LL) == 0 && clock.frameAt(2'000'000'000LL) == 24, "monotonic anchor");
    check(clock.frameAt(100'000'000'000LL) == 119 && clock.pause(2'000'000'000LL) == 24 && !clock.playing(), "clamp and pause");
    check(clock.start(110, 0, true) && clock.frameAt(1'000'000'000LL) == 14, "loop wrap");
    PlaybackClock ntsc({100'000, 24'000, 1001});
    check(ntsc.start(0, 0, false) && ntsc.frameAt(1'001'000'000'000LL) == 24'000, "rational frame rate without drift");
    PlaybackClock huge({100, 120'000, 1000});
    check(huge.start(0, 0, true) && huge.frameAt(std::numeric_limits<std::int64_t>::max()) >= 0, "long elapsed overflow safe");
    if (failures) return 1;
    std::cout << "Animation sequence and playback clock tests passed\n";
}
