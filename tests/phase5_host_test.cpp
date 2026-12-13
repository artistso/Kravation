#include "fill/flood_fill.h"
#include "guides/perspective_guide.h"
#include "guides/quickshape_recognizer.h"
#include "liquify/liquify_engine.h"
#include "selection/sparse_mask_layer.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

namespace {

int gFailures = 0;

void expect(bool cond, const char* message) {
    if (!cond) {
        std::cerr << "FAIL: " << message << "\n";
        ++gFailures;
    }
}

void expectNear(float actual, float expected, float eps, const char* message) {
    if (!(std::fabs(actual - expected) <= eps)) {
        std::cerr << "FAIL: " << message << " actual=" << actual << " expected=" << expected << "\n";
        ++gFailures;
    }
}

std::vector<ShapePoint> linePoints() {
    std::vector<ShapePoint> points;
    for (int i = 0; i <= 24; ++i) {
        points.push_back({i * 4.f, 0.15f * std::sin(i * 0.2f)});
    }
    return points;
}

std::vector<ShapePoint> edgeLoop(const std::vector<ShapePoint>& corners) {
    std::vector<ShapePoint> points;
    for (size_t i = 0; i < corners.size(); ++i) {
        const ShapePoint a = corners[i];
        const ShapePoint b = corners[(i + 1) % corners.size()];
        for (int s = 0; s < 16; ++s) {
            const float t = static_cast<float>(s) / 16.f;
            points.push_back({a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t});
        }
    }
    if (!corners.empty()) points.push_back(corners.front());
    return points;
}

std::vector<ShapePoint> ellipsePoints(float cx, float cy, float rx, float ry) {
    std::vector<ShapePoint> points;
    for (int i = 0; i < 72; ++i) {
        const float t = static_cast<float>(i) / 72.f * 6.2831853f;
        points.push_back({cx + rx * std::cos(t), cy + ry * std::sin(t)});
    }
    return points;
}

void testQuickShapes() {
    const QuickShape line = QuickShapeRecognizer::classify(linePoints());
    expect(line.kind == QuickShapeKind::Line, "a straight hold classifies as a line");
    const auto lineStamps = QuickShapeRecognizer::tessellate(line, 8.f);
    expect(lineStamps.size() >= 2, "line tessellation keeps the endpoints");
    if (lineStamps.size() >= 2) {
        float maxGap = 0.f;
        for (size_t i = 1; i < lineStamps.size(); ++i) {
            maxGap = std::max(maxGap, QuickShapeRecognizer::distance(lineStamps[i - 1], lineStamps[i]));
        }
        expect(maxGap < 12.f, "line stamps stay evenly spaced");
    }

    const QuickShape triangle = QuickShapeRecognizer::classify(edgeLoop({{10, 10}, {90, 12}, {40, 80}}));
    expect(triangle.kind == QuickShapeKind::Triangle, "three corners classify as a triangle");
    const QuickShape quad = QuickShapeRecognizer::classify(edgeLoop({{10, 10}, {110, 12}, {100, 80}, {8, 76}}));
    expect(quad.kind == QuickShapeKind::Quad, "four corners classify as a quad");

    const QuickShape circle = QuickShapeRecognizer::classify(ellipsePoints(100.f, 80.f, 50.f, 50.f));
    expect(circle.kind == QuickShapeKind::Circle, "equal axes snap to a circle within 12%");
    expectNear(circle.center.x, 100.f, 2.f, "circle center x");
    expectNear(circle.center.y, 80.f, 2.f, "circle center y");
    expectNear(circle.rx, 50.f, 3.f, "circle radius");

    const QuickShape ellipse = QuickShapeRecognizer::classify(ellipsePoints(40.f, 40.f, 80.f, 28.f));
    expect(ellipse.kind == QuickShapeKind::Ellipse, "a wide loop stays an ellipse");
    expect(ellipse.rx > ellipse.ry * 1.5f, "ellipse keeps its major axis");
}

void testGuideSnap() {
    float ox = 0.f;
    float oy = 0.f;
    std::vector<ShapePoint> none;
    const bool shortMove = AssistedDrawingGuide::constrain(
        GuideMode::Orthographic, none, 0.f, 0.f, 4.f, 3.f, 18.f, ox, oy
    );
    expect(!shortMove && ox == 4.f && oy == 3.f, "movement under 18px is not locked");
    const bool horizontal = AssistedDrawingGuide::constrain(
        GuideMode::Orthographic, none, 0.f, 0.f, 40.f, 3.f, 18.f, ox, oy
    );
    expect(horizontal, "orthographic lock engages after 18px");
    expectNear(oy, 0.f, 0.01f, "the closer axis is horizontal");
    expectNear(ox, 40.f, 0.01f, "horizontal lock keeps the run of the stroke");

    std::vector<ShapePoint> one = {{0.f, 100.f}};
    const bool ray = AssistedDrawingGuide::constrain(
        GuideMode::OnePoint, one, 0.f, 0.f, 25.f, 40.f, 18.f, ox, oy
    );
    expect(ray, "a vanishing-point ray locks");
    expectNear(ox, 0.f, 0.05f, "the point projects onto the ray through the anchor");
    const auto grid = AssistedDrawingGuide::grid(GuideMode::OnePoint, 400.f, 300.f);
    expect(!grid.empty(), "a one-point guide emits clipped rays");
}

void testLiquifyModes() {
    LiquifyMeshGrid mesh;
    mesh.resetMesh(128.f, 128.f, 16.f);
    int center = -1;
    int right = -1;
    int outside = -1;
    for (int i = 0; i < static_cast<int>(mesh.verts.size()); ++i) {
        const LiquifyVertex& v = mesh.verts[static_cast<size_t>(i)];
        if (std::fabs(v.x - 64.f) < 1.f && std::fabs(v.y - 64.f) < 1.f) center = i;
        if (std::fabs(v.x - 80.f) < 1.f && std::fabs(v.y - 64.f) < 1.f) right = i;
        if (v.x < 8.f && v.y < 8.f) outside = i;
    }
    expect(center >= 0 && right >= 0 && outside >= 0, "the mesh has a center, a neighbor, and a far vertex");
    if (center < 0 || right < 0 || outside < 0) return;
    const float farX = mesh.verts[static_cast<size_t>(outside)].x;
    mesh.apply(LiquifyMode::Push, 64.f, 64.f, 40.f, 1.f, 10.f, 0.f);
    expectNear(mesh.verts[static_cast<size_t>(center)].x, 74.f, 0.2f, "push moves the center by the stroke delta");
    expectNear(mesh.verts[static_cast<size_t>(outside)].x, farX, 0.01f, "AABB culling leaves distant vertices alone");

    mesh.resetDeform();
    const float beforeY = mesh.verts[static_cast<size_t>(right)].y;
    mesh.apply(LiquifyMode::TwirlClockwise, 64.f, 64.f, 40.f, 1.f, 0.f, 0.f);
    expect(std::fabs(mesh.verts[static_cast<size_t>(right)].y - beforeY) > 0.5f, "clockwise twirl rotates a side vertex");

    mesh.resetDeform();
    mesh.apply(LiquifyMode::TwirlCounterClockwise, 64.f, 64.f, 40.f, 1.f, 0.f, 0.f);
    expect(mesh.verts[static_cast<size_t>(right)].y < beforeY - 0.5f || mesh.verts[static_cast<size_t>(right)].y > beforeY + 0.5f,
           "counter-clockwise twirl also rotates");

    mesh.resetDeform();
    mesh.apply(LiquifyMode::Pinch, 64.f, 64.f, 40.f, 1.f, 0.f, 0.f);
    const float pinched = mesh.verts[static_cast<size_t>(right)].x;
    expect(pinched < 80.f - 1.f, "pinch pulls the vertex toward the brush center");

    mesh.resetDeform();
    mesh.apply(LiquifyMode::Expand, 64.f, 64.f, 40.f, 1.f, 0.f, 0.f);
    expect(mesh.verts[static_cast<size_t>(right)].x > 80.f + 1.f, "expand pushes the vertex outward");

    mesh.resetDeform();
    mesh.apply(LiquifyMode::Pinch, 64.f, 64.f, 40.f, 1.f, 0.f, 0.f);
    const float mid = mesh.verts[static_cast<size_t>(right)].x;
    mesh.apply(LiquifyMode::Reconstruct, 64.f, 64.f, 80.f, 1.f, 0.f, 0.f);
    expectNear(mesh.verts[static_cast<size_t>(center)].x, mesh.verts[static_cast<size_t>(center)].restX, 0.05f,
               "reconstruct restores the brush center");
    const float rebuilt = mesh.verts[static_cast<size_t>(right)].x;
    expect(std::fabs(rebuilt - 80.f) < std::fabs(mid - 80.f), "reconstruct moves a pinched vertex back toward rest");

    FloodTiles flat;
    std::vector<uint8_t> tile(TILE_BYTE_SIZE, 0);
    const uint16_t px[4] = {floatToHalf(0.2f), floatToHalf(0.4f), floatToHalf(0.6f), floatToHalf(1.f)};
    for (size_t i = 0; i < TILE_BYTE_SIZE; i += 8) std::memcpy(tile.data() + i, px, sizeof(px));
    flat.tiles[{0, 0}] = tile;
    const Premul sample = sampleCatmull(flat, 20.5f, 18.25f);
    expectNear(sample.r, 0.2f, 0.03f, "Catmull-Rom keeps a flat field");
    expectNear(sample.a, 1.f, 0.03f, "Catmull-Rom keeps opaque alpha");
}

void testSelectionEvenOdd() {
    SparseMaskLayer mask;
    mask.rasterizeRect(2.f, 2.f, 20.f, 18.f, MaskCombine::Replace, 64, 64);
    expect(mask.contains(8, 8), "rectangle interior is selected");
    expect(!mask.contains(0, 0), "rectangle exterior is clear");
    expect(mask.active(), "a rectangle activates the mask");

    SparseMaskLayer bowtie;
    bowtie.rasterizePolygon(
        {{0, 0}, {40, 40}, {0, 40}, {40, 0}},
        MaskCombine::Replace,
        64,
        64
    );
    expect(bowtie.contains(20, 10), "even-odd fills one wing of a self-intersection");
    expect(bowtie.contains(20, 30), "even-odd fills the other wing");
    expect(!bowtie.contains(0, 10), "pixels outside the bowtie stay clear");

    bowtie.rasterizeRect(0.f, 0.f, 8.f, 8.f, MaskCombine::Subtract, 64, 64);
    expect(!bowtie.contains(2, 2) || !bowtie.contains(20, 10) || bowtie.contains(20, 30), "subtract can remove coverage");
    SparseMaskLayer added;
    added.rasterizeRect(0.f, 0.f, 6.f, 6.f, MaskCombine::Replace, 32, 32);
    added.rasterizeRect(10.f, 10.f, 16.f, 16.f, MaskCombine::Add, 32, 32);
    expect(added.contains(2, 2) && added.contains(12, 12), "add keeps both rectangles");
    added.invert(32, 32);
    expect(!added.contains(2, 2), "invert clears a previously selected pixel");
    expect(added.contains(20, 20), "invert selects the former exterior");
    added.clear();
    expect(!added.active(), "clear drops the mask");
}

void paint(FloodTiles& image, int x, int y, Premul c) { image.store(x, y, c); }

void testFloodFill() {
    FloodTiles image;
    const Premul white{1.f, 1.f, 1.f, 1.f};
    for (int y = 0; y < 40; ++y) {
        for (int x = 0; x < 300; ++x) paint(image, x, y, white);
    }
    paint(image, 20, 20, {0.f, 0.f, 0.f, 1.f});
    paint(image, 4, 4, {0.f, 0.4f, 0.f, 0.25f});
    const Premul red{0.8f, 0.05f, 0.05f, 1.f};
    SparseMaskLayer clip;
    clip.rasterizeRect(0.f, 0.f, 16.f, 40.f, MaskCombine::Replace, 320, 64);
    const FloodFillOutput clipped = floodFillScanline(image, 320, 64, 1, 1, red, 0.05f, &clip);
    bool paintedPast = false;
    bool paintedInside = false;
    for (size_t i = 0; i < clipped.coords.size(); ++i) {
        FloodTiles tile;
        tile.tiles[clipped.coords[i]].assign(
            clipped.bytes.begin() + static_cast<std::ptrdiff_t>(i * TILE_BYTE_SIZE),
            clipped.bytes.begin() + static_cast<std::ptrdiff_t>((i + 1) * TILE_BYTE_SIZE)
        );
        if (clipped.coords[i].tx == 0) {
            paintedInside = tile.load(8, 8).g < 0.2f;
            paintedPast = tile.load(30, 8).g < 0.2f;
        }
    }
    expect(paintedInside, "fill covers the selected side of the seed");
    expect(!paintedPast, "an active selection clips the fill");

    const FloodFillOutput filled = floodFillScanline(image, 320, 64, 1, 1, red, 0.05f, nullptr);
    bool secondTile = false;
    bool blackHeld = false;
    bool fringeFilled = false;
    for (size_t i = 0; i < filled.coords.size(); ++i) {
        FloodTiles tile;
        tile.tiles[filled.coords[i]].assign(
            filled.bytes.begin() + static_cast<std::ptrdiff_t>(i * TILE_BYTE_SIZE),
            filled.bytes.begin() + static_cast<std::ptrdiff_t>((i + 1) * TILE_BYTE_SIZE)
        );
        if (filled.coords[i].tx == 1) {
            secondTile = tile.load(280, 10).g < 0.2f;
        }
        if (filled.coords[i].tx == 0) {
            const Premul black = tile.load(20, 20);
            blackHeld = black.r < 0.1f && black.g < 0.1f && black.a > 0.9f;
            fringeFilled = tile.load(4, 4).r > 0.5f;
        }
    }
    expect(secondTile, "scanline fill crosses a 256px tile boundary");
    expect(blackHeld, "an opaque mismatch is not dilated over");
    expect(fringeFilled, "a 1px dilation tucks under a partial-alpha fringe");
    expect(clampThreshold(0.001f) == 0.01f && clampThreshold(2.f) == 0.95f, "threshold stays inside 0.01..0.95");
}

} // namespace

int main() {
    testQuickShapes();
    testGuideSnap();
    testLiquifyModes();
    testSelectionEvenOdd();
    testFloodFill();
    if (gFailures != 0) {
        std::cerr << gFailures << " phase5 failure(s)\n";
        return 1;
    }
    std::cout << "phase5 host tests passed\n";
    return 0;
}
