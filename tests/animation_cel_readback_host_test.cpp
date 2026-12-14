#include "animation/cel_workspace_session.h"
#include <cassert>
#include <filesystem>
#include <iostream>
#include <random>

using namespace animation;
namespace fs = std::filesystem;
static std::vector<std::uint8_t> raw(unsigned seed) {
    std::mt19937 random(seed); std::vector<std::uint8_t> pixels(TILE_BYTE_SIZE);
    for (auto& byte : pixels) byte = static_cast<std::uint8_t>(random());
    return pixels;
}
static std::vector<std::uint8_t> compress(const std::vector<std::uint8_t>& bytes) {
    std::vector<std::uint8_t> result(LZ4_compressBound(static_cast<int>(bytes.size())));
    const int n = LZ4_compress_default(reinterpret_cast<const char*>(bytes.data()), reinterpret_cast<char*>(result.data()),
        static_cast<int>(bytes.size()), static_cast<int>(result.size()));
    assert(n > 0); result.resize(static_cast<std::size_t>(n)); return result;
}
static bool matches(CelWorkspaceSession& session, unsigned x, const std::vector<std::uint8_t>& expected) {
    std::vector<std::uint8_t> bytes, decoded(TILE_BYTE_SIZE);
    return session.readTile(x, 0, bytes) && !bytes.empty() &&
        LZ4_decompress_safe(reinterpret_cast<const char*>(bytes.data()), reinterpret_cast<char*>(decoded.data()),
            static_cast<int>(bytes.size()), static_cast<int>(decoded.size())) == static_cast<int>(decoded.size()) && decoded == expected;
}
int main() {
    char tmp[] = "/tmp/kravation-readback-XXXXXX"; assert(mkdtemp(tmp)); fs::path root(tmp);
    ProjectIndex index; index.width = 512; index.height = 256; index.settings = {4, 24, 1};
    index.tracks = {{1, "Ink", {}}}; assert(commitCelProject(root, index) == CommitResult::Committed);
    auto a = raw(1), b = raw(2), c = raw(3), d = raw(4);
    auto editor = CelEditSession::open(root); assert(editor && editor->createCel(10));
    assert(editor->setTile(10, 0, 0, 1, compress(a)) && editor->setTile(10, 1, 0, 2, compress(b)));
    assert(editor->duplicateCel(10, 20) && editor->setExposure(1, 0, 3, 10) && editor->setExposure(1, 1, 1, 20));
    assert(editor->commit() == EditCommitResult::Committed); editor.reset();
    auto work = CelWorkspaceSession::open(root, 1, 0); assert(work);
    CelReadbackToken token; assert(work->captureReadbackToken(token) && token.cel == 10);
    auto tile0 = CelRawTileUpdate{0, 0, 3, c.data(), c.size()};
    auto tile1 = CelRawTileUpdate{1, 0, 4, d.data(), d.size()};
    auto bad = tile1; bad.data = nullptr;
    assert(!work->stageReadback(token, {tile0, bad}) && !work->dirty());
    assert(matches(*work, 0, a) && matches(*work, 1, b));
    bad = tile1; bad.x = 0;
    assert(!work->stageReadback(token, {tile0, bad}) && matches(*work, 0, a));
    bad = tile1; bad.blob = 3; // conflicting same ID, different bytes
    assert(!work->stageReadback(token, {tile0, bad}) && matches(*work, 0, a));
    bad = tile1; bad.x = 2;
    assert(!work->stageReadback(token, {tile0, bad}) && matches(*work, 0, a));
    std::vector<CelRawTileUpdate> excessive(65, tile0);
    assert(!work->stageReadback(token, excessive));
    assert(work->stageReadback(token, {tile0, tile1}) && work->dirty());
    assert(matches(*work, 0, c) && matches(*work, 1, d));
    assert(!work->stageReadback(token, {tile0})); // stale revision
    assert(work->captureReadbackToken(token));
    bad = {1, 0, 0, d.data(), d.size()};
    assert(!work->stageReadback(token, {{0, 0, 5, a.data(), a.size()}, bad}));
    assert(matches(*work, 0, c) && matches(*work, 1, d));
    // Explicit sparse deletion is included in the same atomic update.
    assert(work->stageReadback(token, {{0, 0, 5, a.data(), a.size()}, {1, 0, 0, nullptr, 0}}));
    std::vector<std::uint8_t> bytes;
    assert(matches(*work, 0, a) && work->readTile(1, 0, bytes) && bytes.empty());
    CelReadbackToken previous; assert(work->captureReadbackToken(previous));
    // Simulate an ID collision after staging; switch must retain unsaved work.
    assert(putCelBlob(root, 5, compress(b)));
    assert(work->switchTo(1, 1) == SwitchResult::SaveFailed && work->frame() == 0 && work->dirty());
    assert(matches(*work, 0, a));
    assert(work->stageReadback(previous, {{0, 0, 6, a.data(), a.size()}}));
    assert(work->switchTo(1, 1) == SwitchResult::Switched && !work->dirty());
    assert(matches(*work, 0, a) && matches(*work, 1, b)); // independent duplicate unchanged
    assert(!work->stageReadback(previous, {tile0}));
    auto another = CelWorkspaceSession::open(root, 1, 1); assert(another);
    CelReadbackToken otherToken; assert(another->captureReadbackToken(otherToken));
    assert(!work->stageReadback(otherToken, {tile0})); // token from another session
    another.reset();
    assert(work->switchTo(1, 2) == SwitchResult::Switched);
    assert(matches(*work, 0, a) && work->readTile(1, 0, bytes) && bytes.empty()); // hold shares cel 10
    assert(!work->stageReadback(previous, {tile0})); // even after returning to same cel
    work.reset();
    auto reopened = CelWorkspaceSession::open(root, 1, 0); assert(reopened);
    assert(matches(*reopened, 0, a) && reopened->readTile(1, 0, bytes) && bytes.empty());
    fs::remove_all(root);
    std::cout << "animation cel readback staging tests passed\n";
}
