#version 450

layout(location = 0) in vec2 vUV;
layout(set = 0, binding = 0) uniform sampler2D uActiveStrokeTex;

layout(location = 0) out vec4 outPremulColor;

void main() {
    // Sample premultiplied RGBA16F stroke AHardwareBuffer; blended onto committed canvas via ONE, ONE_MINUS_SRC_ALPHA
    outPremulColor = texture(uActiveStrokeTex, vUV);
}
