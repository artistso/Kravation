#pragma once

// Held-stroke classifier: Ramer-Douglas-Peucker, then a PCA covariance fit
// that snaps an ellipse to a circle when the aspect is within 12%.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

enum class QuickShapeKind : uint32_t {
    None = 0,
    Line = 1,
    Triangle = 2,
    Quad = 3,
    Circle = 4,
    Ellipse = 5,
};

struct ShapePoint {
    float x = 0.f;
    float y = 0.f;
};

struct QuickShape {
    QuickShapeKind kind = QuickShapeKind::None;
    std::vector<ShapePoint> verts;
    ShapePoint center{};
    float rx = 0.f;
    float ry = 0.f;
    float rotation = 0.f;
    int dragVertex = 0;

    void adjust(float x, float y) {
        if (kind == QuickShapeKind::Line && verts.size() >= 2) {
            verts[1] = {x, y};
            return;
        }
        if (kind == QuickShapeKind::Circle) {
            const float dx = x - center.x;
            const float dy = y - center.y;
            rx = ry = std::sqrt(dx * dx + dy * dy);
            return;
        }
        if (kind == QuickShapeKind::Ellipse) {
            const float dx = x - center.x;
            const float dy = y - center.y;
            const float dist = std::sqrt(dx * dx + dy * dy);
            rotation = std::atan2(dy, dx);
            rx = std::max(dist, 0.5f);
            ry = std::max(ry, 0.5f);
            return;
        }
        if ((kind == QuickShapeKind::Triangle || kind == QuickShapeKind::Quad) && !verts.empty()) {
            const int i = std::clamp(dragVertex, 0, static_cast<int>(verts.size()) - 1);
            verts[static_cast<size_t>(i)] = {x, y};
        }
    }
};

class QuickShapeRecognizer {
public:
    static float distance(ShapePoint a, ShapePoint b) {
        const float dx = a.x - b.x;
        const float dy = a.y - b.y;
        return std::sqrt(dx * dx + dy * dy);
    }

    static std::vector<ShapePoint> simplify(const std::vector<ShapePoint>& points, float epsilon) {
        std::vector<ShapePoint> out;
        if (points.size() < 3) return points;
        std::vector<char> keep(points.size(), 0);
        keep.front() = 1;
        keep.back() = 1;
        rdp(points, 0, static_cast<int>(points.size()) - 1, std::max(epsilon, 0.25f), keep);
        for (size_t i = 0; i < points.size(); ++i) {
            if (keep[i]) out.push_back(points[i]);
        }
        return out;
    }

    static QuickShape classify(const std::vector<ShapePoint>& raw) {
        QuickShape shape;
        if (raw.size() < 2) return shape;
        float minX = raw[0].x, maxX = raw[0].x, minY = raw[0].y, maxY = raw[0].y;
        for (const ShapePoint& p : raw) {
            minX = std::min(minX, p.x);
            maxX = std::max(maxX, p.x);
            minY = std::min(minY, p.y);
            maxY = std::max(maxY, p.y);
        }
        const float diag = std::sqrt((maxX - minX) * (maxX - minX) + (maxY - minY) * (maxY - minY));
        const float epsilon = std::max(1.5f, diag * 0.02f);
        std::vector<ShapePoint> simp = simplify(raw, epsilon);
        if (simp.size() >= 2 && distance(simp.front(), simp.back()) <= epsilon * 1.5f && simp.size() > 2) {
            simp.pop_back();
        }
        if (simp.size() <= 2) {
            shape.kind = QuickShapeKind::Line;
            shape.verts = {raw.front(), raw.back()};
            shape.dragVertex = 1;
            return shape;
        }
        if (simp.size() == 3) {
            shape.kind = QuickShapeKind::Triangle;
            shape.verts = simp;
            shape.dragVertex = closestVertex(simp, raw.back());
            return shape;
        }
        if (simp.size() == 4) {
            shape.kind = QuickShapeKind::Quad;
            shape.verts = simp;
            shape.dragVertex = closestVertex(simp, raw.back());
            return shape;
        }
        return fitEllipse(raw);
    }

    static std::vector<ShapePoint> tessellate(const QuickShape& shape, float spacing) {
        const float step = std::max(spacing, 1.0f);
        std::vector<ShapePoint> stamps;
        auto walk = [&](ShapePoint a, ShapePoint b) {
            const float len = distance(a, b);
            const int n = std::max(1, static_cast<int>(std::ceil(len / step)));
            for (int i = 0; i <= n; ++i) {
                const float t = static_cast<float>(i) / static_cast<float>(n);
                ShapePoint p{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
                if (!stamps.empty() && distance(stamps.back(), p) < step * 0.45f) continue;
                stamps.push_back(p);
            }
        };
        if (shape.kind == QuickShapeKind::Line && shape.verts.size() >= 2) {
            walk(shape.verts[0], shape.verts[1]);
            return stamps;
        }
        if (shape.kind == QuickShapeKind::Triangle || shape.kind == QuickShapeKind::Quad) {
            for (size_t i = 0; i < shape.verts.size(); ++i) {
                walk(shape.verts[i], shape.verts[(i + 1) % shape.verts.size()]);
            }
            return stamps;
        }
        if (shape.kind == QuickShapeKind::Circle || shape.kind == QuickShapeKind::Ellipse) {
            const float rx = std::max(shape.rx, 0.5f);
            const float ry = std::max(shape.ry, 0.5f);
            const float perimeter = 3.14159265f * (3.f * (rx + ry) - std::sqrt((3.f * rx + ry) * (rx + 3.f * ry)));
            const int n = std::max(12, static_cast<int>(std::ceil(perimeter / step)));
            const float ct = std::cos(shape.rotation);
            const float st = std::sin(shape.rotation);
            for (int i = 0; i < n; ++i) {
                const float t = (static_cast<float>(i) / static_cast<float>(n)) * 6.2831853f;
                const float ex = rx * std::cos(t);
                const float ey = ry * std::sin(t);
                stamps.push_back({
                    shape.center.x + ex * ct - ey * st,
                    shape.center.y + ex * st + ey * ct,
                });
            }
            return stamps;
        }
        return stamps;
    }

private:
    static float perpDistance(ShapePoint p, ShapePoint a, ShapePoint b) {
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len < 1e-4f) return distance(p, a);
        return std::fabs(dy * p.x - dx * p.y + b.x * a.y - b.y * a.x) / len;
    }

    static void rdp(const std::vector<ShapePoint>& pts, int i, int j, float eps, std::vector<char>& keep) {
        if (j <= i + 1) return;
        float best = -1.f;
        int idx = i;
        for (int k = i + 1; k < j; ++k) {
            const float d = perpDistance(pts[static_cast<size_t>(k)], pts[static_cast<size_t>(i)], pts[static_cast<size_t>(j)]);
            if (d > best) {
                best = d;
                idx = k;
            }
        }
        if (best > eps) {
            keep[static_cast<size_t>(idx)] = 1;
            rdp(pts, i, idx, eps, keep);
            rdp(pts, idx, j, eps, keep);
        }
    }

    static int closestVertex(const std::vector<ShapePoint>& verts, ShapePoint p) {
        int best = 0;
        float bestD = 1e12f;
        for (int i = 0; i < static_cast<int>(verts.size()); ++i) {
            const float d = distance(verts[static_cast<size_t>(i)], p);
            if (d < bestD) {
                bestD = d;
                best = i;
            }
        }
        return best;
    }

    static QuickShape fitEllipse(const std::vector<ShapePoint>& raw) {
        QuickShape shape;
        shape.kind = QuickShapeKind::Ellipse;
        float cx = 0.f, cy = 0.f;
        for (const ShapePoint& p : raw) {
            cx += p.x;
            cy += p.y;
        }
        const float n = static_cast<float>(raw.size());
        cx /= n;
        cy /= n;
        float cxx = 0.f, cxy = 0.f, cyy = 0.f;
        for (const ShapePoint& p : raw) {
            const float dx = p.x - cx;
            const float dy = p.y - cy;
            cxx += dx * dx;
            cxy += dx * dy;
            cyy += dy * dy;
        }
        cxx /= n;
        cxy /= n;
        cyy /= n;
        const float diff = cxx - cyy;
        const float disc = std::sqrt(std::max(0.f, diff * diff * 0.25f + cxy * cxy));
        float vx = 1.f;
        float vy = 0.f;
        if (std::fabs(cxy) > 1e-6f || std::fabs(diff) > 1e-6f) {
            vx = diff * 0.5f + disc;
            vy = cxy;
            if (std::fabs(vx) < 1e-6f && std::fabs(vy) < 1e-6f) {
                vx = 1.f;
                vy = 0.f;
            }
        }
        const float vlen = std::sqrt(vx * vx + vy * vy);
        vx /= vlen;
        vy /= vlen;
        const float px = -vy;
        const float py = vx;
        float rx = 0.f;
        float ry = 0.f;
        for (const ShapePoint& p : raw) {
            const float dx = p.x - cx;
            const float dy = p.y - cy;
            rx = std::max(rx, std::fabs(dx * vx + dy * vy));
            ry = std::max(ry, std::fabs(dx * px + dy * py));
        }
        rx = std::max(rx, 0.5f);
        ry = std::max(ry, 0.5f);
        const float aspect = std::min(rx, ry) / std::max(rx, ry);
        shape.center = {cx, cy};
        shape.rotation = std::atan2(vy, vx);
        if (aspect >= 0.88f) {
            shape.kind = QuickShapeKind::Circle;
            const float r = 0.5f * (rx + ry);
            shape.rx = r;
            shape.ry = r;
            shape.rotation = 0.f;
        } else {
            shape.rx = rx;
            shape.ry = ry;
        }
        return shape;
    }
};
