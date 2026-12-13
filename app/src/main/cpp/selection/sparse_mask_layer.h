#pragma once

// Sparse 256x256 R8 selection mask. Empty tiles are unselected and store nothing.
// Polygon fill uses the even-odd winding rule so self-intersecting lassos stay honest.

#include "layers/tile_types.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

enum class MaskCombine : uint32_t {
    Replace = 0,
    Add = 1,
    Subtract = 2,
};

struct MaskPoint {
    float x = 0.f;
    float y = 0.f;
};

class SparseMaskLayer {
public:
    static constexpr uint32_t kMaskBytes = TILE_SIZE * TILE_SIZE;

    void clear() {
        tiles_.clear();
        segments_.clear();
        selectedCount_ = 0;
    }

    bool active() const { return selectedCount_ > 0; }
    uint32_t selectedCount() const { return selectedCount_; }

    bool contains(int x, int y) const {
        if (x < 0 || y < 0) return false;
        const int tx = x / static_cast<int>(TILE_SIZE);
        const int ty = y / static_cast<int>(TILE_SIZE);
        const uint8_t* tile = tileData({tx, ty});
        if (tile == nullptr) return false;
        const int lx = x - tx * static_cast<int>(TILE_SIZE);
        const int ly = y - ty * static_cast<int>(TILE_SIZE);
        return tile[static_cast<size_t>(ly) * TILE_SIZE + static_cast<size_t>(lx)] != 0;
    }

    bool tileIntersects(TileCoord coord) const {
        const uint8_t* tile = tileData(coord);
        if (tile == nullptr) return false;
        for (uint32_t i = 0; i < kMaskBytes; ++i) {
            if (tile[i] != 0) return true;
        }
        return false;
    }

    const uint8_t* tileData(TileCoord coord) const {
        auto it = tiles_.find(coord);
        return it == tiles_.end() ? nullptr : it->second.data();
    }

    const std::vector<float>& segments() const { return segments_; }

    void invert(uint32_t canvasW, uint32_t canvasH) {
        if (canvasW == 0 || canvasH == 0) {
            clear();
            return;
        }
        const int tilesX = static_cast<int>((canvasW + TILE_SIZE - 1u) / TILE_SIZE);
        const int tilesY = static_cast<int>((canvasH + TILE_SIZE - 1u) / TILE_SIZE);
        std::unordered_map<TileCoord, std::vector<uint8_t>, TileCoordHash> next;
        uint32_t count = 0;
        for (int ty = 0; ty < tilesY; ++ty) {
            for (int tx = 0; tx < tilesX; ++tx) {
                std::vector<uint8_t> tile(kMaskBytes, 0);
                const uint8_t* prev = tileData({tx, ty});
                const int x0 = tx * static_cast<int>(TILE_SIZE);
                const int y0 = ty * static_cast<int>(TILE_SIZE);
                bool any = false;
                for (int ly = 0; ly < static_cast<int>(TILE_SIZE); ++ly) {
                    const int y = y0 + ly;
                    if (y >= static_cast<int>(canvasH)) break;
                    for (int lx = 0; lx < static_cast<int>(TILE_SIZE); ++lx) {
                        const int x = x0 + lx;
                        if (x >= static_cast<int>(canvasW)) break;
                        const size_t i = static_cast<size_t>(ly) * TILE_SIZE + static_cast<size_t>(lx);
                        const bool was = prev != nullptr && prev[i] != 0;
                        if (!was) {
                            tile[i] = 255;
                            any = true;
                            ++count;
                        }
                    }
                }
                if (any) next[{tx, ty}] = std::move(tile);
            }
        }
        tiles_ = std::move(next);
        selectedCount_ = count;
        rebuildSegments(canvasW, canvasH);
    }

    void rasterizeRect(float x0, float y0, float x1, float y1, MaskCombine op, uint32_t canvasW, uint32_t canvasH) {
        if (canvasW == 0 || canvasH == 0) return;
        float minX = std::min(x0, x1);
        float maxX = std::max(x0, x1);
        float minY = std::min(y0, y1);
        float maxY = std::max(y0, y1);
        std::vector<MaskPoint> poly = {
            {minX, minY}, {maxX, minY}, {maxX, maxY}, {minX, maxY},
        };
        rasterizePolygon(poly, op, canvasW, canvasH);
    }

    void rasterizePolygon(const std::vector<MaskPoint>& points, MaskCombine op, uint32_t canvasW, uint32_t canvasH) {
        if (canvasW == 0 || canvasH == 0 || points.size() < 3) return;
        float minX = points[0].x;
        float maxX = points[0].x;
        float minY = points[0].y;
        float maxY = points[0].y;
        for (const MaskPoint& p : points) {
            minX = std::min(minX, p.x);
            maxX = std::max(maxX, p.x);
            minY = std::min(minY, p.y);
            maxY = std::max(maxY, p.y);
        }
        minX = std::max(minX, 0.f);
        minY = std::max(minY, 0.f);
        maxX = std::min(maxX, static_cast<float>(canvasW));
        maxY = std::min(maxY, static_cast<float>(canvasH));
        if (maxX <= minX || maxY <= minY) {
            if (op == MaskCombine::Replace) clear();
            return;
        }

        std::unordered_map<TileCoord, std::vector<uint8_t>, TileCoordHash> shape;
        const int yStart = std::clamp(static_cast<int>(std::floor(minY)), 0, static_cast<int>(canvasH) - 1);
        const int yEnd = std::clamp(static_cast<int>(std::ceil(maxY)), 0, static_cast<int>(canvasH));
        const int xMinBound = std::clamp(static_cast<int>(std::floor(minX)), 0, static_cast<int>(canvasW) - 1);
        const int xMaxBound = std::clamp(static_cast<int>(std::ceil(maxX)), 0, static_cast<int>(canvasW));
        std::vector<float> hits;
        hits.reserve(points.size());
        for (int y = yStart; y < yEnd; ++y) {
            const float scanY = static_cast<float>(y) + 0.5f;
            hits.clear();
            for (size_t i = 0; i < points.size(); ++i) {
                const MaskPoint& a = points[i];
                const MaskPoint& b = points[(i + 1) % points.size()];
                const bool crosses = (a.y > scanY) != (b.y > scanY);
                if (!crosses) continue;
                const float dy = b.y - a.y;
                if (std::fabs(dy) < 1e-8f) continue;
                const float t = (scanY - a.y) / dy;
                hits.push_back(a.x + t * (b.x - a.x));
            }
            if (hits.size() < 2) continue;
            std::sort(hits.begin(), hits.end());
            for (size_t i = 0; i + 1 < hits.size(); i += 2) {
                int x0 = std::max(static_cast<int>(std::ceil(hits[i] - 1e-4f)), xMinBound);
                int x1 = std::min(static_cast<int>(std::floor(hits[i + 1] - 1e-4f)), xMaxBound - 1);
                for (int x = x0; x <= x1; ++x) {
                    setShapePixel(shape, x, y);
                }
            }
        }
        combine(shape, op, canvasW, canvasH);
    }

private:
    static void setShapePixel(std::unordered_map<TileCoord, std::vector<uint8_t>, TileCoordHash>& shape, int x, int y) {
        const int tx = x / static_cast<int>(TILE_SIZE);
        const int ty = y / static_cast<int>(TILE_SIZE);
        TileCoord coord{tx, ty};
        auto it = shape.find(coord);
        if (it == shape.end()) {
            it = shape.emplace(coord, std::vector<uint8_t>(kMaskBytes, 0)).first;
        }
        const int lx = x - tx * static_cast<int>(TILE_SIZE);
        const int ly = y - ty * static_cast<int>(TILE_SIZE);
        it->second[static_cast<size_t>(ly) * TILE_SIZE + static_cast<size_t>(lx)] = 255;
    }

    void combine(
        const std::unordered_map<TileCoord, std::vector<uint8_t>, TileCoordHash>& shape,
        MaskCombine op,
        uint32_t canvasW,
        uint32_t canvasH
    ) {
        if (op == MaskCombine::Replace) {
            tiles_.clear();
            selectedCount_ = 0;
        }
        auto touch = [&](TileCoord coord) {
            if (tiles_.find(coord) == tiles_.end() && shape.find(coord) != shape.end() && op != MaskCombine::Subtract) {
                tiles_.emplace(coord, std::vector<uint8_t>(kMaskBytes, 0));
            }
        };
        if (op == MaskCombine::Replace || op == MaskCombine::Add) {
            for (const auto& entry : shape) touch(entry.first);
        }
        std::vector<TileCoord> drop;
        for (auto& entry : tiles_) {
            const auto shapeIt = shape.find(entry.first);
            const uint8_t* src = shapeIt == shape.end() ? nullptr : shapeIt->second.data();
            if (op == MaskCombine::Subtract && src == nullptr) continue;
            if ((op == MaskCombine::Replace || op == MaskCombine::Add) && src == nullptr) continue;
            bool any = false;
            for (uint32_t i = 0; i < kMaskBytes; ++i) {
                const bool have = entry.second[i] != 0;
                const bool neu = src != nullptr && src[i] != 0;
                bool keep = have;
                if (op == MaskCombine::Replace || op == MaskCombine::Add) keep = have || neu;
                else if (op == MaskCombine::Subtract) keep = have && !neu;
                entry.second[i] = keep ? 255 : 0;
                any = any || keep;
            }
            if (!any) drop.push_back(entry.first);
        }
        for (TileCoord coord : drop) tiles_.erase(coord);
        recount();
        rebuildSegments(canvasW, canvasH);
    }

    void recount() {
        selectedCount_ = 0;
        for (const auto& entry : tiles_) {
            for (uint8_t v : entry.second) {
                if (v != 0) ++selectedCount_;
            }
        }
    }

    void rebuildSegments(uint32_t canvasW, uint32_t canvasH) {
        segments_.clear();
        if (selectedCount_ == 0 || canvasW == 0 || canvasH == 0) return;
        const int w = static_cast<int>(canvasW);
        const int h = static_cast<int>(canvasH);
        auto emitH = [&](int x0, int x1, float y) {
            segments_.push_back(static_cast<float>(x0));
            segments_.push_back(y);
            segments_.push_back(static_cast<float>(x1));
            segments_.push_back(y);
        };
        auto emitV = [&](float x, int y0, int y1) {
            segments_.push_back(x);
            segments_.push_back(static_cast<float>(y0));
            segments_.push_back(x);
            segments_.push_back(static_cast<float>(y1));
        };
        for (int y = 0; y <= h; ++y) {
            int run = -1;
            for (int x = 0; x < w; ++x) {
                const bool boundary = contains(x, y) != contains(x, y - 1);
                if (boundary && run < 0) run = x;
                if (!boundary && run >= 0) {
                    emitH(run, x, static_cast<float>(y));
                    run = -1;
                }
            }
            if (run >= 0) emitH(run, w, static_cast<float>(y));
        }
        for (int x = 0; x <= w; ++x) {
            int run = -1;
            for (int y = 0; y < h; ++y) {
                const bool boundary = contains(x, y) != contains(x - 1, y);
                if (boundary && run < 0) run = y;
                if (!boundary && run >= 0) {
                    emitV(static_cast<float>(x), run, y);
                    run = -1;
                }
            }
            if (run >= 0) emitV(static_cast<float>(x), run, h);
        }
    }

    std::unordered_map<TileCoord, std::vector<uint8_t>, TileCoordHash> tiles_;
    std::vector<float> segments_;
    uint32_t selectedCount_ = 0;
};
