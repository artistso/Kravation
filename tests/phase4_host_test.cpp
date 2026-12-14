#include "animation/cel_edit_session.h"
#include "layers/tile_types.h"
#include "layers/undo_manager.h"
#include "storage/document_serializer.h"

#include <miniz.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;

namespace {

int gFailures = 0;

void expect(bool cond, const char* message) {
    if (!cond) {
        std::cerr << "FAIL: " << message << "\n";
        ++gFailures;
    }
}

std::vector<uint8_t> solidTile(float r, float g, float b, float a) {
    std::vector<uint8_t> raw(TILE_BYTE_SIZE, 0);
    const uint16_t px[4] = {floatToHalf(r), floatToHalf(g), floatToHalf(b), floatToHalf(a)};
    for (size_t i = 0; i < TILE_BYTE_SIZE; i += 8) {
        std::memcpy(raw.data() + i, px, sizeof(px));
    }
    return raw;
}

void testHalfRoundTrip() {
    expect(floatToHalf(0.f) == 0, "zero half is zero");
    expect(floatToHalf(1.f) == 0x3c00, "one encodes to the binary16 bias");
    expect(std::fabs(halfToFloat(floatToHalf(0.87f)) - 0.87f) < 0.001f, "paper red survives binary16");
}

void testManifestRoundTrip() {
    DocumentManifest manifest;
    manifest.title = "Night \"Study\"";
    manifest.lastModifiedMs = 1700000000000LL;
    manifest.width = 2048;
    manifest.height = 1024;
    manifest.dpi = 300.f;
    manifest.colorProfile = "DISPLAY_P3";
    manifest.backgroundColor = "#F0EDEA";
    manifest.maxLayers = 12;
    LayerRecord layer;
    layer.id = 3;
    layer.name = "Ink";
    layer.opacity = 0.5f;
    layer.blendMode = BlendMode::Multiply;
    layer.visible = false;
    layer.alphaLock = true;
    layer.clippingMask = true;
    layer.maskLayerId = 9;
    layer.activeTiles.push_back({1, 2});
    layer.activeTiles.push_back({0, 0});
    manifest.layers.push_back(layer);

    const std::string json = writeManifestJson(manifest);
    expect(json.find("\"formatVersion\": 1") != std::string::npos, "format version is written");
    expect(json.find("Night \\\"Study\\\"") != std::string::npos, "titles are escaped");
    DocumentManifest parsed;
    expect(parseManifestJson(json, parsed), "manifest json parses");
    expect(parsed.title == manifest.title, "title round-trips");
    expect(parsed.width == 2048 && parsed.height == 1024, "canvas size round-trips");
    expect(std::fabs(parsed.dpi - 300.f) < 0.01f, "dpi round-trips");
    expect(parsed.colorProfile == "DISPLAY_P3", "color profile round-trips");
    expect(parsed.backgroundColor == "#F0EDEA", "background round-trips");
    expect(parsed.tileSize == 256, "tile size stays 256");
    expect(parsed.maxLayers == 12, "max layers round-trips");
    expect(parsed.layers.size() == 1, "one layer round-trips");
    expect(parsed.layers[0].id == 3, "layer id round-trips");
    expect(parsed.layers[0].name == "Ink", "layer name round-trips");
    expect(std::fabs(parsed.layers[0].opacity - 0.5f) < 0.0001f, "opacity round-trips");
    expect(parsed.layers[0].blendMode == BlendMode::Multiply, "blend mode round-trips");
    expect(!parsed.layers[0].visible && parsed.layers[0].alphaLock && parsed.layers[0].clippingMask, "layer flags round-trip");
    expect(parsed.layers[0].maskLayerId == 9, "mask id round-trips");
    expect(parsed.layers[0].activeTiles.size() == 2, "active tiles round-trip");
    expect(!parseManifestJson("{", parsed), "truncated json is rejected");
}

void testJournalZipAndRecovery() {
    const fs::path root = fs::temp_directory_path() / "kravation-phase4-journal";
    const fs::path imported = fs::temp_directory_path() / "kravation-phase4-import";
    const fs::path zip = fs::temp_directory_path() / "kravation-phase4.artdoc";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::remove_all(imported, ec);
    fs::remove(zip, ec);

    DocumentManifest manifest;
    manifest.title = "Field Notes";
    manifest.width = 256;
    manifest.height = 256;
    manifest.dpi = 144.f;
    manifest.colorProfile = "SRGB";
    manifest.backgroundColor = "#F0EDEA";
    LayerRecord layer;
    layer.id = 1;
    layer.name = "Layer 1";
    manifest.layers.push_back(layer);

    DocumentSerializer store;
    expect(store.create(root.string(), manifest), "create writes a project directory");
    const auto raw = solidTile(1.f, 0.f, 0.f, 1.f);
    std::vector<char> lz4 = UndoRedoManager::compressTileRaw(raw.data());
    expect(!lz4.empty(), "fixture tile compresses");
    store.putTileLz4(1, 0, 0, lz4);
    const char webp[] = "RIFFfakewebp";
    store.setThumbnail(reinterpret_cast<const uint8_t*>(webp), sizeof(webp) - 1);
    store.flush();

    expect(fs::is_regular_file(root / "tiles" / "L1_0_0.lz4"), "flushed tile is on disk");
    expect(fs::is_regular_file(root / "manifest.json"), "manifest is on disk");
    expect(fs::is_regular_file(root / "thumbnail.webp"), "thumbnail is on disk");
    bool leftoverTmp = false;
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        if (entry.path().extension() == ".tmp") leftoverTmp = true;
    }
    expect(!leftoverTmp, "atomic writes leave no tmp files");

    std::vector<char> readBack;
    expect(store.readTileLz4(1, 0, 0, readBack), "open store reads the tile");
    expect(readBack == lz4, "saved bytes are the original LZ4 blob");

    const fs::path orphan = root / "tiles" / "L1_1_0.lz4";
    {
        FILE* file = std::fopen(orphan.string().c_str(), "wb");
        expect(file != nullptr, "orphan tile can be planted");
        if (file != nullptr) {
            std::fwrite(lz4.data(), 1, lz4.size(), file);
            std::fclose(file);
        }
    }
    const fs::path tmp = root / "manifest.json.tmp";
    {
        FILE* file = std::fopen(tmp.string().c_str(), "wb");
        if (file != nullptr) {
            std::fputs("partial", file);
            std::fclose(file);
        }
    }
    store.close();

    DocumentSerializer reopened;
    expect(reopened.open(root.string()), "reopen purges tmp and loads the journal");
    expect(!fs::exists(tmp), "orphaned tmp is removed before the manifest is parsed");
    DocumentManifest loaded = reopened.manifest();
    expect(loaded.layers.size() == 1, "reopened document keeps its layer");
    bool sawOrphan = false;
    for (const TileCoord& coord : loaded.layers[0].activeTiles) {
        if (coord.tx == 1 && coord.ty == 0) sawOrphan = true;
    }
    expect(sawOrphan, "an orphan tile file is merged into the manifest");
    expect(reopened.exportZip(zip.string()), "zip export writes an artdoc");
    reopened.close();

    // A painting-only export must never appear successful while dropping cels.
    fs::create_directories(root / "animation");
    {
        FILE* file = std::fopen((root / "animation" / "index.bin").string().c_str(), "wb");
        expect(file != nullptr, "animation marker can be written");
        if (file) { std::fputs("future data", file); std::fclose(file); }
    }
    expect(!DocumentSerializer::exportDirectory(root.string(), zip.string()), "export refuses to omit animation data");
    expect(fs::exists(zip), "refused export preserves the previous archive");
    fs::remove_all(root / "animation", ec);

    fs::create_directories(imported);
    {
        FILE* file = std::fopen((imported / "keep.txt").string().c_str(), "wb");
        expect(file != nullptr, "existing project marker can be written");
        if (file) { std::fputs("keep", file); std::fclose(file); }
    }
    expect(!DocumentSerializer::importZip(zip.string(), imported.string()), "import refuses an existing destination");
    expect(fs::exists(imported / "keep.txt"), "existing project is not deleted by import");
    fs::remove_all(imported, ec);
    expect(DocumentSerializer::importZip(zip.string(), imported.string()), "zip import restores a project");
    DocumentSerializer importedStore;
    expect(importedStore.open(imported.string()), "imported project opens");
    std::vector<char> importedTile;
    expect(importedStore.readTileLz4(1, 0, 0, importedTile), "imported tile is present");
    expect(importedTile == lz4, "store-mode zip keeps the LZ4 bytes identical");
    expect(importedStore.manifest().title == "Field Notes", "imported title matches");
    importedStore.close();

    const fs::path hostile = fs::temp_directory_path() / "kravation-phase4-hostile.artdoc";
    const fs::path hostileDest = fs::temp_directory_path() / "kravation-phase4-hostile";
    fs::remove(hostile, ec);
    fs::remove_all(hostileDest, ec);
    mz_zip_archive zipWriter;
    mz_zip_zero_struct(&zipWriter);
    expect(mz_zip_writer_init_file(&zipWriter, hostile.string().c_str(), 0) == MZ_TRUE, "hostile zip can be created");
    const char payload[] = "nope";
    mz_zip_writer_add_mem(&zipWriter, "../manifest.json", payload, sizeof(payload), MZ_DEFAULT_LEVEL);
    mz_zip_writer_finalize_archive(&zipWriter);
    mz_zip_writer_end(&zipWriter);
    expect(!DocumentSerializer::importZip(hostile.string(), hostileDest.string()), "zip slip paths are rejected");

    fs::remove_all(root, ec);
    fs::remove_all(imported, ec);
    fs::remove_all(hostileDest, ec);
    fs::remove(zip, ec);
    fs::remove(hostile, ec);
}

void testJournalFailureAndRetry() {
    char path[] = "/tmp/kravation-writefail-XXXXXX";
    expect(mkdtemp(path) != nullptr, "failure fixture directory exists");
    const fs::path root(path);
    DocumentManifest manifest;
    manifest.width = 256; manifest.height = 256;
    LayerRecord layer; layer.id = 1; layer.name = "Ink"; manifest.layers.push_back(layer);
    DocumentSerializer store;
    expect(store.create(root.string(), manifest), "failure fixture created");
    // A directory at the atomic temp filename deterministically prevents writes.
    const fs::path obstruction = root / "tiles/L1_0_0.lz4.tmp";
    fs::create_directory(obstruction);
    const auto first = UndoRedoManager::compressTileRaw(solidTile(1.f, 0.f, 0.f, 1.f).data());
    const auto latest = UndoRedoManager::compressTileRaw(solidTile(0.f, 1.f, 0.f, 1.f).data());
    store.putTileLz4(1, 0, 0, first);
    expect(!store.flush(), "failed tile flush reports failure");
    std::vector<char> read;
    expect(store.readTileLz4(1, 0, 0, read) && read == first, "failed bytes remain readable in memory");
    expect(!store.open((root / "another-project").string()) && store.isOpen(), "failed journal prevents project switch");
    store.putTileLz4(1, 0, 0, latest);
    expect(!store.exportZip((root.parent_path() / "must-not-export.artdoc").string()), "export refuses pending failed save");
    expect(store.readTileLz4(1, 0, 0, read) && read == latest, "newer pending edit takes precedence over failed one");
    fs::remove(obstruction);
    expect(store.flush(), "flush retries retained failure after storage recovers");
    expect(store.readTileLz4(1, 0, 0, read) && read == latest, "latest edit wins after retry");
    const fs::path blockedManifest = root / "manifest.json.tmp";
    fs::create_directory(blockedManifest);
    auto metadata = store.manifest(); metadata.title = "Retried";
    store.setManifestMeta(metadata);
    expect(!store.flush(), "failed manifest write reports failure");
    fs::remove(blockedManifest);
    expect(store.flush(), "manifest retry succeeds");
    store.close();
    DocumentSerializer reopened;
    expect(reopened.open(root.string()), "project reopens after retry");
    expect(reopened.readTileLz4(1, 0, 0, read) && read == latest, "reopened tile contains newest bytes");
    expect(reopened.manifest().title == "Retried", "retried manifest persisted");
    // An obstructed deletion must not be silently acknowledged either.
    const fs::path tileFile = root / "tiles/L1_0_0.lz4";
    fs::remove(tileFile);
    fs::create_directory(tileFile);
    { std::ofstream f(tileFile / "obstruction"); f << "x"; }
    reopened.removeTile(1, 0, 0);
    expect(!reopened.flush(), "failed tile deletion reports failure");
    fs::remove_all(tileFile);
    expect(reopened.flush(), "failed tile deletion retries successfully");
    expect(!reopened.readTileLz4(1, 0, 0, read), "deleted tile stays deleted after retry");
    reopened.close();
    std::error_code ec; fs::remove_all(root, ec);
}

void testFlipbookFramePng() {
    char dir[] = "/tmp/kravation-frame-XXXXXX";
    expect(mkdtemp(dir) != nullptr, "frame export directory created");
    const fs::path base(dir), root = base / "project", output = base / "frame.png";
    DocumentManifest manifest;
    manifest.width = 300; manifest.height = 260; manifest.backgroundColor = "#FFFFFF";
    LayerRecord first; first.id = 1; first.name = "Previous";
    LayerRecord frame; frame.id = 2; frame.name = "Frame"; frame.visible = false;
    frame.opacity = .5f; frame.blendMode = BlendMode::Multiply; frame.maskLayerId = 1;
    LayerRecord empty; empty.id = 3; empty.name = "Blank";
    manifest.layers = {first, frame, empty};
    DocumentSerializer store;
    expect(store.create(root.string(), manifest), "frame export project created");
    const auto red = UndoRedoManager::compressTileRaw(solidTile(1.f, 0.f, 0.f, 1.f).data());
    const auto green = UndoRedoManager::compressTileRaw(solidTile(0.f, 1.f, 0.f, 1.f).data());
    store.putTileLz4(1, 0, 0, red);
    store.putTileLz4(2, 1, 1, green);
    expect(store.flush(), "frame export source saves");
    const auto rgba = store.renderFlipbookFrameRgba(2);
    expect(rgba.size() == 300u * 260u * 4u, "frame has full canvas dimensions");
    if (rgba.size() == 300u * 260u * 4u) {
        expect(rgba[0] == 0 && rgba[1] == 0 && rgba[2] == 0 && rgba[3] == 0,
            "paper and previous frame remain transparent");
        const size_t p = (256u * 300u + 256u) * 4u;
        expect(rgba[p] == 0 && rgba[p + 1] == 255 && rgba[p + 2] == 0 &&
            (rgba[p + 3] == 127 || rgba[p + 3] == 128),
            "hidden current frame exported straight alpha with opacity, ignoring mask and blend");
        const size_t end = (259u * 300u + 299u) * 4u;
        expect(rgba[end + 1] == 255 && rgba[end + 3] >= 127, "edge tile is clipped to canvas");
    }
    const auto blank = store.renderFlipbookFrameRgba(3);
    expect(blank.size() == 300u * 260u * 4u &&
        std::all_of(blank.begin(), blank.end(), [](uint8_t c) { return c == 0; }),
        "blank frame exports transparent pixels");
    expect(store.renderFlipbookFrameRgba(99).empty(), "unknown frame rejected");
    expect(!store.exportFlipbookFramePng(2, (root / "manifest.json").string()), "export cannot overwrite project");
    expect(store.exportFlipbookFramePng(2, output.string()), "frame PNG exported");
    std::ifstream in(output, std::ios::binary);
    const std::vector<uint8_t> png((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const uint8_t signature[] = {137, 80, 78, 71, 13, 10, 26, 10};
    expect(png.size() > 57 && std::equal(std::begin(signature), std::end(signature), png.begin()), "PNG signature");
    if (png.size() > 57) {
        auto u32 = [&](size_t off) -> uint32_t {
            return (uint32_t(png[off]) << 24) | (uint32_t(png[off + 1]) << 16) |
                   (uint32_t(png[off + 2]) << 8) | uint32_t(png[off + 3]);
        };
        expect(u32(16) == 300 && u32(20) == 260 && png[24] == 8 && png[25] == 6, "PNG RGBA dimensions and depth");
        const uint32_t idatSize = u32(33);
        expect(size_t(idatSize) + 57 == png.size(), "PNG IDAT size bounded");
        if (size_t(idatSize) + 57 == png.size()) {
            std::vector<uint8_t> scanlines((300u * 4u + 1u) * 260u);
            mz_ulong n = static_cast<mz_ulong>(scanlines.size());
            expect(mz_uncompress(scanlines.data(), &n, png.data() + 41, idatSize) == MZ_OK && n == scanlines.size(), "PNG data decompresses");
            if (n == scanlines.size() && rgba.size() == 300u * 260u * 4u) {
                for (size_t y = 0; y < 260u; ++y) {
                    const size_t start = y * (300u * 4u + 1u);
                    expect(scanlines[start] == 0 && std::equal(rgba.begin() + y * 1200u, rgba.begin() + (y + 1) * 1200u,
                        scanlines.begin() + start + 1), "PNG scanline matches rendered frame");
                }
            }
        }
    }
    const auto original = store.manifest();
    expect(original.layers.size() == 3 && !original.layers[1].visible && original.layers[1].opacity == .5f,
        "frame export leaves layer metadata untouched");
    store.putTileLz4(2, 0, 0, std::vector<char>{1, 2, 3});
    expect(store.flush(), "corrupt tile fixture saved");
    expect(store.renderFlipbookFrameRgba(2).empty(), "corrupt active tile fails the entire render");
    expect(!store.exportFlipbookFramePng(2, output.string()), "corrupt frame export is rejected");
    std::ifstream after(output, std::ios::binary);
    const std::vector<uint8_t> preserved((std::istreambuf_iterator<char>(after)), std::istreambuf_iterator<char>());
    expect(preserved == png, "failed export preserves the previous PNG");
    store.putTileLz4(2, 0, 0, green);
    expect(store.flush(), "missing tile fixture saved");
    std::error_code removeError;
    fs::remove(root / "tiles/L2_0_0.lz4", removeError);
    expect(!removeError && store.renderFlipbookFrameRgba(2).empty(), "missing active tile fails frame export");
    auto nonfinite = solidTile(0.f, 0.f, 0.f, 1.f);
    const uint16_t infinity = 0x7c00;
    std::memcpy(nonfinite.data(), &infinity, sizeof(infinity));
    store.putTileLz4(2, 0, 0, UndoRedoManager::compressTileRaw(nonfinite.data()));
    expect(store.flush() && store.renderFlipbookFrameRgba(2).empty(), "non-finite pixel fails frame export");
    auto tooLarge = store.manifest();
    tooLarge.width = 4096; tooLarge.height = 4096;
    store.setManifestMeta(tooLarge);
    expect(store.renderFlipbookFrameRgba(2).empty(), "frame export enforces canvas tile limit");
    store.close();
    expect(store.renderFlipbookFrameRgba(2).empty(), "closed project cannot export a frame");
    std::error_code ec; fs::remove_all(base, ec);
}

void testLayerFlipbookArchive() {
    char path[] = "/tmp/kravation-flipbook-XXXXXX";
    expect(mkdtemp(path) != nullptr, "flipbook archive fixture exists");
    fs::path base(path), root = base / "source", restored = base / "restored", archive = base / "frames.artdoc";
    DocumentManifest manifest;
    manifest.width = 256; manifest.height = 256;
    LayerRecord one; one.id = 1; one.name = "Layer 1";
    LayerRecord two; two.id = 2; two.name = "Layer 2"; two.visible = false;
    manifest.layers = {one, two};
    DocumentSerializer store;
    expect(store.create(root.string(), manifest), "layer flipbook project created");
    const auto red = UndoRedoManager::compressTileRaw(solidTile(1.f, 0.f, 0.f, 1.f).data());
    const auto green = UndoRedoManager::compressTileRaw(solidTile(0.f, 1.f, 0.f, 1.f).data());
    store.putTileLz4(1, 0, 0, red); store.putTileLz4(2, 0, 0, green);
    expect(store.flush(), "flipbook layers save");
    expect(store.exportZip(archive.string()), "flipbook layer archive exports");
    store.close();
    expect(DocumentSerializer::importZip(archive.string(), restored.string()), "flipbook layer archive imports");
    DocumentSerializer imported;
    expect(imported.open(restored.string()), "flipbook layers reopen");
    const auto loaded = imported.manifest();
    expect(loaded.layers.size() == 2 && loaded.layers[0].visible && !loaded.layers[1].visible,
        "flipbook layer order and painting visibility persist");
    std::vector<char> tile;
    expect(imported.readTileLz4(1, 0, 0, tile) && tile == red, "first frame artwork survives archive");
    expect(imported.readTileLz4(2, 0, 0, tile) && tile == green, "second frame artwork survives archive");
    imported.close();
    std::error_code ec; fs::remove_all(base, ec);
}

void testAnimationArchive() {
    char dir[] = "/tmp/kravation-archive-XXXXXX";
    expect(mkdtemp(dir) != nullptr, "archive fixture directory exists");
    fs::path base(dir), root = base / "source", dest = base / "restored", zip = base / "archive.artdoc";
    DocumentManifest manifest;
    manifest.width = 256; manifest.height = 256; manifest.title = "Animation archive";
    LayerRecord layer; layer.id = 1; layer.name = "Paint"; manifest.layers.push_back(layer);
    DocumentSerializer painter;
    expect(painter.create(root.string(), manifest), "animation archive painting fixture created");
    painter.close();
    const auto raw = solidTile(.2f, .4f, .6f, 1.f);
    const auto compressed = UndoRedoManager::compressTileRaw(raw.data());
    const std::vector<uint8_t> blob(compressed.begin(), compressed.end());
    expect(animation::putCelBlob(root, 7, blob), "archive cel blob written");
    expect(animation::putCelBlob(root, 8, blob), "unreferenced recovery blob written");
    animation::ProjectIndex p; p.width = 256; p.height = 256; p.settings = {60, 24, 1};
    p.cels = {{42, {{0, 0, 7, static_cast<uint32_t>(blob.size()), animation::animationCrc32(blob.data(), blob.size())}}}};
    p.tracks = {{3, "Ink", {{0, 8, 42}, {12, 20, 42}}}};
    expect(animation::commitCelProject(root, p) == animation::CommitResult::Committed, "archive fixture committed");
    const auto secondRaw = solidTile(.7f, .1f, .3f, 1.f);
    const auto secondCompressed = UndoRedoManager::compressTileRaw(secondRaw.data());
    const std::vector<uint8_t> secondBlob(secondCompressed.begin(), secondCompressed.end());
    auto editor = animation::CelEditSession::open(root);
    expect(editor != nullptr, "cel editing session opens");
    if (editor) {
        expect(editor->duplicateCel(42, 43) && editor->setTile(43, 0, 0, 9, secondBlob) &&
            editor->setExposure(3, 3, 1, 43) && editor->commit() == animation::EditCommitResult::Committed,
            "distinct cel edit and exposure are published before export");
    }
    expect(!DocumentSerializer::exportDirectory(root.string(), (root / "manifest.json").string()), "export cannot overwrite source manifest");
    expect(DocumentSerializer::exportDirectory(root.string(), zip.string()), "export includes valid animation");
    expect(DocumentSerializer::importZip(zip.string(), dest.string()), "animation archive imports");
    animation::ProjectIndex restored;
    expect(animation::loadCelProject(dest, restored), "restored cel index and blobs validate");
    expect(restored.tracks.size() == 1 && restored.tracks[0].exposures.size() == 4 &&
        restored.tracks[0].exposures[3].start == 12, "cel timing round trips");
    auto restoredEditor = animation::CelEditSession::open(dest);
    animation::ResolvedCel frame;
    std::vector<uint8_t> editedTile;
    expect(restoredEditor && restoredEditor->resolve(3, 3, frame) && frame.id == 43 &&
        restoredEditor->readTile(frame.id, 0, 0, editedTile) && editedTile == secondBlob,
        "edited cel artwork and exposure survive archive import");
    expect(restoredEditor && restoredEditor->resolve(3, 4, frame) && frame.id == 42,
        "shared original hold survives archive import");
    expect(fs::exists(dest / "animation/blobs/8.lz4"), "unreferenced recovery blob is preserved");
    std::vector<uint8_t> restoredBlob;
    expect(animation::detail::readBounded(dest / "animation/blobs/7.lz4", animation::kMaxCelBlobBytes, restoredBlob) && restoredBlob == blob,
        "cel tile bytes round trip exactly");
    { std::ofstream f(dest / "animation/recovery.tmp"); f << "recovery"; }
    DocumentSerializer reopened;
    expect(reopened.open(dest.string()), "painting serializer can reopen alongside animation");
    reopened.close();
    expect(fs::exists(dest / "animation/recovery.tmp"), "painting cleanup retains animation recovery files");
    expect(animation::loadCelProject(dest, restored), "painting reopen retains animation");
    std::error_code ec;
    fs::remove_all(dest, ec);

    // Unknown animation extensions could contain future/recovery data.
    { std::ofstream f(root / "animation/future.bin"); f << "do not discard"; }
    expect(!DocumentSerializer::exportDirectory(root.string(), zip.string()), "unknown animation content blocks export");
    fs::remove(root / "animation/future.bin", ec);
    expect(DocumentSerializer::importZip(zip.string(), dest.string()), "failed export preserves previous archive");
    fs::remove_all(dest, ec);
    { std::ofstream f(root / "animation/blobs/7.lz4", std::ios::binary | std::ios::trunc); f << "bad"; }
    expect(!DocumentSerializer::exportDirectory(root.string(), zip.string()), "corrupt referenced blob blocks export");

    // Malformed archives are rejected before project publication.
    const auto hostile = base / "hostile.artdoc";
    const auto makeArchive = [&](const std::vector<std::pair<std::string, std::string>>& entries) {
        mz_zip_archive writer; mz_zip_zero_struct(&writer);
        expect(mz_zip_writer_init_file(&writer, hostile.c_str(), 0) == MZ_TRUE, "hostile archive created");
        for (const auto& entry : entries)
            expect(mz_zip_writer_add_mem(&writer, entry.first.c_str(), entry.second.data(), entry.second.size(), MZ_DEFAULT_LEVEL) == MZ_TRUE, "hostile entry added");
        expect(mz_zip_writer_finalize_archive(&writer) == MZ_TRUE, "hostile archive finalized");
        mz_zip_writer_end(&writer);
    };
    const auto json = writeManifestJson(manifest);
    makeArchive({{"manifest.json", json}});
    expect(DocumentSerializer::importZip(hostile.string(), dest.string()), "legacy ordinary zip imports");
    fs::remove_all(dest, ec);
    makeArchive({{"manifest.json", json}, {"tiles/L999999999999999999999999_0_0.lz4", "bad"}});
    expect(!DocumentSerializer::importZip(hostile.string(), dest.string()) && !fs::exists(dest), "overflow tile name rejected");
    makeArchive({{"manifest.json", json}, {"manifest.json", json}});
    expect(!DocumentSerializer::importZip(hostile.string(), dest.string()) && !fs::exists(dest), "duplicate archive entries rejected");
    std::vector<uint8_t> indexBytes;
    expect(animation::encodeProjectIndex(p, indexBytes), "fixture index encodes");
    const std::string indexPayload(indexBytes.begin(), indexBytes.end());
    makeArchive({{"manifest.json", json}, {"animation/index.bin", indexPayload}});
    expect(!DocumentSerializer::importZip(hostile.string(), dest.string()) && !fs::exists(dest), "missing referenced blob rejected");
    makeArchive({{"manifest.json", json}, {"animation/index.bin", indexPayload}, {"animation/blobs/7.lz4", "corrupt"}});
    expect(!DocumentSerializer::importZip(hostile.string(), dest.string()) && !fs::exists(dest), "corrupt referenced blob rejected");
    auto wrongSize = manifest; wrongSize.width = 512;
    const std::string blobPayload(blob.begin(), blob.end());
    makeArchive({{"manifest.json", writeManifestJson(wrongSize)}, {"animation/index.bin", indexPayload}, {"animation/blobs/7.lz4", blobPayload}});
    expect(!DocumentSerializer::importZip(hostile.string(), dest.string()) && !fs::exists(dest), "animation and painting dimension mismatch rejected");
    makeArchive({{"manifest.json", json}, {"animation/index.bin", "KRANIM02"}});
    expect(!DocumentSerializer::importZip(hostile.string(), dest.string()) && !fs::exists(dest), "unsupported animation index rejected");
    makeArchive({{"manifest.json", json}, {"animation/blobs/7.lz4", "orphan"}});
    expect(!DocumentSerializer::importZip(hostile.string(), dest.string()) && !fs::exists(dest), "animation blob without index rejected");
    makeArchive({{"manifest.json", json}, {"animation/blobs/../index.bin", "x"}});
    expect(!DocumentSerializer::importZip(hostile.string(), dest.string()) && !fs::exists(dest), "animation path traversal rejected");
    fs::remove_all(base, ec);
}

void testPreviewAndImageImport() {
    const fs::path root = fs::temp_directory_path() / "kravation-phase4-preview";
    std::error_code ec;
    fs::remove_all(root, ec);
    DocumentManifest meta;
    meta.title = "Swatch";
    meta.width = 2;
    meta.height = 2;
    meta.dpi = 72.f;
    meta.colorProfile = "SRGB";
    meta.backgroundColor = "#000000";
    const uint8_t rgba[] = {
        255, 0, 0, 255,  0, 255, 0, 255,
        0, 0, 255, 255,  255, 255, 255, 128,
    };
    expect(DocumentSerializer::importRgba8888(root.string(), meta, rgba, 2, 2), "rgba import writes tiles");
    DocumentSerializer store;
    expect(store.open(root.string()), "imported image project opens");
    float r = 0, g = 0, b = 0, a = 0;
    expect(store.sampleLinear(0.2f, 0.2f, r, g, b, a), "sample hits the canvas");
    expect(a > 0.95f && r > 0.9f && g < 0.05f && b < 0.05f, "imported red stays linear and premultiplied");
    std::vector<uint8_t> preview = store.renderRgba(64);
    expect(preview.size() == 64u * 64u * 4u, "preview is a square RGBA buffer");
    expect(preview[0] == 255 && preview[1] == 0 && preview[2] == 0 && preview[3] == 255,
           "preview samples the imported red pixel");
    store.close();
    fs::remove_all(root, ec);
}

void testMaskedSampleUsesMaskAlpha() {
    const fs::path root = fs::temp_directory_path() / "kravation-phase4-mask";
    std::error_code ec;
    fs::remove_all(root, ec);
    DocumentManifest meta;
    meta.title = "Masked";
    meta.width = 256;
    meta.height = 256;
    meta.dpi = 72.f;
    meta.backgroundColor = "#000000";
    LayerRecord paint;
    paint.id = 1;
    paint.name = "Paint";
    paint.maskLayerId = 2;
    LayerRecord mask;
    mask.id = 2;
    mask.name = "Mask";
    meta.layers = {paint, mask};
    DocumentSerializer store;
    expect(store.create(root.string(), meta), "masked project is created");
    const auto raw = solidTile(1.f, 0.f, 0.f, 1.f);
    store.putTileLz4(1, 0, 0, UndoRedoManager::compressTileRaw(raw.data()));
    float r = 1.f;
    float g = 1.f;
    float b = 1.f;
    float a = 1.f;
    expect(store.sampleLinear(4.f, 4.f, r, g, b, a), "masked sample reads the canvas");
    expect(r < 0.05f && g < 0.05f && b < 0.05f, "a missing mask tile hides the paint");
    store.close();
    fs::remove_all(root, ec);
}

} // namespace

int main() {
    testHalfRoundTrip();
    testManifestRoundTrip();
    testJournalZipAndRecovery();
    testJournalFailureAndRetry();
    testAnimationArchive();
    testLayerFlipbookArchive();
    testFlipbookFramePng();
    testPreviewAndImageImport();
    testMaskedSampleUsesMaskAlpha();
    if (gFailures != 0) {
        std::cerr << gFailures << " failure(s)\n";
        return 1;
    }
    std::cout << "phase4 host tests passed\n";
    return 0;
}
