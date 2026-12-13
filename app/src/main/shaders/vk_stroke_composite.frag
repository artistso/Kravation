#version 450

layout(location = 0) in vec2 vUV;
layout(set = 0, binding = 0) uniform sampler2D uActiveStrokeTex;

// Applied once per stroke. Overlapping stamps build coverage in the stroke
// surface; this scale keeps a 30% watercolor from compounding to opaque.
layout(push_constant) uniform IsolateParams {
    float masterOpacity;
} uIsolate;

layout(location = 0) out vec4 outPremulColor;

void main() {
    vec4 stroke = texture(uActiveStrokeTex, vUV);
    float opacity = clamp(uIsolate.masterOpacity, 0.0, 1.0);
    outPremulColor = vec4(stroke.rgb * opacity, stroke.a * opacity);
}
