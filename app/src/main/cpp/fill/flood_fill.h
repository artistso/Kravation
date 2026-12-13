#pragma once

// Multi-tile scanline flood fill. Runs on the GL thread (off the UI thread).
// Match is a perceptual Euclidean distance in linear premultiplied RGBA.
// A 1px dilation then tucks the fill under anti-aliased fringes (alpha < 1).

#include "layers/tile_types.h"
#include "selection/sparse_mask_layer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

struct FloodTiles {
    std::unordered_map<TileCoord, std::vector<uint8_t>, TileCoordHash> tiles;

    Premul load(int x, int y) const {
        if (x < 0 || y < 0) return {};
        const int tx = x / static_cast<int>(TILE_SIZE);
        const int ty = y / static_cast<int>(TILE_SIZE);
        auto it = tiles.find({tx, ty});
        if (it == tiles.end() || it->second.size() < TILE_BYTE_SIZE) return {};
        const int lx = x - tx * static_cast<int>(TILE_SIZE);
        const int ly = y - ty * static_cast<int>(TILE_SIZE);
        const uint8_t* p = it->second.data() + (static_cast<size_t>(ly) * TILE_SIZE + static_cast<size_t>(lx)) * 8u;
        uint16_t h[4];
        std::memcpy(h, p, sizeof(h));
        return {halfToFloat(h[0]), halfToFloat(h[1]), halfToFloat(h[2]), halfToFloat(h[3])};
    }

    void store(int x, int y, Premul c) {
        if (x < 0 || y < 0) return;
        const int tx = x / static_cast<int>(TILE_SIZE);
        const int ty = y / static_cast<int>(TILE_SIZE);
        TileCoord coord{tx, ty};
        auto it = tiles.find(coord);
        if (it == tiles.end()) {
            it = tiles.emplace(coord, std::vector<uint8_t>(TILE_BYTE_SIZE, 0)).first;
        }
        const int lx = x - tx * static_cast<int>(TILE_SIZE);
        const int ly = y - ty * static_cast<int>(TILE_SIZE);
        uint8_t* p = it->second.data() + (static_cast<size_t>(ly) * TILE_SIZE + static_cast<size_t>(lx)) * 8u;
        const uint16_t h[4] = {floatToHalf(c.r), floatToHalf(c.g), floatToHalf(c.b), floatToHalf(c.a)};
        std::memcpy(p, h, sizeof(h));
    }
};

inline float clampThreshold(float threshold) {
    return std::clamp(threshold, 0.01f, 0.95f);
}

// Red-mean style distance on linear premultiplied RGBA, normalized to ~[0, 1].
inline float perceptualLinearDistance(Premul a, Premul b) {
    const float dr = a.r - b.r;
    const float dg = a.g - b.g;
    const float db = a.b - b.b;
    const float da = a.a - b.a;
    const float rBar = std::clamp((a.r + b.r) * 0.5f, 0.f, 1.f);
    const float dist2 = (2.f + rBar) * dr * dr + 4.f * dg * dg + (3.f - rBar) * db * db + da * da;
    return std::sqrt(std::max(dist2, 0.f)) / std::sqrt(11.f);
}

struct FloodFillOutput {
    std::vector<TileCoord> coords;
    std::vector<uint8_t> bytes;
};

inline FloodFillOutput floodFillScanline(
    const FloodTiles& source,
    uint32_t canvasW,
    uint32_t canvasH,
    int seedX,
    int seedY,
    Premul fill,
    float threshold,
    const SparseMaskLayer* selection
) {
    FloodFillOutput out;
    if (canvasW == 0 || canvasH == 0) return out;
    if (seedX < 0 || seedY < 0 || seedX >= static_cast<int>(canvasW) || seedY >= static_cast<int>(canvasH)) {
        return out;
    }
    const float limit = clampThreshold(threshold);
    const bool clip = selection != nullptr && selection->active();
    if (clip && !selection->contains(seedX, seedY)) return out;

    const Premul seed = source.load(seedX, seedY);
    auto match = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= static_cast<int>(canvasW) || y >= static_cast<int>(canvasH)) return false;
        if (clip && !selection->contains(x, y)) return false;
        return perceptualLinearDistance(seed, source.load(x, y)) <= limit;
    };
    if (!match(seedX, seedY)) return out;

    FloodTiles visited;
    auto seen = [&](int x, int y) {
        return visited.load(x, y).a > 0.5f;
    };
    auto mark = [&](int x, int y) {
        visited.store(x, y, {1.f, 1.f, 1.f, 1.f});
    };

    struct Node { int x; int y; };
    std::vector<Node> stack;
    stack.push_back({seedX, seedY});
    while (!stack.empty()) {
        const Node node = stack.back();
        stack.pop_back();
        if (!match(node.x, node.y) || seen(node.x, node.y)) continue;
        int left = node.x;
        while (match(left - 1, node.y) && !seen(left - 1, node.y)) --left;
        bool up = false;
        bool down = false;
        for (int x = left; x < static_cast<int>(canvasW); ++x) {
            if (!match(x, node.y) || seen(x, node.y)) break;
            mark(x, node.y);
            if (node.y > 0) {
                const bool open = match(x, node.y - 1) && !seen(x, node.y - 1);
                if (!up && open) {
                    stack.push_back({x, node.y - 1});
                    up = true;
                } else if (up && !open) {
                    up = false;
                }
            }
            if (node.y + 1 < static_cast<int>(canvasH)) {
                const bool open = match(x, node.y + 1) && !seen(x, node.y + 1);
                if (!down && open) {
                    stack.push_back({x, node.y + 1});
                    down = true;
                } else if (down && !open) {
                    down = false;
                }
            }
        }
    }

    // One-pixel dilation into anti-aliased fringes. Opaque pixels stay put.
    std::vector<std::pair<int, int>> fringe;
    for (const auto& entry : visited.tiles) {
        const int x0 = entry.first.tx * static_cast<int>(TILE_SIZE);
        const int y0 = entry.first.ty * static_cast<int>(TILE_SIZE);
        for (int ly = 0; ly < static_cast<int>(TILE_SIZE); ++ly) {
            for (int lx = 0; lx < static_cast<int>(TILE_SIZE); ++lx) {
                const size_t pi = (static_cast<size_t>(ly) * TILE_SIZE + static_cast<size_t>(lx)) * 8u;
                uint16_t alphaHalf = 0;
                std::memcpy(&alphaHalf, entry.second.data() + pi + 6u, sizeof(alphaHalf));
                if (halfToFloat(alphaHalf) < 0.5f) continue;
                const int x = x0 + lx;
                const int y = y0 + ly;
                const int nbs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
                for (const auto& nb : nbs) {
                    const int nx = x + nb[0];
                    const int ny = y + nb[1];
                    if (nx < 0 || ny < 0 || nx >= static_cast<int>(canvasW) || ny >= static_cast<int>(canvasH)) continue;
                    if (seen(nx, ny)) continue;
                    if (clip && !selection->contains(nx, ny)) continue;
                    const Premul dst = source.load(nx, ny);
                    if (dst.a < 1.f - 1e-3f) fringe.emplace_back(nx, ny);
                }
            }
        }
    }
    for (const auto& px : fringe) mark(px.first, px.second);

    FloodTiles filled = source;
    std::unordered_map<TileCoord, bool, TileCoordHash> touched;
    for (const auto& entry : visited.tiles) {
        const int x0 = entry.first.tx * static_cast<int>(TILE_SIZE);
        const int y0 = entry.first.ty * static_cast<int>(TILE_SIZE);
        bool any = false;
        for (int ly = 0; ly < static_cast<int>(TILE_SIZE); ++ly) {
            for (int lx = 0; lx < static_cast<int>(TILE_SIZE); ++lx) {
                const size_t pi = (static_cast<size_t>(ly) * TILE_SIZE + static_cast<size_t>(lx)) * 8u;
                uint16_t alpha = 0;
                std::memcpy(&alpha, entry.second.data() + pi + 6u, sizeof(alpha));
                if (halfToFloat(alpha) < 0.5f) continue;
                const int x = x0 + lx;
                const int y = y0 + ly;
                if (x >= static_cast<int>(canvasW) || y >= static_cast<int>(canvasH)) continue;
                filled.store(x, y, fill);
                any = true;
            }
        }
        if (any) touched[entry.first] = true;
    }

    for (const auto& entry : touched) {
        auto it = filled.tiles.find(entry.first);
        if (it == filled.tiles.end()) continue;
        out.coords.push_back(entry.first);
        out.bytes.insert(out.bytes.end(), it->second.begin(), it->second.end());
    }
    return out;
}
