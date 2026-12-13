#version 320 es
precision highp float;

// Per-vertex unit quad: (-1,-1), (1,-1), (-1,1), (1,1)
layout(location = 0) in vec2 aQuadPos;

// BrushStampInstance, 48 bytes
layout(location = 1) in vec4 iPosRadiusRot; // xy = canvas pos, z = radius, w = rotation
layout(location = 2) in vec4 iAlphaGrain;   // x = alpha, y = grainScale, zw = grain offset
layout(location = 3) in float iPredicted;   // 1 = front-buffer nib only

uniform mat4 uViewProjMatrix; // Canvas pixels -> clip space
uniform vec2 uCanvasSize;

out vec2 vShapeUV;
out vec2 vGrainUV;
flat out float vStampAlpha;
flat out float vPredicted;

void main() {
    vec2 center = iPosRadiusRot.xy;
    float radius = iPosRadiusRot.z;
    float angle = iPosRadiusRot.w;

    float c = cos(angle);
    float s = sin(angle);
    // Column-major mat2(c, s, -s, c) rotates the stamp with the stroke.
    mat2 rotMat = mat2(c, s, -s, c);
    vec2 canvasPos = center + (rotMat * (aQuadPos * radius));

    vShapeUV = aQuadPos * 0.5 + 0.5;

    float safeGrainScale = max(iAlphaGrain.y, 0.01);
    // Canvas-locked grain uses canvas position. Moving grain adds the per-stamp offset.
    vGrainUV = (canvasPos / (256.0 * safeGrainScale)) + iAlphaGrain.zw;
    vStampAlpha = iAlphaGrain.x;
    vPredicted = iPredicted;

    // uCanvasSize stays linked for the tile-scale path. It must not move the stamp.
    vec2 canvasGuard = uCanvasSize * 0.0;
    gl_Position = uViewProjMatrix * vec4(canvasPos + canvasGuard, 0.0, 1.0);
}
