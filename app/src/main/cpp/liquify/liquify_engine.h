#pragma once

// Liquify mesh. Falloff is the C2 quintic (1 - d^2)^2 * strength, with d = dist/radius.
// Vertices outside the brush AABB are skipped before the falloff test.

#include "fill/flood_fill.h"
#include "guides/quickshape_recognizer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

enum class LiquifyMode : uint32_t {
    Push = 0,
    TwirlClockwise = 1,
    TwirlCounterClockwise = 2,
    Pinch = 3,
    Expand = 4,
    Reconstruct = 5,
};

struct LiquifyVertex {
    float x = 0.f;
    float y = 0.f;
    float restX = 0.f;
    float restY = 0.f;
};

class LiquifyMeshGrid {
public:
    int cols = 0;
    int rows = 0;
    float originX = 0.f;
    float originY = 0.f;
    float cell = 16.f;
    std::vector<LiquifyVertex> verts;

    void resetMesh(float canvasW, float canvasH, float cellSize = 16.f) {
        cell = std::max(cellSize, 4.f);
        cols = std::clamp(static_cast<int>(std::ceil(canvasW / cell)) + 1, 2, 96);
        cell = canvasW / static_cast<float>(std::max(cols - 1, 1));
        rows = std::clamp(static_cast<int>(std::ceil(canvasH / cell)) + 1, 2, 96);
        originX = 0.f;
        originY = 0.f;
        verts.resize(static_cast<size_t>(cols * rows));
        for (int y = 0; y < rows; ++y) {
            for (int x = 0; x < cols; ++x) {
                LiquifyVertex& v = verts[static_cast<size_t>(y * cols + x)];
                v.restX = originX + static_cast<float>(x) * cell;
                v.restY = originY + static_cast<float>(y) * cell;
                v.x = v.restX;
                v.y = v.restY;
            }
        }
    }

    void resetDeform() {
        for (LiquifyVertex& v : verts) {
            v.x = v.restX;
            v.y = v.restY;
        }
    }

    bool empty() const { return verts.empty(); }

    void apply(
        LiquifyMode mode,
        float cx,
        float cy,
        float radius,
        float strength,
        float deltaX,
        float deltaY
    ) {
        if (verts.empty() || radius <= 0.5f) return;
        const float r = radius;
        const float minX = cx - r;
        const float maxX = cx + r;
        const float minY = cy - r;
        const float maxY = cy + r;
        const float s = std::clamp(strength, 0.f, 1.f);
        for (LiquifyVertex& v : verts) {
            if (v.x < minX || v.x > maxX || v.y < minY || v.y > maxY) continue;
            const float dx = v.x - cx;
            const float dy = v.y - cy;
            const float dist = std::sqrt(dx * dx + dy * dy);
            const float d = dist / r;
            if (d >= 1.f) continue;
            const float d2 = d * d;
            const float w = (1.f - d2) * (1.f - d2) * s;
            if (w <= 0.f) continue;
            if (mode == LiquifyMode::Push) {
                v.x += deltaX * w;
                v.y += deltaY * w;
            } else if (mode == LiquifyMode::TwirlClockwise || mode == LiquifyMode::TwirlCounterClockwise) {
                const float sign = mode == LiquifyMode::TwirlClockwise ? 1.f : -1.f;
                const float ang = sign * w * 1.15f;
                const float cs = std::cos(ang);
                const float sn = std::sin(ang);
                v.x = cx + cs * dx - sn * dy;
                v.y = cy + sn * dx + cs * dy;
            } else if (mode == LiquifyMode::Pinch) {
                v.x += (cx - v.x) * w;
                v.y += (cy - v.y) * w;
            } else if (mode == LiquifyMode::Expand) {
                v.x += (v.x - cx) * w;
                v.y += (v.y - cy) * w;
            } else if (mode == LiquifyMode::Reconstruct) {
                v.x += (v.restX - v.x) * w;
                v.y += (v.restY - v.y) * w;
            }
        }
    }

    ShapePoint sourceAt(float x, float y) const {
        if (cols < 2 || rows < 2 || cell <= 0.f) return {x, y};
        const float gx = (x - originX) / cell;
        const float gy = (y - originY) / cell;
        const int ix = std::clamp(static_cast<int>(std::floor(gx)), 0, cols - 2);
        const int iy = std::clamp(static_cast<int>(std::floor(gy)), 0, rows - 2);
        const float fx = std::clamp(gx - static_cast<float>(ix), 0.f, 1.f);
        const float fy = std::clamp(gy - static_cast<float>(iy), 0.f, 1.f);
        const LiquifyVertex& v00 = verts[static_cast<size_t>(iy * cols + ix)];
        const LiquifyVertex& v10 = verts[static_cast<size_t>(iy * cols + ix + 1)];
        const LiquifyVertex& v01 = verts[static_cast<size_t>((iy + 1) * cols + ix)];
        const LiquifyVertex& v11 = verts[static_cast<size_t>((iy + 1) * cols + ix + 1)];
        auto disp = [](const LiquifyVertex& v) {
            return ShapePoint{v.x - v.restX, v.y - v.restY};
        };
        const ShapePoint d00 = disp(v00);
        const ShapePoint d10 = disp(v10);
        const ShapePoint d01 = disp(v01);
        const ShapePoint d11 = disp(v11);
        const float dx = (d00.x * (1.f - fx) + d10.x * fx) * (1.f - fy) + (d01.x * (1.f - fx) + d11.x * fx) * fy;
        const float dy = (d00.y * (1.f - fx) + d10.y * fx) * (1.f - fy) + (d01.y * (1.f - fx) + d11.y * fx) * fy;
        return {x - dx, y - dy};
    }
};

inline float catmullComponent(float p0, float p1, float p2, float p3, float t) {
    const float t2 = t * t;
    const float t3 = t2 * t;
    return 0.5f * ((2.f * p1) +
                   (-p0 + p2) * t +
                   (2.f * p0 - 5.f * p1 + 4.f * p2 - p3) * t2 +
                   (-p0 + 3.f * p1 - 3.f * p2 + p3) * t3);
}

inline Premul sampleCatmull(const FloodTiles& image, float x, float y) {
    const int x1 = static_cast<int>(std::floor(x));
    const int y1 = static_cast<int>(std::floor(y));
    const float tx = x - static_cast<float>(x1);
    const float ty = y - static_cast<float>(y1);
    Premul rows[4];
    for (int j = -1; j <= 2; ++j) {
        Premul s[4];
        for (int i = -1; i <= 2; ++i) {
            s[i + 1] = image.load(x1 + i, y1 + j);
        }
        rows[j + 1].r = catmullComponent(s[0].r, s[1].r, s[2].r, s[3].r, tx);
        rows[j + 1].g = catmullComponent(s[0].g, s[1].g, s[2].g, s[3].g, tx);
        rows[j + 1].b = catmullComponent(s[0].b, s[1].b, s[2].b, s[3].b, tx);
        rows[j + 1].a = catmullComponent(s[0].a, s[1].a, s[2].a, s[3].a, tx);
    }
    Premul out;
    out.r = catmullComponent(rows[0].r, rows[1].r, rows[2].r, rows[3].r, ty);
    out.g = catmullComponent(rows[0].g, rows[1].g, rows[2].g, rows[3].g, ty);
    out.b = catmullComponent(rows[0].b, rows[1].b, rows[2].b, rows[3].b, ty);
    out.a = catmullComponent(rows[0].a, rows[1].a, rows[2].a, rows[3].a, ty);
    out.r = std::clamp(out.r, 0.f, 4.f);
    out.g = std::clamp(out.g, 0.f, 4.f);
    out.b = std::clamp(out.b, 0.f, 4.f);
    out.a = std::clamp(out.a, 0.f, 1.f);
    return out;
}

inline void bakeLiquifyTiles(
    const LiquifyMeshGrid& mesh,
    const FloodTiles& source,
    const SparseMaskLayer* selection,
    uint32_t canvasW,
    uint32_t canvasH,
    const std::vector<TileCoord>& dest,
    FloodTiles& baked
) {
    const bool clip = selection != nullptr && selection->active();
    for (TileCoord coord : dest) {
        for (int ly = 0; ly < static_cast<int>(TILE_SIZE); ++ly) {
            for (int lx = 0; lx < static_cast<int>(TILE_SIZE); ++lx) {
                const int x = coord.tx * static_cast<int>(TILE_SIZE) + lx;
                const int y = coord.ty * static_cast<int>(TILE_SIZE) + ly;
                if (x >= static_cast<int>(canvasW) || y >= static_cast<int>(canvasH)) continue;
                Premul sample = source.load(x, y);
                if (!clip || selection->contains(x, y)) {
                    const ShapePoint src = mesh.sourceAt(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f);
                    sample = sampleCatmull(source, src.x, src.y);
                }
                baked.store(x, y, sample);
            }
        }
    }
}
