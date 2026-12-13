#version 320 es
precision highp float;

in vec2 vShapeUV;
in vec2 vGrainUV;
flat in float vStampAlpha;
flat in float vPredicted;

uniform sampler2D uShapeTex;  // Brush tip silhouette (R8, clamp)
uniform sampler2D uGrainTex;  // Seamless paper tooth (R8, repeat)
uniform vec4 uBrushColor;     // Linear RGB + master opacity in .a
uniform float uGrainContrast; // Contrast around the 0.5 midpoint (0..2)
uniform float uGrainBlend;    // 0 = Multiply, 1 = Height-map / Linear Burn

layout(location = 0) out vec4 outColor;

void main() {
    float shapeMask = texture(uShapeTex, vShapeUV).r;
    if (shapeMask <= 0.002) {
        discard;
    }

    float rawGrain = texture(uGrainTex, vGrainUV).r;
    float grain = clamp((rawGrain - 0.5) * uGrainContrast + 0.5, 0.0, 1.0);

    // Multiply: soft tooth. Height-map: light pressure hits peaks only.
    float multipliedAlpha = shapeMask * grain;
    float heightAlpha = clamp(shapeMask + grain - 1.0, 0.0, 1.0);
    float combinedMask = mix(multipliedAlpha, heightAlpha, clamp(uGrainBlend, 0.0, 1.0));

    float coverage = clamp(combinedMask * vStampAlpha, 0.0, 1.0);

    // Real stamps write coverage into SharedStrokeSurface. Master opacity is applied
    // once when that surface is composited, so scribbling cannot build past the
    // brush opacity. Predicted nibs are not stored, so they carry opacity here.
    float opacityScale = mix(1.0, uBrushColor.a, step(0.5, vPredicted));
    float finalAlpha = clamp(coverage * opacityScale, 0.0, 1.0);

    outColor = vec4(uBrushColor.rgb * finalAlpha, finalAlpha);
}
