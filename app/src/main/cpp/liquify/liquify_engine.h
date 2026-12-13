#pragma once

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
    Reconstruct = 5 // Restores displaced vertices back toward restPos
};

struct LiquifyVertex {
    float restX = 0.0f;    // Original canvas coordinates (immutable during session)
    float restY = 0.0f;
    float currentX = 0.0f; // Displaced canvas coordinates
    float currentY = 0.0f;
};

class LiquifyMeshGrid {
public:
    uint32_t cols = 0;
    uint32_t rows = 0;
    float boundsMinX = 0.0f;
    float boundsMinY = 0.0f;
    float boundsWidth = 0.0f;
    float boundsHeight = 0.0f;
    float cellWidth = 16.0f;
    float cellHeight = 16.0f;
    std::vector<LiquifyVertex> vertices;
    std::vector<uint32_t> indices;

    void initialize(float minX, float minY, float width, float height, float gridSpacingPx = 24.0f) {
        boundsMinX = minX;
        boundsMinY = minY;
        boundsWidth = std::max(width, 1.0f);
        boundsHeight = std::max(height, 1.0f);

        // Cap grid resolution at 96x96 so per-stroke updates stay < 0.05ms and GPU upload is ~72KB.
        const float effectiveSpacing = std::max(
            gridSpacingPx,
            std::max(boundsWidth, boundsHeight) / 95.0f
        );
        cols = std::clamp(static_cast<uint32_t>(std::ceil(boundsWidth / effectiveSpacing)) + 1u, 2u, 96u);
        rows = std::clamp(static_cast<uint32_t>(std::ceil(boundsHeight / effectiveSpacing)) + 1u, 2u, 96u);
        cellWidth = boundsWidth / static_cast<float>(cols - 1);
        cellHeight = boundsHeight / static_cast<float>(rows - 1);

        vertices.resize(static_cast<size_t>(cols) * rows);
        for (uint32_t r = 0; r < rows; ++r) {
            for (uint32_t c = 0; c < cols; ++c) {
                const float x = boundsMinX + static_cast<float>(c) * cellWidth;
                const float y = boundsMinY + static_cast<float>(r) * cellHeight;
                vertices[static_cast<size_t>(r) * cols + c] = {x, y, x, y};
            }
        }

        indices.clear();
        indices.reserve(static_cast<size_t>(cols - 1) * (rows - 1) * 6u);
        for (uint32_t r = 0; r < rows - 1; ++r) {
            for (uint32_t c = 0; c < cols - 1; ++c) {
                const uint32_t i0 = r * cols + c;
                const uint32_t i1 = i0 + 1;
                const uint32_t i2 = i0 + cols;
                const uint32_t i3 = i2 + 1;
                indices.insert(indices.end(), {i0, i2, i1, i1, i2, i3});
            }
        }
    }

    void reset() {
        for (auto& v : vertices) {
            v.currentX = v.restX;
            v.currentY = v.restY;
        }
    }

    bool hasDisplacement() const {
        for (const auto& v : vertices) {
            if (std::abs(v.currentX - v.restX) > 1e-3f || std::abs(v.currentY - v.restY) > 1e-3f) {
                return true;
            }
        }
        return false;
    }

    // Apply brush stroke impulse across vertices within `radius` of (brushX, brushY).
    void applyBrushStep(
        LiquifyMode mode,
        float brushX,
        float brushY,
        float deltaX,
        float deltaY,
        float radius,
        float strength,
        float distortion = 0.0f
    ) {
        if (cols < 2 || rows < 2 || radius < 1.0f || strength <= 1e-4f) return;
        const float radSq = radius * radius;
        const float clampedStrength = std::clamp(strength, 0.0f, 1.0f);
        const float clampedDist = std::clamp(distortion, 0.0f, 1.0f);

        // Expand spatial cull slightly to catch vertices already displaced into the brush circle.
        const float searchRad = radius * 1.5f;
        const int32_t cMin = std::max(0, static_cast<int32_t>((brushX - searchRad - boundsMinX) / cellWidth));
        const int32_t cMax = std::min(static_cast<int32_t>(cols) - 1, static_cast<int32_t>((brushX + searchRad - boundsMinX) / cellWidth) + 1);
        const int32_t rMin = std::max(0, static_cast<int32_t>((brushY - searchRad - boundsMinY) / cellHeight));
        const int32_t rMax = std::min(static_cast<int32_t>(rows) - 1, static_cast<int32_t>((brushY + searchRad - boundsMinY) / cellHeight) + 1);

        for (int32_t r = rMin; r <= rMax; ++r) {
            for (int32_t c = cMin; c <= cMax; ++c) {
                LiquifyVertex& v = vertices[static_cast<size_t>(r) * cols + static_cast<size_t>(c)];
                const float vx = v.currentX - brushX;
                const float vy = v.currentY - brushY;
                const float distSq = vx * vx + vy * vy;
                if (distSq >= radSq) continue;

                const float dist = std::sqrt(distSq);
                const float normDist = dist / radius;
                const float oneMinusSq = 1.0f - normDist * normDist;
                const float falloff = oneMinusSq * oneMinusSq * clampedStrength;

                switch (mode) {
                    case LiquifyMode::Push:
                        v.currentX += deltaX * falloff;
                        v.currentY += deltaY * falloff;
                        break;
                    case LiquifyMode::TwirlClockwise:
                    case LiquifyMode::TwirlCounterClockwise: {
                        if (distSq < 1e-6f) break;
                        const float dir = (mode == LiquifyMode::TwirlClockwise) ? 1.0f : -1.0f;
                        const float angle = dir * falloff * 0.18f;
                        const float cosA = std::cos(angle);
                        const float sinA = std::sin(angle);
                        v.currentX = brushX + (vx * cosA - vy * sinA);
                        v.currentY = brushY + (vx * sinA + vy * cosA);
                        break;
                    }
                    case LiquifyMode::Pinch:
                        v.currentX -= vx * falloff * 0.15f;
                        v.currentY -= vy * falloff * 0.15f;
                        break;
                    case LiquifyMode::Expand:
                        v.currentX += vx * falloff * 0.15f;
                        v.currentY += vy * falloff * 0.15f;
                        break;
                    case LiquifyMode::Reconstruct:
                        v.currentX += (v.restX - v.currentX) * falloff * 0.28f;
                        v.currentY += (v.restY - v.currentY) * falloff * 0.28f;
                        break;
                }

                if (clampedDist > 1e-3f && mode != LiquifyMode::Reconstruct) {
                    // Deterministic organic turbulence noise.
                    const float h1 = std::sin(v.restX * 0.123f + v.restY * 0.317f + brushX * 0.07f);
                    const float h2 = std::cos(v.restX * 0.271f - v.restY * 0.159f + brushY * 0.07f);
                    const float jitter = falloff * clampedDist * (radius * 0.06f);
                    v.currentX += h1 * jitter;
                    v.currentY += h2 * jitter;
                }
            }
        }
    }

    // Packs forward displacement (current - rest) as RG32F (2 floats per vertex) for GPU upload.
    void packDisplacementRg32f(std::vector<float>& outRg) const {
        outRg.resize(vertices.size() * 2u);
        for (size_t i = 0; i < vertices.size(); ++i) {
            outRg[i * 2u] = vertices[i].currentX - vertices[i].restX;
            outRg[i * 2u + 1u] = vertices[i].currentY - vertices[i].restY;
        }
    }
};
