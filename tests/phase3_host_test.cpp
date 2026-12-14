#include "layers/slab_allocator.h"
#include "layers/flipbook_preview.h"
#include "layers/flipbook_sequence_guard.h"
#include "layers/tile_types.h"
#include "layers/undo_manager.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

namespace {

int gFailures = 0;

void expect(bool cond, const char* message) {
    if (!cond) {
        std::cerr << "FAIL: " << message << "\n";
        ++gFailures;
    }
}

void expectNear(float actual, float expected, float eps, const char* message) {
    if (std::fabs(actual - expected) > eps) {
        std::cerr << "FAIL: " << message << " actual=" << actual << " expected=" << expected << "\n";
        ++gFailures;
    }
}

void writeAlpha(std::vector<uint8_t>& tile, size_t pixel, uint16_t half) {
    std::memcpy(tile.data() + pixel * 8u + 6u, &half, sizeof(half));
}

void testFlipbookIsolation() {
    expect(flipbookLayerVisible(0, 2, true), "normal composition respects visible layers");
    expect(!flipbookLayerVisible(0, 2, false), "normal composition respects hidden layers");
    expect(flipbookLayerVisible(7, 7, false), "preview shows selected hidden frame");
    expect(!flipbookLayerVisible(7, 8, true), "preview isolates other visible layers");
    expect(flipbookOnionPreviousIndex(0, true) == -1 && flipbookOnionPreviousIndex(-1, true) == -1,
        "first or missing frame has no previous onion");
    expect(flipbookOnionPreviousIndex(2, true) == 1 && flipbookOnionPreviousIndex(2, false) == -1,
        "onion uses the immediately preceding bottom-to-top frame only when enabled");
    expect(flipbookLayerVisible(7, 6, false, 6), "previous hidden frame is shown transiently");
    expect(!flipbookLayerVisible(7, 8, true, 6), "unrelated visible frame stays isolated");
    expect(!flipbookLayerVisible(0, 6, false, 6), "onion never changes normal layer visibility");
    expectNear(flipbookLayerOpacity(7, 6, .8f, 6), .2f, 1e-6f, "ghost is one quarter of layer opacity");
    expectNear(flipbookLayerOpacity(7, 7, .8f, 6), .8f, 1e-6f, "selected artwork retains its opacity");
    expectNear(flipbookLayerOpacity(0, 6, .8f, 6), .8f, 1e-6f, "normal composition never applies ghost opacity");

    std::vector<StackLayerInfo> stack(3);
    const uint32_t ids[] = {6, 7, 8};
    for (size_t i = 0; i < stack.size(); ++i) {
        stack[i].visible = flipbookLayerVisible(7, ids[i], false, 6);
        stack[i].opacity = flipbookLayerOpacity(7, ids[i], 1.f, 6);
        stack[i].hasTile = true;
    }
    const auto selected = selectLayersForTile(stack);
    expect(selected.size() == 2 && selected[0] == 0 && selected[1] == 1,
        "onion stacks below current frame and excludes others");
    const auto result = compositePixel({0.f, 0.f, 0.f, 0.f}, {
        {{1.f, 0.f, 0.f, 1.f}, BlendMode::Normal, stack[0].opacity},
        {{0.f, .5f, 0.f, .5f}, BlendMode::Normal, stack[1].opacity},
    });
    expectNear(result.r, .125f, 1e-6f, "current frame covers ghost using premultiplied alpha");
    expectNear(result.g, .5f, 1e-6f, "current color is not faded");
    expectNear(result.a, .625f, 1e-6f, "onion composition preserves premultiplied alpha");
    const std::vector<uint32_t> frames{5, 7, 12};
    expect(flipbookSequenceMatches(frames, {5, 7, 12}, 7, 42, 42), "matching ordered snapshot is valid");
    expect(!flipbookSequenceMatches(frames, {7, 5, 12}, 7, 42, 42), "reordered sequence is rejected");
    expect(!flipbookSequenceMatches(frames, {5, 7}, 7, 42, 42), "frame deletion invalidates sequence");
    expect(!flipbookSequenceMatches(frames, frames, 7, 43, 42), "document mutation invalidates sequence");
    expect(!flipbookSequenceMatches(frames, frames, 0, 42, 42), "closed preview invalidates sequence");
    expect(!flipbookSequenceMatches(frames, frames, 9, 42, 42), "unknown active frame invalidates sequence");
    expect(!flipbookSequenceMatches({}, {}, 7, 42, 42), "empty sequence is invalid");
}

void testTileAabbAndFrustum() {
    StampAabbInput stamps[2] = {{100.f, 100.f, 10.f}, {300.f, 100.f, 30.f}};
    PixelAabb aabb = paddedStampAabb(stamps, 2);
    expect(aabb.valid, "stamp aabb is valid");
    expectNear(aabb.minX, 70.f, 1e-3f, "aabb padded by max radius on the left");
    expectNear(aabb.maxX, 330.f, 1e-3f, "aabb padded by max radius on the right");

    TileRange tiles = tileRangeForAabb(aabb.minX, aabb.minY, aabb.maxX, aabb.maxY, 4096, 4096);
    expect(!tiles.empty(), "stroke hits the canvas");
    expect(tiles.minTx == 0 && tiles.maxTx == 1, "padded stroke covers tiles 0 and 1");
    expect(tiles.minTy == 0 && tiles.maxTy == 0, "horizontal stroke stays on tile row 0");

    TileRange culled = intersectTileRanges(tiles, 5, 5, 6, 6);
    expect(culled.empty(), "frustum far from the stroke culls every tile");
    TileRange visible = intersectTileRanges(tiles, 0, 0, 0, 0);
    expect(!visible.empty() && visible.maxTx == 0 && visible.minTx == 0, "frustum keeps only the overlapping tile");
    expect(!tileInRange({1, 0}, visible), "tile x=1 is outside the culled frustum");
    expect(tileInRange({0, 0}, visible), "tile 0,0 survives the frustum");

    TileRange negative = tileRangeForAabb(-40.f, -10.f, 10.f, 20.f, 2048, 2048);
    expect(negative.minTx == 0 && negative.minTy == 0, "negative canvas pixels clamp to tile 0");
    TileRange missed = tileRangeForAabb(5000.f, 10.f, 5200.f, 40.f, 1024, 1024);
    expect(missed.empty(), "an aabb past the canvas allocates no tiles");
    expect(tileRangeForAabb(0.f, 0.f, -1.f, 10.f, 256, 256).empty(), "inverted aabb is empty");
}

void testLz4RoundTripAndUndoBranch() {
    std::vector<uint8_t> raw(TILE_BYTE_SIZE);
    for (size_t i = 0; i < raw.size(); ++i) {
        raw[i] = static_cast<uint8_t>((i * 17u) & 0xffu);
    }
    std::vector<char> compressed = UndoRedoManager::compressTileRaw(raw.data());
    expect(!compressed.empty(), "LZ4 compresses a patterned tile");
    expect(compressed.size() < TILE_BYTE_SIZE / 2, "painterly tile compresses well below raw size");
    std::vector<uint8_t> restored(TILE_BYTE_SIZE, 0);
    expect(UndoRedoManager::decompressTileRaw(compressed, restored.data()), "LZ4 decompresses the tile");
    expect(restored == raw, "decompressed RGBA16F matches the source");

    std::vector<char> garbage(8, '\x1');
    expect(!UndoRedoManager::decompressTileRaw(garbage, restored.data()), "corrupt LZ4 blob is rejected");

    auto make = [](uint32_t id, char fill) {
        StrokeUndoCommand cmd;
        cmd.targetLayerId = id;
        cmd.ready = true;
        CompressedTileDelta delta;
        delta.coord = {1, 2};
        delta.existedBefore = true;
        delta.existsAfter = true;
        delta.beforeLz4.assign(128, fill);
        delta.afterLz4.assign(96, static_cast<char>(fill + 1));
        cmd.tileDeltas.push_back(std::move(delta));
        return cmd;
    };

    UndoRedoManager mgr(1);
    mgr.pushCommand(make(1, 'a'));
    mgr.pushCommand(make(1, 'b'));
    expect(mgr.undoCount() == 1, "tiny budget evicts the oldest undo command");
    expect(mgr.canUndo(), "the newest command remains undoable");

    UndoRedoManager branch(8ull << 20);
    branch.pushCommand(make(1, 'a'));
    branch.pushCommand(make(1, 'b'));
    expect(branch.undoCount() == 2 && branch.canRedo() == false, "two strokes sit on the undo stack");
    const size_t bytesBeforePop = branch.currentBytes();
    branch.commitUndoPop();
    expect(branch.undoCount() == 1 && branch.redoCount() == 1, "undo moves the command onto the redo stack");
    expect(branch.currentBytes() == bytesBeforePop, "moving between undo and redo keeps the byte budget");
    branch.pushCommand(make(2, 'c'));
    expect(branch.redoCount() == 0, "a new stroke clears the redo branch");
    expect(branch.undoCount() == 2, "branch keeps the surviving undo plus the new stroke");
    expect(!branch.canRedo(), "redo is empty after the branch");

    StrokeUndoCommand* peeked = branch.peekUndo();
    expect(peeked != nullptr && peeked->targetLayerId == 2, "peek sees the newest stroke");
    branch.eraseLayer(2);
    expect(branch.undoCount() == 1, "deleting a layer drops only that layer's commands");
}

void testEmptyTilePruneAndSerial() {
    std::vector<uint8_t> zeros(TILE_BYTE_SIZE, 0);
    expect(!rgba16fTileHasPaint(zeros.data(), zeros.size()), "a zero tile has no paint");
    expect(!tileExistsAfterCommit(zeros.data(), zeros.size()), "empty commit does not keep the tile");
    writeAlpha(zeros, 0, 0x0001);
    expect(!rgba16fTileHasPaint(zeros.data(), zeros.size()), "tiny fp16 subnormal alpha is below 1e-5");
    writeAlpha(zeros, 3, 512);
    expect(rgba16fTileHasPaint(zeros.data(), zeros.size()), "fp16 subnormal above 1e-5 counts as paint");
    writeAlpha(zeros, 3, 0);
    writeAlpha(zeros, 8, 0x3C00);
    expect(tileExistsAfterCommit(zeros.data(), zeros.size()), "half-float 1.0 alpha keeps the tile");

    SlabSlotAllocator pool(TILES_PER_SLAB, 4);
    std::vector<SlabSlot> handles;
    for (int i = 0; i < 129; ++i) {
        handles.push_back(pool.allocate());
        expect(handles.back().valid, "slot allocation succeeds inside the slab budget");
    }
    expect(pool.slabCount() == 2, "the 129th tile opens a second 64MB slab");
    expect(pool.liveTiles() == 129, "129 tiles are live");
    pool.noteUse(handles[0], 7);
    expect(!pool.freeIfSerial(handles[0], 6), "a stale serial does not free the tile");
    expect(pool.liveTiles() == 129, "rejected prune keeps the tile");
    expect(pool.freeIfSerial(handles[0], 7), "matching serial prunes the empty tile");
    expect(pool.liveTiles() == 128, "prune returns the slot");
    SlabSlot reused = pool.allocate();
    expect(reused.valid && reused.slabIndex == handles[0].slabIndex, "freed slot is reused from the same slab");
    expect(reused.generation != handles[0].generation, "reused slot gets a new generation");
    expect(!pool.freeIfSerial(handles[0], 7), "the old generation cannot free the reused slot");

    SlabSlotAllocator capped(TILES_PER_SLAB, 1);
    for (uint32_t i = 0; i < TILES_PER_SLAB; ++i) {
        expect(capped.allocate().valid, "slab fills to 128 tiles");
    }
    expect(!capped.allocate().valid, "the 129th tile is refused when the budget is one slab");
    capped.destroyAll();
    expect(capped.liveTiles() == 0 && capped.slabCount() == 0, "destroyAll drops every slab");
}

void testBudgets() {
    RamBudgets tiny = budgetsFromAvailMem(0);
    expect(tiny.maxSlabs == 1 && tiny.tilePoolBytes == SLAB_BYTE_SIZE, "no availMem still reserves one slab");
    expect(tiny.undoBytes == (32ull << 20), "undo budget clamps to 32MB");

    RamBudgets mid = budgetsFromAvailMem(100ull << 20);
    expect(mid.maxSlabs == 1, "100MB availMem still clamps the tile pool to one slab");

    const uint64_t tenGb = 10ull << 30;
    RamBudgets large = budgetsFromAvailMem(tenGb);
    expect(large.undoBytes == (1536ull << 20), "undo budget clamps at 1.5GB");
    expect(large.tilePoolBytes == (static_cast<size_t>(large.maxSlabs) * SLAB_BYTE_SIZE), "tile budget is a whole number of slabs");
    expect(large.maxSlabs > 1, "a 10GB availMem funds more than one slab");
}

void testNineBlendModesAndAlphaLock() {
    Premul existing{0.f, 0.f, 0.f, 0.25f};
    Premul stroke{0.4f, 0.f, 0.f, 0.5f};
    Premul locked = applyStrokeCommit(existing, stroke, true);
    expectNear(locked.r, 0.1f, 1e-5f, "alpha lock scales stroke rgb by existing alpha");
    expectNear(locked.a, 0.34375f, 1e-5f, "alpha lock source-over alpha");
    Premul unlocked = applyStrokeCommit(existing, stroke, false);
    expect(unlocked.a > locked.a, "without alpha lock the stroke keeps more coverage");

    Premul paper{kPaperR, kPaperG, kPaperB, kPaperA};
    Premul src{0.2f, 0.f, 0.f, 0.5f};
    Premul normal = blendLayerOnto(paper, src, BlendMode::Normal);
    expectNear(normal.r, src.r + paper.r * 0.5f, 1e-4f, "Normal is premultiplied source-over");
    expectNear(normal.a, 1.f, 1e-4f, "Normal over opaque paper stays opaque");

    const BlendMode modes[] = {
        BlendMode::Normal, BlendMode::Multiply, BlendMode::Screen, BlendMode::Overlay,
        BlendMode::ColorDodge, BlendMode::ColorBurn, BlendMode::LinearBurn,
        BlendMode::Add, BlendMode::SoftLight,
    };
    Premul base{0.35f, 0.22f, 0.18f, 0.35f};
    Premul over{0.5f, 0.1f, 0.4f, 0.72f};
    float signatures[9] = {};
    for (int i = 0; i < 9; ++i) {
        Premul out = blendLayerOnto(base, over, modes[i]);
        expect(std::isfinite(out.r) && std::isfinite(out.g) && std::isfinite(out.b) && std::isfinite(out.a),
               "blend mode stays finite");
        signatures[i] = out.r + out.g * 2.f + out.b * 4.f + out.a * 8.f;
        if (i > 0) {
            expect(std::fabs(signatures[i] - signatures[0]) > 1e-3f, "non-normal mode differs from Normal");
        }
    }
    for (int i = 0; i < 9; ++i) {
        for (int j = i + 1; j < 9; ++j) {
            expect(std::fabs(signatures[i] - signatures[j]) > 1e-4f, "the nine blend modes are distinct on a midtone");
        }
    }

    Premul white{1.f, 1.f, 1.f, 1.f};
    Premul mid{0.4f, 0.25f, 0.1f, 1.f};
    Premul mul = blendLayerOnto(mid, white, BlendMode::Multiply);
    expectNear(mul.r, mid.r, 2e-3f, "multiply by opaque white preserves the base");
    Premul black{0.f, 0.f, 0.f, 1.f};
    Premul screen = blendLayerOnto(mid, black, BlendMode::Screen);
    expectNear(screen.r, mid.r, 2e-3f, "screen with opaque black preserves the base");

    Rgb burned = evaluateBlendRgb(BlendMode::LinearBurn, {0.2f, 0.2f, 0.2f}, {0.2f, 0.2f, 0.2f});
    expectNear(burned.r, 0.f, 1e-5f, "linear burn of 0.2 and 0.2 is zero");
    Rgb dodge = evaluateBlendRgb(BlendMode::ColorDodge, {0.2f, 0.4f, 0.6f}, {0.9f, 0.1f, 0.0f});
    expect(dodge.r <= 1.f + 1e-4f && dodge.g <= 1.f + 1e-4f && dodge.b <= 1.f + 1e-4f, "color dodge clamps at 1");
}

void testSparseClippingSkip() {
    std::vector<StackLayerInfo> stack(4);
    stack[0].hasTile = false;
    stack[1].clippingMask = true;
    stack[1].hasTile = true;
    stack[2].hasTile = true;
    stack[3].clippingMask = true;
    stack[3].hasTile = true;
    std::vector<int> selected = selectLayersForTile(stack);
    expect(selected.size() == 2 && selected[0] == 2 && selected[1] == 3,
           "clips above an empty base are skipped; the next base and its clip remain");

    stack[0].hasTile = true;
    stack[2].hasTile = false;
    selected = selectLayersForTile(stack);
    expect(selected.size() == 2 && selected[0] == 0 && selected[1] == 1,
           "an empty upper base drops the clipping layer above it");

    stack[1].hasTile = false;
    selected = selectLayersForTile(stack);
    expect(selected.size() == 1 && selected[0] == 0, "a clipping layer with no tile is not sampled");

    stack[0].visible = false;
    stack[2].hasTile = true;
    stack[3].hasTile = true;
    selected = selectLayersForTile(stack);
    expect(selected.size() == 2 && selected[0] == 2 && selected[1] == 3, "a hidden base does not clip the layers above the next base");

    stack[2].hasMask = true;
    stack[2].maskHasTile = false;
    selected = selectLayersForTile(stack);
    expect(selected.empty(), "a missing mask zeroes the base and skips clips above it");

    Premul paper{1.f, 1.f, 1.f, 1.f};
    std::vector<CompositePixelLayer> pixels(2);
    pixels[0].color = {0.4f, 0.4f, 0.4f, 0.4f};
    pixels[0].opacity = 1.f;
    pixels[1].color = {0.5f, 0.f, 0.f, 0.5f};
    pixels[1].clippingMask = true;
    Premul clipped = compositePixel(paper, pixels);
    const float clipAlpha = 0.4f;
    const float srcA = 0.5f * clipAlpha;
    const float expectedA = srcA + paper.a * (1.f - srcA);
    expectNear(clipped.a, expectedA, 1e-4f, "clipping multiplies coverage by the base alpha");
}

} // namespace

int main() {
    testFlipbookIsolation();
    testTileAabbAndFrustum();
    testLz4RoundTripAndUndoBranch();
    testEmptyTilePruneAndSerial();
    testBudgets();
    testNineBlendModesAndAlphaLock();
    testSparseClippingSkip();
    if (gFailures != 0) {
        std::cerr << gFailures << " failure(s)\n";
        return 1;
    }
    std::cout << "phase3 host tests passed\n";
    return 0;
}
