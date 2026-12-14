#include "animation/cel_gpu_workspace.h"
#include <cassert>
#include <filesystem>
#include <iostream>
#include <random>

using namespace animation;
namespace fs = std::filesystem;
struct Sink : CelTileUploadSink {
    unsigned calls = 0;
    bool begin(const CelUploadInfo&) noexcept override { ++calls; return true; }
    bool stage(std::uint32_t, std::uint32_t, const std::uint8_t*, std::size_t) noexcept override { ++calls; return true; }
    bool publish() noexcept override { ++calls; return true; }
    void abort() noexcept override { ++calls; }
};
static std::vector<std::uint8_t> pixels(unsigned seed) {
    std::vector<std::uint8_t> out(TILE_BYTE_SIZE); std::mt19937 random(seed);
    for (auto& byte : out) byte = static_cast<std::uint8_t>(random());
    return out;
}
static std::vector<std::uint8_t> encode(const std::vector<std::uint8_t>& raw) {
    std::vector<std::uint8_t> bytes(LZ4_compressBound(static_cast<int>(raw.size())));
    auto n = LZ4_compress_default(reinterpret_cast<const char*>(raw.data()), reinterpret_cast<char*>(bytes.data()),
                                  static_cast<int>(raw.size()), static_cast<int>(bytes.size()));
    assert(n > 0); bytes.resize(n); return bytes;
}
static bool diskEquals(const fs::path& root, unsigned x, const std::vector<std::uint8_t>& expected) {
    auto w = CelWorkspaceSession::open(root, 1, 0); std::vector<std::uint8_t> encoded, decoded(TILE_BYTE_SIZE);
    return w && w->readTile(x, 0, encoded) && !encoded.empty() &&
        LZ4_decompress_safe(reinterpret_cast<const char*>(encoded.data()), reinterpret_cast<char*>(decoded.data()),
            static_cast<int>(encoded.size()), static_cast<int>(decoded.size())) == static_cast<int>(decoded.size()) && decoded == expected;
}
int main() {
    char temp[] = "/tmp/kravation-gpu-gate-XXXXXX"; assert(mkdtemp(temp)); fs::path root(temp);
    ProjectIndex index; index.width = 512; index.height = 256; index.settings = {3, 24, 1};
    index.tracks = {{1, "Ink", {}}}; assert(commitCelProject(root, index) == CommitResult::Committed);
    auto editor = CelEditSession::open(root); assert(editor && editor->createCel(10));
    assert(editor->setExposure(1, 0, 1, 10) && editor->commit() == EditCommitResult::Committed); editor.reset();
    auto work = CelGpuWorkspace::open(root, 1, 0); assert(work);
    auto a = pixels(1), b = pixels(2), c = pixels(3);
    CelDirtyCoord p[]{{0, 0}, {1, 0}}, invalid[]{{0, 0}, {2, 0}};
    CelGpuWorkspace::Snapshot snap; CelGpuWorkspace::WriteTicket ticket, otherTicket; Sink sink;
    assert(!work->registerGpuWrite(nullptr, 1, ticket) && !work->registerGpuWrite(invalid, 2, ticket) && !work->gpuDirty());
    assert(work->registerGpuWrite(p, 2, ticket) && work->gpuDirty() && work->writePending());
    assert(!work->registerGpuWrite(p, 1, ticket) && !work->beginReadback(snap));
    assert(work->save() == GpuSaveResult::WritePending);
    assert(work->switchWithPreparedTiles(1, 1, sink) == SwitchResult::GpuDirty && sink.calls == 0);
    auto stale = ticket; stale.id++;
    assert(!work->finishGpuWrite(stale, true));
    assert(work->finishGpuWrite(ticket, true) && !work->finishGpuWrite(ticket, true));
    assert(work->save() == GpuSaveResult::GpuDirty && work->beginReadback(snap));
    assert(snap.count == 2 && snap.coords[0] == p[0] && snap.coords[1] == p[1]);
    assert(work->save() == GpuSaveResult::ReadbackPending && !work->registerGpuWrite(p, 1, ticket));
    assert(!work->makeCel(11, false));
    CelGpuWorkspace::Snapshot otherSnap; assert(!work->beginReadback(otherSnap));
    auto other = CelGpuWorkspace::open(root, 1, 0); assert(other);
    assert(other->registerGpuWrite(p, 2, otherTicket) && other->finishGpuWrite(otherTicket, true) && other->beginReadback(otherSnap));
    assert(!work->cancelReadback(otherSnap)); // different workspace, same sequence and coordinates
    auto wrong = snap; wrong.coords[0] = {1, 0};
    assert(!work->completeReadback(wrong, {}) && !work->cancelReadback(wrong));
    assert(!work->completeReadback(snap, {{1, 0, 100, b.data(), b.size()}, {0, 0, 101, a.data(), a.size()}}));
    assert(!work->completeReadback(snap, {{0, 0, 100, a.data(), a.size()}, {1, 0, 101, nullptr, 0}}));
    assert(work->gpuDirty() && work->readbackPending());
    assert(work->cancelReadback(snap) && !work->cancelReadback(snap));
    assert(work->beginReadback(snap));
    assert(work->completeReadback(snap, {{0, 0, 100, a.data(), a.size()}, {1, 0, 101, b.data(), b.size()}}));
    assert(!work->gpuDirty() && !work->readbackPending() && work->workspaceDirty());
    assert(putCelBlob(root, 100, encode(c))); // force a post-stage collision
    assert(work->save() == GpuSaveResult::NotCommitted && work->workspaceDirty());
    assert(work->registerGpuWrite(p, 1, ticket) && work->finishGpuWrite(ticket, true));
    assert(work->beginReadback(snap));
    assert(work->completeReadback(snap, {{0, 0, 102, a.data(), a.size()}}));
    assert(work->save() == GpuSaveResult::Committed && !work->workspaceDirty());
    assert(diskEquals(root, 0, a) && diskEquals(root, 1, b));
    assert(work->registerGpuWrite(p + 1, 1, ticket) && work->finishGpuWrite(ticket, true));
    assert(work->beginReadback(snap));
    assert(work->completeReadback(snap, {{1, 0, 0, nullptr, 0}})); // sparse erase
    assert(work->switchWithPreparedTiles(1, 1, sink) == SwitchResult::Switched && work->frame() == 1);
    auto reopen = CelWorkspaceSession::open(root, 1, 0); std::vector<std::uint8_t> bytes;
    assert(reopen && reopen->readTile(1, 0, bytes) && bytes.empty() && diskEquals(root, 0, a));
    assert(!work->registerGpuWrite(p, 1, ticket)); // blank frame cannot accept writes
    // An uncertain GPU submission permanently freezes this owner without dropping dirty work.
    assert(other->cancelReadback(otherSnap));
    assert(other->registerGpuWrite(p, 1, otherTicket) && other->finishGpuWrite(otherTicket, false));
    assert(other->gpuUncertain() && other->gpuDirty() && other->save() == GpuSaveResult::GpuUncertain);
    assert(!other->registerGpuWrite(p, 1, otherTicket) && !other->beginReadback(otherSnap));
    assert(other->switchWithPreparedTiles(1, 1, sink) == SwitchResult::GpuDirty);
    other.reset(); work.reset(); reopen.reset(); fs::remove_all(root);
    // A large canvas still refuses writes beyond the bounded dirty set, without
    // changing the already-tracked coordinates. The renderer must not submit
    // a GPU operation after registration has failed.
    char largeTemp[] = "/tmp/kravation-gpu-gate-large-XXXXXX"; assert(mkdtemp(largeTemp));
    fs::path largeRoot(largeTemp);
    index.width = 2304; index.height = 2048;
    assert(commitCelProject(largeRoot, index) == CommitResult::Committed);
    editor = CelEditSession::open(largeRoot);
    assert(editor && editor->createCel(10) && editor->setExposure(1, 0, 1, 10));
    assert(editor->commit() == EditCommitResult::Committed); editor.reset();
    auto large = CelGpuWorkspace::open(largeRoot, 1, 0); assert(large);
    std::array<CelDirtyCoord, 64> many{};
    for (std::size_t i = 0; i < many.size(); ++i) many[i] = {static_cast<unsigned>(i % 9), static_cast<unsigned>(i / 9)};
    assert(large->registerGpuWrite(many.data(), many.size(), ticket) && large->finishGpuWrite(ticket, true));
    CelDirtyCoord extra{1, 7}; assert(!large->registerGpuWrite(&extra, 1, ticket));
    assert(large->beginReadback(snap) && snap.count == 64);
    for (std::size_t i = 0; i < many.size(); ++i) assert(snap.coords[i] == many[i]);
    large->markGpuUncertain(); // e.g. device loss while awaiting readback
    assert(!large->completeReadback(snap, {}) && large->save() == GpuSaveResult::GpuUncertain);
    assert(large->cancelReadback(snap) && large->gpuDirty());
    assert(!large->beginReadback(snap) && !large->registerGpuWrite(many.data(), 1, ticket));
    large.reset(); fs::remove_all(largeRoot);
    std::cout << "animation GPU cel workspace gate tests passed\n";
}
