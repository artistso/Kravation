#pragma once

#include "brush/brush_spline.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

enum class QuickShapeType : uint32_t {
    None = 0,
    Line = 1,
    Arc = 2,
    Ellipse = 3,
    Triangle = 4,
    Quad = 5
};

struct QuickShapeResult {
    QuickShapeType type = QuickShapeType::None;
    // Control handles in canvas coordinates (editable while stylus stays down).
    std::vector<RawStylusPoint> controlNodes;
    // Ellipse / Arc parameters in canvas coordinates.
    float centerX = 0.0f;
    float centerY = 0.0f;
    float radiusX = 0.0f;
    float radiusY = 0.0f;
    float rotationRad = 0.0f;
    float arcStartRad = 0.0f;
    float arcSweepRad = 0.0f;
    float avgPressure = 0.5f;
};

class QuickShapeRecognizer {
private:
    static constexpr float kPi = 3.14159265358979323846f;
    static constexpr float kTwoPi = 6.28318530717958647692f;

    // Ramer-Douglas-Peucker polyline simplification to extract polygon corners.
    static void rdpSimplify(
        const std::vector<RawStylusPoint>& pts,
        size_t startIdx,
        size_t endIdx,
        float epsilon,
        std::vector<RawStylusPoint>& outCorners
    ) {
        if (endIdx <= startIdx + 1) return;
        float maxDist = 0.0f;
        size_t index = startIdx;
        const float ax = pts[startIdx].x;
        const float ay = pts[startIdx].y;
        const float bx = pts[endIdx].x;
        const float by = pts[endIdx].y;
        const float dx = bx - ax;
        const float dy = by - ay;
        const float lenSq = dx * dx + dy * dy;

        for (size_t i = startIdx + 1; i < endIdx; ++i) {
            const float t = (lenSq > 1e-6f)
                ? std::clamp(((pts[i].x - ax) * dx + (pts[i].y - ay) * dy) / lenSq, 0.0f, 1.0f)
                : 0.0f;
            const float projX = ax + t * dx;
            const float projY = ay + t * dy;
            const float dist = std::hypot(pts[i].x - projX, pts[i].y - projY);
            if (dist > maxDist) {
                maxDist = dist;
                index = i;
            }
        }
        if (maxDist > epsilon) {
            rdpSimplify(pts, startIdx, index, epsilon, outCorners);
            outCorners.push_back(pts[index]);
            rdpSimplify(pts, index, endIdx, epsilon, outCorners);
        }
    }

    static bool tryFitCircularArc(
        const std::vector<RawStylusPoint>& rawPts,
        float diag,
        QuickShapeResult& out
    ) {
        if (rawPts.size() < 8) return false;
        const RawStylusPoint& a = rawPts.front();
        const RawStylusPoint& b = rawPts[rawPts.size() / 2];
        const RawStylusPoint& c = rawPts.back();

        const float d = 2.0f * (a.x * (b.y - c.y) + b.x * (c.y - a.y) + c.x * (a.y - b.y));
        if (std::abs(d) < 1e-3f) return false;

        const float a2 = a.x * a.x + a.y * a.y;
        const float b2 = b.x * b.x + b.y * b.y;
        const float c2 = c.x * c.x + c.y * c.y;

        const float ux = (a2 * (b.y - c.y) + b2 * (c.y - a.y) + c2 * (a.y - b.y)) / d;
        const float uy = (a2 * (c.x - b.x) + b2 * (a.x - c.x) + c2 * (b.x - a.x)) / d;
        const float r = std::hypot(a.x - ux, a.y - uy);
        if (!std::isfinite(r) || r < 12.0f || r > diag * 10.0f) return false;

        float maxErr = 0.0f;
        for (const auto& p : rawPts) {
            const float err = std::abs(std::hypot(p.x - ux, p.y - uy) - r);
            maxErr = std::max(maxErr, err);
        }
        if (maxErr > std::max(10.0f, diag * 0.09f)) return false;

        const float angA = std::atan2(a.y - uy, a.x - ux);
        const float angB = std::atan2(b.y - uy, b.x - ux);
        const float angC = std::atan2(c.y - uy, c.x - ux);

        auto normPos = [](float ang) {
            float v = std::fmod(ang, kTwoPi);
            return v < 0.0f ? v + kTwoPi : v;
        };
        const float sweepCCW = normPos(angC - angA);
        const float midCCW = normPos(angB - angA);
        float sweep = (midCCW <= sweepCCW) ? sweepCCW : -(kTwoPi - sweepCCW);
        if (std::abs(sweep) < 0.12f || std::abs(sweep) > kTwoPi - 0.12f) return false;

        out.type = QuickShapeType::Arc;
        out.centerX = ux;
        out.centerY = uy;
        out.radiusX = r;
        out.radiusY = r;
        out.rotationRad = 0.0f;
        out.arcStartRad = angA;
        out.arcSweepRad = sweep;
        out.controlNodes = {a, b, c};
        return true;
    }

    static void appendSegmentStamps(
        const RawStylusPoint& p0,
        const RawStylusPoint& p1,
        const BrushPreset& preset,
        float avgPressure,
        float& remainder,
        std::vector<BrushStampInstance>& outStamps
    ) {
        const float dx = p1.x - p0.x;
        const float dy = p1.y - p0.y;
        const float len = std::hypot(dx, dy);
        if (len < 1e-4f) return;

        const float angle = preset.followStrokeAngle ? std::atan2(dy, dx) : 0.0f;
        const float pressure = std::clamp(avgPressure, 0.05f, 1.0f);

        auto evalCubic = [](float t, const float p[4]) {
            const float tc = std::clamp(t, 0.0f, 1.0f);
            const float u = 1.0f - tc;
            return u * u * u * p[0] +
                   3.0f * u * u * tc * p[1] +
                   3.0f * u * tc * tc * p[2] +
                   tc * tc * tc * p[3];
        };
        const float sizeFactor = std::max(0.05f, evalCubic(pressure, preset.pressureSizeCurve));
        const float radius = std::max(0.75f, preset.baseRadius * sizeFactor);
        const float alpha = std::clamp(evalCubic(pressure, preset.pressureAlphaCurve), 0.0f, 1.0f);
        const float step = std::max(1.0f, radius * 2.0f * std::clamp(preset.spacingRatio, 0.02f, 1.5f));

        float d = remainder;
        while (d <= len) {
            const float t = d / len;
            const float x = p0.x + dx * t;
            const float y = p0.y + dy * t;
            BrushStampInstance inst{};
            inst.posX = x;
            inst.posY = y;
            inst.radius = radius;
            inst.rotation = angle;
            inst.alpha = alpha;
            inst.grainScale = std::max(preset.grainScale, 0.05f);
            inst.grainOffsetX = preset.grainTexturizedMode ? 0.0f : x * 0.002f;
            inst.grainOffsetY = preset.grainTexturizedMode ? 0.0f : y * 0.002f;
            inst.isPredicted = 0.0f;
            outStamps.push_back(inst);
            d += step;
        }
        remainder = d - len;
    }

public:
    static QuickShapeResult recognize(const std::vector<RawStylusPoint>& rawPts) {
        QuickShapeResult res;
        if (rawPts.size() < 6) return res;

        float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
        float pathLen = 0.0f;
        float pressureSum = 0.0f;
        for (size_t i = 0; i < rawPts.size(); ++i) {
            minX = std::min(minX, rawPts[i].x);
            minY = std::min(minY, rawPts[i].y);
            maxX = std::max(maxX, rawPts[i].x);
            maxY = std::max(maxY, rawPts[i].y);
            pressureSum += rawPts[i].pressure;
            if (i > 0) {
                pathLen += std::hypot(rawPts[i].x - rawPts[i - 1].x, rawPts[i].y - rawPts[i - 1].y);
            }
        }
        res.avgPressure = std::clamp(pressureSum / static_cast<float>(rawPts.size()), 0.1f, 1.0f);
        const float diag = std::hypot(maxX - minX, maxY - minY);
        if (diag < 16.0f || pathLen < 16.0f) return res;

        const float chordLen = std::hypot(
            rawPts.back().x - rawPts.front().x,
            rawPts.back().y - rawPts.front().y
        );
        const bool isClosed = (chordLen < std::max(32.0f, diag * 0.18f));

        // 1. Straight Line Check
        if (!isClosed && (pathLen / std::max(chordLen, 1e-4f)) < 1.06f) {
            res.type = QuickShapeType::Line;
            res.controlNodes = {rawPts.front(), rawPts.back()};
            return res;
        }

        // 2. Simplify corners with RDP
        std::vector<RawStylusPoint> corners;
        corners.push_back(rawPts.front());
        rdpSimplify(rawPts, 0, rawPts.size() - 1, diag * 0.045f, corners);
        if (!isClosed) {
            corners.push_back(rawPts.back());
        } else if (corners.size() > 1) {
            // Drop duplicate closing corner if last corner is near start.
            const float closeDist = std::hypot(
                corners.back().x - corners.front().x,
                corners.back().y - corners.front().y
            );
            if (closeDist < diag * 0.12f) {
                corners.pop_back();
            }
        }

        if (isClosed) {
            if (corners.size() == 3) {
                res.type = QuickShapeType::Triangle;
                res.controlNodes = corners;
                return res;
            }
            if (corners.size() == 4) {
                res.type = QuickShapeType::Quad;
                res.controlNodes = corners;
                return res;
            }

            // 3. Ellipse / Circle Fit via PCA covariance eigenvectors
            float cx = 0.0f, cy = 0.0f;
            for (const auto& p : rawPts) {
                cx += p.x;
                cy += p.y;
            }
            cx /= static_cast<float>(rawPts.size());
            cy /= static_cast<float>(rawPts.size());

            float cxx = 0.0f, cyy = 0.0f, cxy = 0.0f;
            for (const auto& p : rawPts) {
                const float dx = p.x - cx;
                const float dy = p.y - cy;
                cxx += dx * dx;
                cyy += dy * dy;
                cxy += dx * dy;
            }
            cxx /= static_cast<float>(rawPts.size());
            cyy /= static_cast<float>(rawPts.size());
            cxy /= static_cast<float>(rawPts.size());

            const float trace = cxx + cyy;
            const float det = cxx * cyy - cxy * cxy;
            const float disc = std::sqrt(std::max(0.0f, (trace * trace) * 0.25f - det));
            const float lambda1 = trace * 0.5f + disc;
            const float lambda2 = std::max(1.0f, trace * 0.5f - disc);

            float rx = std::sqrt(2.0f * lambda1);
            float ry = std::sqrt(2.0f * lambda2);
            float angle = 0.5f * std::atan2(2.0f * cxy, cxx - cyy);

            // Snap to perfect circle if aspect ratio is within 12%
            if (std::abs(rx - ry) / std::max(rx, 1.0f) < 0.12f) {
                const float rAvg = (rx + ry) * 0.5f;
                rx = ry = rAvg;
                angle = 0.0f;
            }
            res.type = QuickShapeType::Ellipse;
            res.centerX = cx;
            res.centerY = cy;
            res.radiusX = std::max(rx, 4.0f);
            res.radiusY = std::max(ry, 4.0f);
            res.rotationRad = angle;
            return res;
        }

        // 4. Open curved stroke -> try circular Arc fit
        if (tryFitCircularArc(rawPts, diag, res)) {
            return res;
        }

        // Fallback: if open stroke has 2 or 3 clean vertices, snap to Line
        if (corners.size() == 2) {
            res.type = QuickShapeType::Line;
            res.controlNodes = {rawPts.front(), rawPts.back()};
            return res;
        }

        return res;
    }

    // Live manipulation while stylus remains pressed after dwell snap.
    static void updateDraggedHandle(QuickShapeResult& shape, float dragX, float dragY) {
        if (shape.type == QuickShapeType::Line && shape.controlNodes.size() >= 2) {
            shape.controlNodes[1].x = dragX;
            shape.controlNodes[1].y = dragY;
        } else if (shape.type == QuickShapeType::Ellipse) {
            const float dx = dragX - shape.centerX;
            const float dy = dragY - shape.centerY;
            const float dist = std::max(4.0f, std::hypot(dx, dy));
            const float aspect = (shape.radiusX > 1e-3f) ? (shape.radiusY / shape.radiusX) : 1.0f;
            shape.radiusX = dist;
            shape.radiusY = std::max(4.0f, dist * aspect);
            shape.rotationRad = std::atan2(dy, dx);
        } else if (shape.type == QuickShapeType::Arc && shape.controlNodes.size() >= 3) {
            shape.controlNodes[2].x = dragX;
            shape.controlNodes[2].y = dragY;
            const float angA = std::atan2(shape.controlNodes[0].y - shape.centerY, shape.controlNodes[0].x - shape.centerX);
            const float angC = std::atan2(dragY - shape.centerY, dragX - shape.centerX);
            float sweep = angC - angA;
            while (sweep > kPi) sweep -= kTwoPi;
            while (sweep < -kPi) sweep += kTwoPi;
            shape.arcStartRad = angA;
            shape.arcSweepRad = sweep;
        } else if ((shape.type == QuickShapeType::Triangle || shape.type == QuickShapeType::Quad) &&
                   shape.controlNodes.size() >= 3) {
            // Scale & rotate polygon around its centroid based on the last node handle.
            float cx = 0.0f, cy = 0.0f;
            for (const auto& n : shape.controlNodes) {
                cx += n.x;
                cy += n.y;
            }
            cx /= static_cast<float>(shape.controlNodes.size());
            cy /= static_cast<float>(shape.controlNodes.size());
            const auto& ref = shape.controlNodes.back();
            const float oldDx = ref.x - cx;
            const float oldDy = ref.y - cy;
            const float oldDist = std::hypot(oldDx, oldDy);
            const float newDx = dragX - cx;
            const float newDy = dragY - cy;
            const float newDist = std::hypot(newDx, newDy);
            if (oldDist > 4.0f && newDist > 4.0f) {
                const float scale = std::clamp(newDist / oldDist, 0.25f, 4.0f);
                const float dAng = std::atan2(newDy, newDx) - std::atan2(oldDy, oldDx);
                const float c = std::cos(dAng);
                const float s = std::sin(dAng);
                for (auto& n : shape.controlNodes) {
                    const float rx = (n.x - cx) * scale;
                    const float ry = (n.y - cy) * scale;
                    n.x = cx + rx * c - ry * s;
                    n.y = cy + rx * s + ry * c;
                }
            }
        }
    }

    static void tessellateQuickShapeStamps(
        const QuickShapeResult& shape,
        const BrushPreset& preset,
        std::vector<BrushStampInstance>& outStamps
    ) {
        outStamps.clear();
        if (shape.type == QuickShapeType::None) return;

        float remainder = 0.0f;
        if (shape.type == QuickShapeType::Line ||
            shape.type == QuickShapeType::Triangle ||
            shape.type == QuickShapeType::Quad) {
            const size_t count = shape.controlNodes.size();
            if (count < 2) return;
            const bool loop = (shape.type != QuickShapeType::Line);
            const size_t segs = loop ? count : (count - 1);
            for (size_t i = 0; i < segs; ++i) {
                const auto& p0 = shape.controlNodes[i];
                const auto& p1 = shape.controlNodes[(i + 1) % count];
                appendSegmentStamps(p0, p1, preset, shape.avgPressure, remainder, outStamps);
            }
            return;
        }

        if (shape.type == QuickShapeType::Ellipse) {
            const float approxPerim = kPi * (3.0f * (shape.radiusX + shape.radiusY) -
                std::sqrt(std::max(1.0f, (3.0f * shape.radiusX + shape.radiusY) * (shape.radiusX + 3.0f * shape.radiusY))));
            const int steps = std::clamp(static_cast<int>(std::ceil(approxPerim / 4.0f)), 48, 720);
            const float cosR = std::cos(shape.rotationRad);
            const float sinR = std::sin(shape.rotationRad);

            auto samplePt = [&](float theta) {
                const float lx = shape.radiusX * std::cos(theta);
                const float ly = shape.radiusY * std::sin(theta);
                RawStylusPoint p{};
                p.x = shape.centerX + lx * cosR - ly * sinR;
                p.y = shape.centerY + lx * sinR + ly * cosR;
                p.pressure = shape.avgPressure;
                return p;
            };

            RawStylusPoint prev = samplePt(0.0f);
            for (int i = 1; i <= steps; ++i) {
                const float theta = kTwoPi * (static_cast<float>(i) / static_cast<float>(steps));
                const RawStylusPoint curr = samplePt(theta);
                appendSegmentStamps(prev, curr, preset, shape.avgPressure, remainder, outStamps);
                prev = curr;
            }
            return;
        }

        if (shape.type == QuickShapeType::Arc) {
            const float arcLen = std::abs(shape.arcSweepRad) * shape.radiusX;
            const int steps = std::clamp(static_cast<int>(std::ceil(arcLen / 4.0f)), 24, 512);
            auto sampleArc = [&](float t) {
                const float ang = shape.arcStartRad + shape.arcSweepRad * t;
                RawStylusPoint p{};
                p.x = shape.centerX + shape.radiusX * std::cos(ang);
                p.y = shape.centerY + shape.radiusX * std::sin(ang);
                p.pressure = shape.avgPressure;
                return p;
            };
            RawStylusPoint prev = sampleArc(0.0f);
            for (int i = 1; i <= steps; ++i) {
                const RawStylusPoint curr = sampleArc(static_cast<float>(i) / static_cast<float>(steps));
                appendSegmentStamps(prev, curr, preset, shape.avgPressure, remainder, outStamps);
                prev = curr;
            }
        }
    }
};
