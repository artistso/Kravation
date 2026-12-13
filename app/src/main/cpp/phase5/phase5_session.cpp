#include "phase5/phase5_session.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

bool sameCoord(TileCoord a, TileCoord b) { return a.tx == b.tx && a.ty == b.ty; }

bool containsCoord(const std::vector<TileCoord>& coords, TileCoord coord) {
    for (TileCoord c : coords) {
        if (sameCoord(c, coord)) return true;
    }
    return false;
}

} // namespace

void Phase5Session::bindSelection(LayerDocument& document) {
    document.setStrokeSelection(mask.active() ? &mask : nullptr);
}

void Phase5Session::clearSelection(LayerDocument& document) {
    mask.clear();
    bindSelection(document);
}

void Phase5Session::invertSelection(LayerDocument& document) {
    mask.invert(document.canvasWidth(), document.canvasHeight());
    bindSelection(document);
}

void Phase5Session::selectPolygon(LayerDocument& document, const std::vector<MaskPoint>& points, MaskCombine op) {
    mask.rasterizePolygon(points, op, document.canvasWidth(), document.canvasHeight());
    bindSelection(document);
}

void Phase5Session::selectRect(LayerDocument& document, float x0, float y0, float x1, float y1, MaskCombine op) {
    mask.rasterizeRect(x0, y0, x1, y1, op, document.canvasWidth(), document.canvasHeight());
    bindSelection(document);
}

const uint8_t* Phase5Session::snapTile(const Snap& snap, TileCoord coord) const {
    for (size_t i = 0; i < snap.coords.size(); ++i) {
        if (sameCoord(snap.coords[i], coord)) return snap.bytes.data() + i * TILE_BYTE_SIZE;
    }
    return nullptr;
}

bool Phase5Session::capture(LayerDocument& document, VulkanContext& vk, Snap& snap) {
    const uint32_t layer = document.selectedId();
    snap = {};
    snap.layerId = layer;
    if (layer == 0 || !document.readExistingTiles(vk, layer, snap.coords, snap.bytes)) return false;
    snap.open = true;
    return true;
}

bool Phase5Session::restore(LayerDocument& document, VulkanContext& vk, Snap& snap) {
    if (!snap.open || snap.layerId == 0) return false;
    const uint32_t layer = snap.layerId;
    if (!snap.created.empty()) {
        document.discardTiles(vk, layer, snap.created);
        snap.created.clear();
    }
    if (!snap.coords.empty()) {
        return document.uploadTiles(vk, layer, snap.coords, snap.bytes.data());
    }
    return true;
}

bool Phase5Session::commitSnap(LayerDocument& document, VulkanContext& vk, Snap& snap) {
    if (!snap.open || snap.layerId == 0) return false;
    const uint32_t layer = snap.layerId;
    std::vector<TileCoord> nowCoords;
    std::vector<uint8_t> nowBytes;
    if (!document.readExistingTiles(vk, layer, nowCoords, nowBytes)) return false;
    std::vector<TileCoord> unionCoords = snap.coords;
    for (TileCoord coord : nowCoords) {
        if (!containsCoord(unionCoords, coord)) unionCoords.push_back(coord);
    }
    std::vector<uint8_t> before(unionCoords.size() * TILE_BYTE_SIZE, 0);
    std::vector<uint8_t> after(unionCoords.size() * TILE_BYTE_SIZE, 0);
    std::vector<char> existed(unionCoords.size(), 0);
    for (size_t i = 0; i < unionCoords.size(); ++i) {
        if (const uint8_t* src = snapTile(snap, unionCoords[i])) {
            std::memcpy(before.data() + i * TILE_BYTE_SIZE, src, TILE_BYTE_SIZE);
            existed[i] = 1;
        }
        for (size_t n = 0; n < nowCoords.size(); ++n) {
            if (sameCoord(nowCoords[n], unionCoords[i])) {
                std::memcpy(after.data() + i * TILE_BYTE_SIZE, nowBytes.data() + n * TILE_BYTE_SIZE, TILE_BYTE_SIZE);
                break;
            }
        }
    }
    std::vector<TileCoord> blank;
    for (size_t i = 0; i < unionCoords.size(); ++i) {
        if (existed[i] == 0 && !rgba16fTileHasPaint(after.data() + i * TILE_BYTE_SIZE, TILE_BYTE_SIZE)) {
            blank.push_back(unionCoords[i]);
        }
    }
    if (!blank.empty()) document.discardTiles(vk, layer, blank);
    snap.open = false;
    snap.created.clear();
    if (unionCoords.empty()) return true;
    return document.commitTileUndo(layer, unionCoords, before, existed, after);
}

bool Phase5Session::beginFill(LayerDocument& document, VulkanContext& vk, int x, int y, Premul color, float threshold) {
    if (!capture(document, vk, fill_)) return false;
    fill_.seedX = x;
    fill_.seedY = y;
    fill_.color = color;
    return previewFill(document, vk, threshold);
}

bool Phase5Session::previewFill(LayerDocument& document, VulkanContext& vk, float threshold) {
    if (!fill_.open) return false;
    if (!restore(document, vk, fill_)) return false;
    FloodTiles source;
    for (size_t i = 0; i < fill_.coords.size(); ++i) {
        source.tiles[fill_.coords[i]].assign(
            fill_.bytes.begin() + static_cast<std::ptrdiff_t>(i * TILE_BYTE_SIZE),
            fill_.bytes.begin() + static_cast<std::ptrdiff_t>((i + 1) * TILE_BYTE_SIZE)
        );
    }
    bindSelection(document);
    const FloodFillOutput filled = floodFillScanline(
        source,
        document.canvasWidth(),
        document.canvasHeight(),
        fill_.seedX,
        fill_.seedY,
        fill_.color,
        threshold,
        mask.active() ? &mask : nullptr
    );
    if (filled.coords.empty()) return true;
    for (TileCoord coord : filled.coords) {
        if (!containsCoord(fill_.coords, coord)) fill_.created.push_back(coord);
    }
    return document.uploadTiles(vk, fill_.layerId, filled.coords, filled.bytes.data());
}

bool Phase5Session::commitFill(LayerDocument& document, VulkanContext& vk) {
    return commitSnap(document, vk, fill_);
}

void Phase5Session::cancelFill(LayerDocument& document, VulkanContext& vk) {
    restore(document, vk, fill_);
    fill_.open = false;
}

bool Phase5Session::beginLiquify(LayerDocument& document, VulkanContext& vk) {
    if (!capture(document, vk, liquify_)) return false;
    const float w = std::max(1.f, static_cast<float>(document.canvasWidth()));
    const float h = std::max(1.f, static_cast<float>(document.canvasHeight()));
    mesh_.resetMesh(w, h, 16.f);
    return true;
}

bool Phase5Session::dragLiquify(
    LayerDocument& document,
    VulkanContext& vk,
    LiquifyMode mode,
    float x,
    float y,
    float dx,
    float dy,
    float radius,
    float strength
) {
    if (!liquify_.open || mesh_.empty()) return false;
    mesh_.apply(mode, x, y, radius, strength, dx, dy);
    const float pad = std::max(radius, 1.f) + mesh_.cell;
    if (!liquify_.hasDirty) {
        liquify_.dirtyMinX = x - pad;
        liquify_.dirtyMinY = y - pad;
        liquify_.dirtyMaxX = x + pad;
        liquify_.dirtyMaxY = y + pad;
        liquify_.hasDirty = true;
    } else {
        liquify_.dirtyMinX = std::min(liquify_.dirtyMinX, x - pad);
        liquify_.dirtyMinY = std::min(liquify_.dirtyMinY, y - pad);
        liquify_.dirtyMaxX = std::max(liquify_.dirtyMaxX, x + pad);
        liquify_.dirtyMaxY = std::max(liquify_.dirtyMaxY, y + pad);
    }
    if (!restore(document, vk, liquify_)) return false;
    const int canvasW = static_cast<int>(document.canvasWidth());
    const int canvasH = static_cast<int>(document.canvasHeight());
    const int minTx = std::max(0, static_cast<int>(std::floor(liquify_.dirtyMinX / static_cast<float>(TILE_SIZE))));
    const int minTy = std::max(0, static_cast<int>(std::floor(liquify_.dirtyMinY / static_cast<float>(TILE_SIZE))));
    const int maxTx = std::min(
        std::max(0, (canvasW - 1) / static_cast<int>(TILE_SIZE)),
        static_cast<int>(std::floor(liquify_.dirtyMaxX / static_cast<float>(TILE_SIZE)))
    );
    const int maxTy = std::min(
        std::max(0, (canvasH - 1) / static_cast<int>(TILE_SIZE)),
        static_cast<int>(std::floor(liquify_.dirtyMaxY / static_cast<float>(TILE_SIZE)))
    );
    std::vector<TileCoord> hit;
    std::vector<TileCoord> fresh;
    if (canvasW > 0 && canvasH > 0 && maxTx >= minTx && maxTy >= minTy) {
        for (int ty = minTy; ty <= maxTy; ++ty) {
            for (int tx = minTx; tx <= maxTx; ++tx) {
                TileCoord coord{tx, ty};
                hit.push_back(coord);
                if (!containsCoord(liquify_.coords, coord)) fresh.push_back(coord);
            }
        }
    }
    if (hit.empty()) return true;
    if (!fresh.empty()) {
        std::vector<uint8_t> zeros(fresh.size() * TILE_BYTE_SIZE, 0);
        if (!document.uploadTiles(vk, liquify_.layerId, fresh, zeros.data())) return false;
        liquify_.created.insert(liquify_.created.end(), fresh.begin(), fresh.end());
    }
    bindSelection(document);
    if (document.liquifyReady()) {
        std::vector<float> packed;
        packed.reserve(mesh_.verts.size() * 4u);
        for (const LiquifyVertex& v : mesh_.verts) {
            packed.push_back(v.x);
            packed.push_back(v.y);
            packed.push_back(v.restX);
            packed.push_back(v.restY);
        }
        LiquifyDispatch dispatch;
        dispatch.gridW = static_cast<uint32_t>(mesh_.cols);
        dispatch.gridH = static_cast<uint32_t>(mesh_.rows);
        dispatch.originX = mesh_.originX;
        dispatch.originY = mesh_.originY;
        dispatch.cell = mesh_.cell;
        dispatch.verts = packed.data();
        return document.dispatchLiquify(vk, liquify_.layerId, dispatch, hit);
    }
    FloodTiles source;
    for (size_t i = 0; i < liquify_.coords.size(); ++i) {
        source.tiles[liquify_.coords[i]].assign(
            liquify_.bytes.begin() + static_cast<std::ptrdiff_t>(i * TILE_BYTE_SIZE),
            liquify_.bytes.begin() + static_cast<std::ptrdiff_t>((i + 1) * TILE_BYTE_SIZE)
        );
    }
    FloodTiles baked;
    bakeLiquifyTiles(mesh_, source, mask.active() ? &mask : nullptr, document.canvasWidth(), document.canvasHeight(), hit, baked);
    std::vector<uint8_t> packed;
    std::vector<TileCoord> coords;
    for (TileCoord coord : hit) {
        auto it = baked.tiles.find(coord);
        if (it == baked.tiles.end()) continue;
        coords.push_back(coord);
        packed.insert(packed.end(), it->second.begin(), it->second.end());
    }
    if (coords.empty()) return true;
    return document.uploadTiles(vk, liquify_.layerId, coords, packed.data());
}

bool Phase5Session::applyLiquify(LayerDocument& document, VulkanContext& vk) {
    const bool ok = commitSnap(document, vk, liquify_);
    mesh_.resetDeform();
    return ok;
}

void Phase5Session::resetLiquify(LayerDocument& document, VulkanContext& vk) {
    mesh_.resetDeform();
    liquify_.hasDirty = false;
    restore(document, vk, liquify_);
}

void Phase5Session::cancelLiquify(LayerDocument& document, VulkanContext& vk) {
    restore(document, vk, liquify_);
    liquify_.open = false;
    mesh_.resetDeform();
}

bool Phase5Session::beginFilter(LayerDocument& document, VulkanContext& vk) {
    return capture(document, vk, filter_);
}

bool Phase5Session::previewFilter(LayerDocument& document, VulkanContext& vk, const FilterRequest& request) {
    if (!filter_.open) return false;
    if (!restore(document, vk, filter_)) return false;
    bindSelection(document);
    const uint32_t layer = filter_.layerId;
    if (request.kind == 1u) {
        std::vector<TileCoord> dest = filter_.coords;
        std::vector<uint8_t> originals = filter_.bytes;
        if (request.blurRadius > 0.5f) {
            const std::vector<TileCoord> base = dest;
            for (TileCoord coord : base) {
                for (int ty = -1; ty <= 1; ++ty) {
                    for (int tx = -1; tx <= 1; ++tx) {
                        TileCoord n{coord.tx + tx, coord.ty + ty};
                        if (n.tx < 0 || n.ty < 0) continue;
                        if (containsCoord(dest, n)) continue;
                        dest.push_back(n);
                        originals.insert(originals.end(), TILE_BYTE_SIZE, 0);
                        filter_.created.push_back(n);
                    }
                }
            }
        }
        if (dest.empty()) return true;
        if (!document.uploadTiles(vk, layer, dest, originals.data())) return false;
        if (!document.blurReady()) return true;
        const int radius = std::clamp(static_cast<int>(std::lround(request.blurRadius)), 0, 32);
        const float sigma = std::max(request.blurRadius * 0.45f, 0.35f);
        return document.dispatchBlur(vk, layer, dest, originals.data(), radius, sigma);
    }
    if (!document.adjustmentsReady() || filter_.coords.empty()) return true;
    AdjustmentDispatch params;
    params.mode = request.kind == 2u ? 1u : (request.kind == 3u ? 2u : 0u);
    params.hueDeg = request.hueDeg;
    params.saturation = request.saturation;
    params.brightness = request.brightness;
    params.curveShadows = request.curveShadows;
    params.curveMids = request.curveMids;
    params.curveHighlights = request.curveHighlights;
    params.chromaPx = request.chromaPx;
    params.halftoneCell = request.halftoneCell;
    return document.dispatchAdjustments(vk, layer, params, filter_.coords);
}

bool Phase5Session::applyFilter(LayerDocument& document, VulkanContext& vk) {
    return commitSnap(document, vk, filter_);
}

void Phase5Session::cancelFilter(LayerDocument& document, VulkanContext& vk) {
    restore(document, vk, filter_);
    filter_.open = false;
}

bool Phase5Session::lockShape(const float* xy, int count) {
    shape = {};
    shapeLocked = false;
    if (xy == nullptr || count < 2) return false;
    std::vector<ShapePoint> points;
    points.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        points.push_back({xy[i * 2], xy[i * 2 + 1]});
    }
    shape = QuickShapeRecognizer::classify(points);
    shapeLocked = shape.kind != QuickShapeKind::None;
    return shapeLocked;
}

std::vector<ShapePoint> Phase5Session::dragShape(float x, float y, float spacing) {
    if (!shapeLocked) return {};
    shape.adjust(x, y);
    return QuickShapeRecognizer::tessellate(shape, spacing);
}

bool Phase5Session::constrain(
    float anchorX,
    float anchorY,
    float x,
    float y,
    float lockPx,
    float canvasW,
    float canvasH,
    float& outX,
    float& outY
) const {
    std::vector<ShapePoint> points;
    AssistedDrawingGuide::defaultVanishingPoints(guideMode, canvasW, canvasH, points);
    return AssistedDrawingGuide::constrain(guideMode, points, anchorX, anchorY, x, y, lockPx, outX, outY);
}

std::vector<float> Phase5Session::guideLines(float canvasW, float canvasH) const {
    const std::vector<GuideSegment> lines = AssistedDrawingGuide::grid(guideMode, canvasW, canvasH);
    std::vector<float> packed;
    packed.reserve(lines.size() * 4u);
    for (const GuideSegment& line : lines) {
        packed.push_back(line.x0);
        packed.push_back(line.y0);
        packed.push_back(line.x1);
        packed.push_back(line.y1);
    }
    return packed;
}
