#version 320 es
precision highp float;

in vec2 vTexUV;

uniform sampler2D uCanvasTex;
uniform vec2 uCanvasSize;
uniform float uIsolateOpacity; // 1 for the committed canvas; brush opacity for the live stroke
uniform float uZoomScale;      // 1 = 100%. Pixel grid appears at >= 8 (800%).

layout(location = 0) out vec4 outColor;

void main() {
    vec4 base = texture(uCanvasTex, vTexUV);
    float opacity = clamp(uIsolateOpacity, 0.0, 1.0);
    base.rgb *= opacity;
    base.a *= opacity;

    // 1px screen-space grid on integer canvas pixels when zoomed in past 800%.
    vec2 canvasPx = vTexUV * max(uCanvasSize, vec2(1.0));
    float distToLine = min(
        min(fract(canvasPx.x), 1.0 - fract(canvasPx.x)),
        min(fract(canvasPx.y), 1.0 - fract(canvasPx.y))
    );
    float halfPixel = 0.5 / max(uZoomScale, 1.0);
    float gridLine = 1.0 - smoothstep(halfPixel * 0.15, halfPixel, distToLine);
    float grid = gridLine * 0.28 * step(8.0, uZoomScale);

    vec3 gridRgb = vec3(0.80, 0.84, 0.90);
    outColor = vec4(gridRgb * grid + base.rgb * (1.0 - grid), grid + base.a * (1.0 - grid));
}
