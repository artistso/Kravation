#pragma once

#include "fill/flood_fill.h"
#include "guides/perspective_guide.h"
#include "guides/quickshape_recognizer.h"
#include "layers/layer_document.h"
#include "liquify/liquify_engine.h"
#include "selection/sparse_mask_layer.h"

#include <cstdint>
#include <vector>

struct FilterRequest {
    uint32_t kind = 0; // 0 hsb+curves, 1 gaussian, 2 halftone, 3 chromatic
    float hueDeg = 0.f;
    float saturation = 0.f;
    float brightness = 0.f;
    float curveShadows = 0.f;
    float curveMids = 0.f;
    float curveHighlights = 0.f;
    float blurRadius = 0.f;
    float halftoneCell = 6.f;
    float chromaPx = 0.f;
};

class Phase5Session {
public:
    SparseMaskLayer mask;
    bool shapeLocked = false;
    bool assisted = false;
    QuickShape shape{};
    GuideMode guideMode = GuideMode::Off;

    void bindSelection(LayerDocument& document);
    void clearSelection(LayerDocument& document);
    void invertSelection(LayerDocument& document);
    void selectPolygon(LayerDocument& document, const std::vector<MaskPoint>& points, MaskCombine op);
    void selectRect(LayerDocument& document, float x0, float y0, float x1, float y1, MaskCombine op);

    bool beginFill(LayerDocument& document, VulkanContext& vk, int x, int y, Premul color, float threshold);
    bool previewFill(LayerDocument& document, VulkanContext& vk, float threshold);
    bool commitFill(LayerDocument& document, VulkanContext& vk);
    void cancelFill(LayerDocument& document, VulkanContext& vk);

    bool beginLiquify(LayerDocument& document, VulkanContext& vk);
    bool dragLiquify(
        LayerDocument& document,
        VulkanContext& vk,
        LiquifyMode mode,
        float x,
        float y,
        float dx,
        float dy,
        float radius,
        float strength
    );
    bool applyLiquify(LayerDocument& document, VulkanContext& vk);
    void resetLiquify(LayerDocument& document, VulkanContext& vk);
    void cancelLiquify(LayerDocument& document, VulkanContext& vk);

    bool beginFilter(LayerDocument& document, VulkanContext& vk);
    bool previewFilter(LayerDocument& document, VulkanContext& vk, const FilterRequest& request);
    bool applyFilter(LayerDocument& document, VulkanContext& vk);
    void cancelFilter(LayerDocument& document, VulkanContext& vk);

    bool lockShape(const float* xy, int count);
    std::vector<ShapePoint> dragShape(float x, float y, float spacing);

    bool constrain(
        float anchorX,
        float anchorY,
        float x,
        float y,
        float lockPx,
        float canvasW,
        float canvasH,
        float& outX,
        float& outY
    ) const;
    std::vector<float> guideLines(float canvasW, float canvasH) const;

private:
    struct Snap {
        bool open = false;
        uint32_t layerId = 0;
        std::vector<TileCoord> coords;
        std::vector<uint8_t> bytes;
        std::vector<TileCoord> created;
        int seedX = 0;
        int seedY = 0;
        Premul color{};
        bool hasDirty = false;
        float dirtyMinX = 0.f;
        float dirtyMinY = 0.f;
        float dirtyMaxX = 0.f;
        float dirtyMaxY = 0.f;
    };

    bool capture(LayerDocument& document, VulkanContext& vk, Snap& snap);
    bool restore(LayerDocument& document, VulkanContext& vk, Snap& snap);
    bool commitSnap(LayerDocument& document, VulkanContext& vk, Snap& snap);
    const uint8_t* snapTile(const Snap& snap, TileCoord coord) const;

    Snap fill_;
    Snap liquify_;
    Snap filter_;
    LiquifyMeshGrid mesh_;
};
