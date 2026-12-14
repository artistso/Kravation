#include "animation/cel_workspace_session.h"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <unordered_map>

using namespace animation;
namespace fs = std::filesystem;

// A simulated renderer with a private pending tile map. No Vulkan commands.
struct FakeRenderer final : CelTileUploadSink {
    CelUploadInfo visibleInfo{}, pendingInfo{};
    std::unordered_map<std::uint64_t, std::vector<std::uint8_t>> visible, pending;
    bool failBegin = false, failPublish = false, inTransaction = false;
    int failStageAt = -1, stageCalls = 0, aborts = 0, publishes = 0;
    static std::uint64_t key(std::uint32_t x, std::uint32_t y) { return (std::uint64_t(x) << 32) | y; }
    bool begin(const CelUploadInfo& info) noexcept override {
        inTransaction = true; pending.clear(); pendingInfo = info; stageCalls = 0;
        return !failBegin;
    }
    bool stage(std::uint32_t x, std::uint32_t y, const std::uint8_t* data, std::size_t size) noexcept override {
        assert(inTransaction && data && size == TILE_BYTE_SIZE);
        if (stageCalls++ == failStageAt) return false;
        pending[key(x, y)] = std::vector<std::uint8_t>(data, data + size);
        return true;
    }
    bool publish() noexcept override {
        assert(inTransaction);
        if (failPublish) return false;
        visibleInfo = pendingInfo; visible = std::move(pending); inTransaction = false; ++publishes;
        return true;
    }
    void abort() noexcept override { pending.clear(); inTransaction = false; ++aborts; }
};

static std::vector<std::uint8_t> rawTile(std::uint16_t channel) {
    // RGBA half-floats: premultiplied primary, alpha=1, constant across tile.
    std::vector<std::uint8_t> raw(TILE_BYTE_SIZE);
    for (std::size_t i = 0; i < raw.size(); i += 8) {
        raw[i] = static_cast<std::uint8_t>(channel); raw[i + 1] = static_cast<std::uint8_t>(channel >> 8);
        raw[i + 6] = 0x00; raw[i + 7] = 0x3c;
    }
    return raw;
}
static std::vector<std::uint8_t> compress(const std::vector<std::uint8_t>& raw) {
    std::vector<std::uint8_t> encoded(LZ4_compressBound(static_cast<int>(raw.size())));
    int n = LZ4_compress_default(reinterpret_cast<const char*>(raw.data()), reinterpret_cast<char*>(encoded.data()),
                                  static_cast<int>(raw.size()), static_cast<int>(encoded.size()));
    assert(n > 0); encoded.resize(static_cast<std::size_t>(n)); return encoded;
}

int main() {
    char temp[] = "/tmp/kravation-cel-upload-XXXXXX";
    assert(mkdtemp(temp)); fs::path root(temp);
    ProjectIndex index; index.width = 2048; index.height = 2304; index.settings = {10, 24, 1};
    index.tracks = {{1, "Ink", {}}};
    assert(commitCelProject(root, index) == CommitResult::Committed);
    auto red = rawTile(0x3c00), dark = rawTile(0x3800);
    auto redZ = compress(red), darkZ = compress(dark);
    auto setup = CelEditSession::open(root);
    assert(setup && setup->createCel(10) && setup->createCel(11) && setup->createCel(12));
    assert(setup->setTile(10, 0, 0, 1, redZ));
    assert(setup->setTile(11, 2, 3, 2, darkZ));
    assert(setup->setTile(11, 7, 8, 1, redZ));
    assert(setup->setExposure(1, 0, 1, 10) && setup->setExposure(1, 1, 1, 11));
    assert(setup->setExposure(1, 2, 1, 12)); // exposed empty cel
    assert(setup->commit() == EditCommitResult::Committed);
    setup.reset();
    auto work = CelWorkspaceSession::open(root, 1, 0);
    assert(work); FakeRenderer renderer;
    assert(work->switchWithPreparedTiles(1, 0, renderer) == SwitchResult::Switched);
    assert(renderer.visibleInfo.cel == 10 && renderer.visibleInfo.tileCount == 1);
    assert(renderer.visibleInfo.width == 2048 && renderer.visibleInfo.height == 2304);
    assert(renderer.visible.at(FakeRenderer::key(0, 0)) == red);
    // Begin or partial staging failure must leave the visible state unchanged.
    renderer.failBegin = true;
    assert(work->switchWithPreparedTiles(1, 1, renderer) == SwitchResult::RendererFailed);
    assert(renderer.aborts == 1 && !renderer.inTransaction && work->frame() == 0 && renderer.visibleInfo.cel == 10);
    renderer.failBegin = false; renderer.failStageAt = 1;
    assert(work->switchWithPreparedTiles(1, 1, renderer) == SwitchResult::RendererFailed);
    assert(renderer.aborts == 2 && renderer.visible.at(FakeRenderer::key(0, 0)) == red && work->frame() == 0);
    renderer.failStageAt = -1;
    // A failed prior-cel save aborts even though destination has staged fully.
    assert(work->setTile(0, 0, 3, darkZ));
    assert(putCelBlob(root, 3, redZ));
    assert(work->switchWithPreparedTiles(1, 1, renderer) == SwitchResult::SaveFailed);
    assert(renderer.aborts == 3 && renderer.visibleInfo.cel == 10 && work->frame() == 0 && work->dirty());
    std::vector<std::uint8_t> compressed;
    assert(work->readTile(0, 0, compressed) && compressed == darkZ);
    assert(work->setTile(0, 0, 4, darkZ));
    // Publication failure may happen after a successful save: keep old target
    // and pixels, but report the source as saved rather than falsely dirty.
    renderer.failPublish = true;
    assert(work->switchWithPreparedTiles(1, 1, renderer) == SwitchResult::RendererFailed);
    assert(renderer.aborts == 4 && work->frame() == 0 && !work->dirty() && renderer.visibleInfo.cel == 10);
    auto verify = CelEditSession::open(root);
    assert(verify && verify->readTile(10, 0, 0, compressed) && compressed == darkZ);
    verify.reset();
    renderer.failPublish = false;
    assert(work->switchWithPreparedTiles(1, 1, renderer) == SwitchResult::Switched);
    assert(work->frame() == 1 && renderer.visibleInfo.cel == 11 && renderer.visible.size() == 2);
    assert(renderer.visible.at(FakeRenderer::key(2, 3)) == dark);
    assert(renderer.visible.at(FakeRenderer::key(7, 8)) == red);
    assert(work->switchWithPreparedTiles(1, 2, renderer) == SwitchResult::Switched);
    assert(renderer.visibleInfo.cel == 12 && renderer.visible.empty());
    assert(work->switchWithPreparedTiles(1, 3, renderer) == SwitchResult::Switched);
    assert(renderer.visibleInfo.cel == kBlankCel && renderer.visible.empty());
    assert(work->switchWithPreparedTiles(2, 0, renderer) == SwitchResult::InvalidTarget);
    assert(work->switchWithPreparedTiles(1, 10, renderer) == SwitchResult::InvalidTarget);
    assert(work->frame() == 3 && renderer.visibleInfo.cel == kBlankCel);
    // Corrupt a destination after opening: abort with no partial presentation.
    { std::ofstream f(root / "animation/blobs/1.lz4", std::ios::binary | std::ios::trunc); f << "bad"; }
    int aborts = renderer.aborts;
    assert(work->switchWithPreparedTiles(1, 1, renderer) == SwitchResult::InvalidTarget);
    assert(renderer.stageCalls == 1 && renderer.aborts == aborts + 1 && work->frame() == 3 && renderer.visible.empty());
    fs::remove(root / "animation/blobs/1.lz4"); assert(putCelBlob(root, 1, redZ));
    // Refresh of current frame can render staged pixels without saving them.
    assert(work->makeCel(15, false) && work->setTile(0, 0, 5, darkZ));
    assert(work->switchWithPreparedTiles(1, 3, renderer) == SwitchResult::Switched);
    assert(work->dirty() && renderer.visibleInfo.cel == 15 && renderer.visible.at(FakeRenderer::key(0, 0)) == dark);
    auto other = CelEditSession::open(root);
    assert(other && other->createCel(16) && other->commit() == EditCommitResult::Committed);
    aborts = renderer.aborts;
    assert(work->switchWithPreparedTiles(1, 1, renderer) == SwitchResult::Conflict);
    assert(renderer.aborts == aborts + 1 && work->dirty() && work->frame() == 3 && renderer.visibleInfo.cel == 15);
    work.reset(); other.reset();
    // Limit rejects before begin, not after presenting an incomplete cel.
    auto many = CelEditSession::open(root); assert(many && many->createCel(13) && many->createCel(14));
    for (unsigned i = 0; i < 65; ++i) {
        assert(many->setTile(13, i % 8, i / 8, 1, redZ));
        if (i < 64) assert(many->setTile(14, i % 8, i / 8, 1, redZ));
    }
    assert(many->setExposure(1, 4, 1, 13) && many->setExposure(1, 5, 1, 14));
    assert(many->commit() == EditCommitResult::Committed); many.reset();
    work = CelWorkspaceSession::open(root, 1, 3); assert(work);
    aborts = renderer.aborts; int publishes = renderer.publishes;
    assert(work->switchWithPreparedTiles(1, 4, renderer) == SwitchResult::TooManyTiles);
    assert(renderer.aborts == aborts && renderer.publishes == publishes && work->frame() == 3);
    assert(work->switchWithPreparedTiles(1, 5, renderer) == SwitchResult::Switched);
    assert(renderer.visibleInfo.tileCount == 64 && renderer.visible.size() == 64);
    assert(renderer.visible.at(FakeRenderer::key(7, 7)) == red);
    fs::remove_all(root);
    std::cout << "animation cel upload contract tests passed\n";
}
