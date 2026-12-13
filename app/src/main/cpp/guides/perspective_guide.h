#pragma once

// 1/2/3-point perspective and orthographic guides.
// Assisted drawing locks a stroke onto the closest vanishing-point ray
// after the pointer has travelled the lock distance (18px at 1x).

#include "guides/quickshape_recognizer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

enum class GuideMode : uint32_t {
    Off = 0,
    OnePoint = 1,
    TwoPoint = 2,
    ThreePoint = 3,
    Orthographic = 4,
};

struct GuideSegment {
    float x0 = 0.f;
    float y0 = 0.f;
    float x1 = 0.f;
    float y1 = 0.f;
};

class AssistedDrawingGuide {
public:
    static constexpr float kDefaultLockPx = 18.f;

    static void defaultVanishingPoints(GuideMode mode, float canvasW, float canvasH, std::vector<ShapePoint>& out) {
        out.clear();
        if (canvasW < 1.f || canvasH < 1.f) return;
        if (mode == GuideMode::OnePoint) {
            out.push_back({canvasW * 0.5f, canvasH * 0.46f});
        } else if (mode == GuideMode::TwoPoint) {
            out.push_back({canvasW * 0.12f, canvasH * 0.46f});
            out.push_back({canvasW * 0.88f, canvasH * 0.46f});
        } else if (mode == GuideMode::ThreePoint) {
            out.push_back({canvasW * 0.16f, canvasH * 0.58f});
            out.push_back({canvasW * 0.84f, canvasH * 0.58f});
            out.push_back({canvasW * 0.5f, canvasH * 0.06f});
        }
    }

    static bool constrain(
        GuideMode mode,
        const std::vector<ShapePoint>& vanishing,
        float anchorX,
        float anchorY,
        float x,
        float y,
        float lockPx,
        float& outX,
        float& outY
    ) {
        outX = x;
        outY = y;
        if (mode == GuideMode::Off) return false;
        const float dx = x - anchorX;
        const float dy = y - anchorY;
        const float travelled = std::sqrt(dx * dx + dy * dy);
        if (travelled < std::max(lockPx, 0.f)) return false;

        float bestDist = 1e12f;
        float bestX = x;
        float bestY = y;
        auto considerLine = [&](float dirX, float dirY) {
            const float len = std::sqrt(dirX * dirX + dirY * dirY);
            if (len < 1e-4f) return;
            dirX /= len;
            dirY /= len;
            const float t = dx * dirX + dy * dirY;
            const float px = anchorX + dirX * t;
            const float py = anchorY + dirY * t;
            const float ex = x - px;
            const float ey = y - py;
            const float d = ex * ex + ey * ey;
            if (d < bestDist) {
                bestDist = d;
                bestX = px;
                bestY = py;
            }
        };

        if (mode == GuideMode::Orthographic || vanishing.empty()) {
            considerLine(1.f, 0.f);
            considerLine(0.f, 1.f);
        } else {
            for (const ShapePoint& vp : vanishing) {
                considerLine(vp.x - anchorX, vp.y - anchorY);
            }
        }
        outX = bestX;
        outY = bestY;
        return true;
    }

    static std::vector<GuideSegment> grid(GuideMode mode, float canvasW, float canvasH) {
        std::vector<ShapePoint> vps;
        defaultVanishingPoints(mode, canvasW, canvasH, vps);
        return gridWithPoints(mode, canvasW, canvasH, vps);
    }

    static std::vector<GuideSegment> gridWithPoints(
        GuideMode mode,
        float canvasW,
        float canvasH,
        const std::vector<ShapePoint>& vanishing
    ) {
        std::vector<GuideSegment> lines;
        if (canvasW < 1.f || canvasH < 1.f || mode == GuideMode::Off) return lines;
        if (mode == GuideMode::Orthographic || vanishing.empty()) {
            const float step = 64.f;
            for (float x = step; x < canvasW; x += step) {
                lines.push_back({x, 0.f, x, canvasH});
            }
            for (float y = step; y < canvasH; y += step) {
                lines.push_back({0.f, y, canvasW, y});
            }
            return lines;
        }
        for (const ShapePoint& vp : vanishing) {
            const int rays = 16;
            for (int i = 0; i < rays; ++i) {
                const float ang = (static_cast<float>(i) / static_cast<float>(rays)) * 6.2831853f;
                const float dx = std::cos(ang);
                const float dy = std::sin(ang);
                GuideSegment seg;
                if (clipRay(vp.x, vp.y, dx, dy, canvasW, canvasH, seg)) {
                    lines.push_back(seg);
                }
            }
        }
        return lines;
    }

private:
    static bool clipRay(float x, float y, float dx, float dy, float w, float h, GuideSegment& seg) {
        float t0 = 0.f;
        float t1 = 1e6f;
        auto clip = [&](float p, float q) {
            if (std::fabs(p) < 1e-8f) return q >= 0.f;
            const float r = q / p;
            if (p < 0.f) {
                if (r > t1) return false;
                if (r > t0) t0 = r;
            } else {
                if (r < t0) return false;
                if (r < t1) t1 = r;
            }
            return true;
        };
        if (!clip(-dx, x)) return false;
        if (!clip(dx, w - x)) return false;
        if (!clip(-dy, y)) return false;
        if (!clip(dy, h - y)) return false;
        if (t1 < t0) return false;
        seg.x0 = x + dx * t0;
        seg.y0 = y + dy * t0;
        seg.x1 = x + dx * t1;
        seg.y1 = y + dy * t1;
        return true;
    }
};
