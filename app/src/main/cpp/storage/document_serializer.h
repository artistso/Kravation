#pragma once

#include "layers/tile_types.h"

#include <cstdint>
#include <string>
#include <vector>

// Directory-backed .artdoc journal.
// Tile bytes are the LZ4 blobs UndoRedoManager already produced. The writer
// thread is the only thread that touches the filesystem after open().

struct LayerRecord {
    uint32_t id = 0;
    std::string name;
    float opacity = 1.f;
    BlendMode blendMode = BlendMode::Normal;
    bool visible = true;
    bool alphaLock = false;
    bool clippingMask = false;
    uint32_t maskLayerId = kNoLayerId;
    std::vector<TileCoord> activeTiles;
};

struct DocumentManifest {
    int formatVersion = 1;
    std::string title = "Untitled";
    int64_t lastModifiedMs = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    float dpi = 144.f;
    std::string colorProfile = "SRGB";
    std::string backgroundColor = "#F0EDEA";
    uint32_t tileSize = TILE_SIZE;
    uint32_t maxLayers = static_cast<uint32_t>(kMaxDocumentLayers);
    std::vector<LayerRecord> layers;
};

std::string writeManifestJson(const DocumentManifest& manifest);
bool parseManifestJson(const std::string& json, DocumentManifest& out);

class DocumentSerializer {
public:
    DocumentSerializer();
    ~DocumentSerializer();

    DocumentSerializer(const DocumentSerializer&) = delete;
    DocumentSerializer& operator=(const DocumentSerializer&) = delete;

    // Purges orphaned *.tmp files, then loads manifest.json.
    bool open(const std::string& directory);
    bool create(const std::string& directory, const DocumentManifest& manifest);
    void close();
    bool isOpen() const;

    std::string directory() const;
    DocumentManifest manifest() const;
    std::string manifestJson() const;

    void setManifestMeta(const DocumentManifest& meta);
    void setLayers(std::vector<LayerRecord> layers);
    void putTileLz4(uint32_t layerId, int32_t tx, int32_t ty, std::vector<char> lz4);
    void removeTile(uint32_t layerId, int32_t tx, int32_t ty);
    void removeLayer(uint32_t layerId);
    void clearTiles();
    void setThumbnail(const uint8_t* webp, size_t size);

    bool readTileLz4(uint32_t layerId, int32_t tx, int32_t ty, std::vector<char>& out) const;

    // Wait for queued work. False means an I/O failure; later calls retry it.
    bool flush();

    bool exportZip(const std::string& zipPath);
    static bool exportDirectory(const std::string& directory, const std::string& zipPath);
    static bool importZip(const std::string& zipPath, const std::string& destDirectory);

    // Straight RGBA8. `edge` is the long side of a letterboxed preview; 0 writes the full canvas.
    std::vector<uint8_t> renderRgba(int edge) const;
    bool exportPng(const std::string& pngPath) const;
    // Isolated layer-backed frame, transparent straight RGBA8. Caller must
    // quiesce writers; missing or corrupt referenced tiles fail the whole export.
    std::vector<uint8_t> renderFlipbookFrameRgba(uint32_t layerId) const;
    bool exportFlipbookFramePng(uint32_t layerId, const std::string& pngPath) const;

    // One canvas pixel, linear premultiplied. False when the document has no canvas.
    bool sampleLinear(float x, float y, float& r, float& g, float& b, float& a) const;

    // RGBA8888 (R,G,B,A bytes) into a new project directory. Tiles are LZ4 compressed once.
    static bool importRgba8888(
        const std::string& directory,
        const DocumentManifest& meta,
        const uint8_t* rgba,
        int width,
        int height
    );

    // Image import in 256px tiles so a full-resolution decode is never copied across JNI.
    static bool beginImageImport(const std::string& directory, const DocumentManifest& meta);
    static bool importImageTile(int tx, int ty, const uint8_t* rgba, int width, int height);
    static void finishImageImport();

private:
    struct State;
    State* state_;
};
