#version 320 es
precision highp float;

// Per-vertex unit quad attribute: (-1,-1), (1,-1), (-1,1), (1,1)
layout(location = 0) in vec2 aQuadPos;

// Per-instance attributes mapped from BrushStampInstance (32 bytes)
layout(location = 1) in vec4 iPosRadiusRot; // xy = pos, z = radius, w = rotation
layout(location = 2) in vec4 iAlphaGrain;   // x = alpha, y = grainScale, zw = grainOffset

uniform mat4 uViewProjMatrix; // Maps canvas coordinates -> NDC [-1, 1]
uniform vec2 uCanvasSize;     // Total canvas dimensions in pixels

out vec2 vShapeUV;
out vec2 vGrainUV;
flat out float vStampAlpha;

void main() {
    vec2 center = iPosRadiusRot.xy;
    float radius = iPosRadiusRot.z;
    float angle = iPosRadiusRot.w;

    // 2D rotation matrix for the stamp silhouette
    float c = cos(angle);
    float s = sin(angle);
    mat2 rotMat = mat2(c, s, -s, c);

    vec2 canvasPos = center + (rotMat * (aQuadPos * radius));

    // Shape UV: normalized [0, 1] across the individual stamp quad
    vShapeUV = aQuadPos * 0.5 + 0.5;

    // Grain UV: tiled across canvas space (Texturized) + optional per-stamp offset (Moving)
    float safeGrainScale = max(iAlphaGrain.y, 0.01);
    vGrainUV = (canvasPos / (256.0 * safeGrainScale)) + iAlphaGrain.zw;
    vStampAlpha = iAlphaGrain.x;

    // Keep uCanvasSize active for downstream tile scaling hooks
    vec2 unusedSize = uCanvasSize * 0.0;
    gl_Position = uViewProjMatrix * vec4(canvasPos + unusedSize, 0.0, 1.0);
}
