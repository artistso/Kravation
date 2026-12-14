#include "animation/cel_edit_session.h"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>

using namespace animation;
namespace fs = std::filesystem;

static std::vector<std::uint8_t> makeTile(unsigned seed) {
    std::mt19937 rng(seed);
    std::vector<char> raw(TILE_BYTE_SIZE);
    for (auto& c : raw) c = static_cast<char>(rng());
    std::vector<std::uint8_t> compressed(LZ4_compressBound(static_cast<int>(raw.size())));
    const int n = LZ4_compress_default(raw.data(), reinterpret_cast<char*>(compressed.data()),
        static_cast<int>(raw.size()), static_cast<int>(compressed.size()));
    assert(n > 0); compressed.resize(static_cast<std::size_t>(n));
    return compressed;
}

int main() {
    char tmp[] = "/tmp/kravation-cel-edit-XXXXXX";
    assert(mkdtemp(tmp));
    fs::path root(tmp);
    assert(!CelEditSession::open(root));
    auto a = makeTile(1), b = makeTile(2), c = makeTile(3);
    ProjectIndex p;
    p.width = 512; p.height = 256; p.settings = {120, 24, 1};
    p.tracks = {{1, "Drawing", {}}, {2, "Color", {}}};
    assert(commitCelProject(root, p) == CommitResult::Committed);
    auto edit = CelEditSession::open(root);
    assert(edit && edit->usable());
    assert(!edit->createExposedCel(999, 0, 77));
    assert(!edit->createExposedCel(1, 120, 77));
    assert(!edit->createExposedCel(1, 0, 77, 999));
    assert(edit->index().cels.empty() && edit->index().tracks[0].exposures.empty());
    assert(edit->createCel(10) && !edit->createCel(10) && !edit->createCel(0));
    assert(!edit->setTile(10, 2, 0, 1, a) && !edit->setTile(10, 0, 0, 0, a));
    assert(!edit->setTile(10, 0, 0, 1, {1, 2, 3}));
    assert(edit->setTile(10, 0, 0, 1, a));
    assert(!edit->setTile(10, 1, 0, 1, b));
    assert(edit->setExposure(1, 2, 8, 10));
    assert(!edit->setExposure(1, 0, 1, 999) && !edit->setExposure(999, 0, 1, 10));
    assert(!edit->setExposure(1, 119, 2, 10));
    ResolvedCel result{999, {}};
    assert(!edit->resolve(999, 0, result) && result.id == 999);
    assert(edit->resolve(1, 1, result) && result.id == 0);
    assert(edit->resolve(1, 2, result) && result.id == 10 && result.tiles.size() == 1);
    assert(edit->resolve(1, 9, result) && result.id == 10);
    assert(edit->resolve(1, 10, result) && result.id == 0);
    std::vector<std::uint8_t> data;
    assert(edit->readTile(10, 0, 0, data) && data == a);
    assert(edit->readTile(10, 1, 0, data) && data.empty());
    assert(edit->commit() == EditCommitResult::Committed);
    auto reopened = CelEditSession::open(root);
    assert(reopened && reopened->resolve(1, 4, result) && result.id == 10);
    assert(reopened->readTile(10, 0, 0, data) && data == a);
    // Duplicate an exposure and change its tile: held frames and another track
    // retain the original immutable blob, with no layer-per-frame model.
    assert(reopened->duplicateCel(10, 20));
    assert(!reopened->duplicateCel(10, 20) && !reopened->duplicateCel(999, 30));
    assert(reopened->setTile(20, 0, 0, 2, b));
    assert(reopened->setExposure(1, 5, 1, 20));
    assert(reopened->setExposure(2, 0, 2, 10));
    assert(reopened->readTile(10, 0, 0, data) && data == a);
    assert(reopened->readTile(20, 0, 0, data) && data == b);
    assert(reopened->commit() == EditCommitResult::Committed);
    auto again = CelEditSession::open(root);
    assert(again && again->resolve(1, 4, result) && result.id == 10);
    assert(again->resolve(1, 5, result) && result.id == 20);
    assert(again->resolve(1, 6, result) && result.id == 10);
    assert(again->resolve(2, 0, result) && result.id == 10);
    assert(again->readTile(20, 0, 0, data) && data == b);
    // Reusing a committed blob with different content must fail before it can
    // affect another cel, even if the blob is no longer referenced.
    assert(!again->setTile(20, 1, 0, 1, c));
    assert(again->eraseTile(20, 0, 0));
    assert(again->setExposure(1, 5, 1, 0));
    assert(again->commit() == EditCommitResult::Committed);
    assert(fs::exists(root / "animation/blobs/2.lz4")); // no GC
    assert(!again->setTile(20, 0, 0, 2, c));
    assert(again->setTile(20, 0, 0, 2, b)); // identical retry/reuse
    // Stale sessions cannot overwrite a published edit.
    assert(edit->createCel(99));
    assert(edit->commit() == EditCommitResult::Conflict);
    auto fresh = CelEditSession::open(root);
    assert(fresh && fresh->index().cels.size() == 2);
    // Create a conflicting recovery file after staging to emulate a race or
    // interrupted earlier write. Failure retains edit and does not publish.
    assert(fresh->setTile(20, 1, 0, 4, c));
    assert(putCelBlob(root, 4, a));
    assert(fresh->commit() == EditCommitResult::NotCommitted);
    auto unchanged = CelEditSession::open(root);
    assert(unchanged && unchanged->readTile(20, 1, 0, data) && data.empty());
    assert(fresh->readTile(20, 1, 0, data) && data == c);
    // Undo the collision using a new ID, keeping the recovery blob intact.
    assert(fresh->setTile(20, 1, 0, 5, c));
    assert(fresh->commit() == EditCommitResult::Committed);
    assert(fs::exists(root / "animation/blobs/4.lz4"));
    // Detect corruption during reads without changing the output.
    auto latest = CelEditSession::open(root);
    assert(latest);
    { std::ofstream f(root / "animation/blobs/5.lz4", std::ios::binary | std::ios::trunc); f << "bad"; }
    data = {42};
    assert(!latest->readTile(20, 1, 0, data) && data == std::vector<std::uint8_t>{42});
    assert(!CelEditSession::open(root));
    assert(latest->commit() == EditCommitResult::NotCommitted);
    fs::remove_all(root);

    // Sparse independent cels are not limited by the painting layer cap. This
    // exercises metadata and persistence only, not renderer memory or speed.
    char manyTmp[] = "/tmp/kravation-many-cels-XXXXXX";
    assert(mkdtemp(manyTmp));
    fs::path manyRoot(manyTmp);
    ProjectIndex many; many.width = 256; many.height = 256;
    many.settings = {120, 24, 1}; many.tracks = {{1, "Ink", {}}};
    assert(commitCelProject(manyRoot, many) == CommitResult::Committed);
    auto manyEdit = CelEditSession::open(manyRoot);
    assert(manyEdit);
    for (CelId id = 1; id <= 40; ++id) {
        assert(manyEdit->createCel(id));
        assert(manyEdit->setExposure(1, static_cast<Frame>(id - 1), 1, id));
    }
    std::vector<CelId> oracle(120, 0);
    for (int f = 0; f < 40; ++f) oracle[f] = static_cast<CelId>(f + 1);
    std::mt19937 rng(92);
    for (int i = 0; i < 300; ++i) {
        const int start = static_cast<int>(rng() % oracle.size());
        const int length = 1 + static_cast<int>(rng() % (oracle.size() - start));
        const CelId cel = rng() % 41;
        assert(manyEdit->setExposure(1, start, length, cel));
        std::fill(oracle.begin() + start, oracle.begin() + start + length, cel);
    }
    assert(manyEdit->commit() == EditCommitResult::Committed);
    auto manyReopened = CelEditSession::open(manyRoot);
    assert(manyReopened && manyReopened->index().cels.size() == 40);
    for (int f = 0; f < 120; ++f)
        assert(manyReopened->resolve(1, f, result) && result.id == oracle[f]);
    fs::remove_all(manyRoot);
    std::cout << "animation cel edit tests passed\n";
}
