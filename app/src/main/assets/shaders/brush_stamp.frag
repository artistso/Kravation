#version 320 es
precision highp float;

in vec2 vShapeUV;
in vec2 vGrainUV;
flat in float vStampAlpha;

uniform sampler2D uShapeTex;   // Brush tip silhouette (R8)
uniform sampler2D uGrainTex;   // Seamless paper/canvas grain (R8, repeat wrap)
uniform vec4 uBrushColor;      // Linear RGB color (unpremultiplied) + master opacity in .a
uniform float uGrainContrast;  // Controls how strongly paper tooth cuts into the stroke (0.0 - 2.0)
uniform float uGrainBlend;     // 0.0 = Multiply grain, 1.0 = Linear Burn / Height-map tooth

layout(location = 0) out vec4 outColor;

void main() {
    float shapeMask = texture(uShapeTex, vShapeUV).r;

    // Early discard outside brush silhouette to save fill-rate on mobile GPUs
    if (shapeMask <= 0.002) {
        discard;
    }

    float rawGrain = texture(uGrainTex, vGrainUV).r;
    // Apply contrast curve around 0.5 midpoint so grain peaks & valleys stay balanced
    float grain = clamp((rawGrain - 0.5) * uGrainContrast + 0.5, 0.0, 1.0);

    // Combine Shape & Grain:
    // Mode A (Multiply): classic soft texture
    float multipliedAlpha = shapeMask * grain;
    // Mode B (Height-map / Linear Burn): light pressure only hits paper peaks; heavy pressure fills valleys
    float heightAlpha = clamp(shapeMask + grain - 1.0, 0.0, 1.0);

    float combinedMask = mix(multipliedAlpha, heightAlpha, uGrainBlend);
    float finalAlpha = clamp(combinedMask * vStampAlpha * uBrushColor.a, 0.0, 1.0);

    // Output PREMULTIPLIED linear alpha for RGBA16F accumulation buffer
    outColor = vec4(uBrushColor.rgb * finalAlpha, finalAlpha);
}
