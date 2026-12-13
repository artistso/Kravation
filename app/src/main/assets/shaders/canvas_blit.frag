#version 320 es
precision highp float;

in vec2 vTexUV;

uniform sampler2D uCanvasTex;

layout(location = 0) out vec4 outColor;

void main() {
    // Texture stores premultiplied linear RGBA16F
    outColor = texture(uCanvasTex, vTexUV);
}
