#version 320 es
precision highp float;

// Unit quad attribute in [0, 1] x [0, 1] canvas UV space
layout(location = 0) in vec2 aUnitUV;

uniform mat4 uViewProjMatrix;
uniform vec2 uCanvasSize;

out vec2 vTexUV;

void main() {
    vTexUV = aUnitUV;
    vec2 canvasPos = aUnitUV * uCanvasSize;
    gl_Position = uViewProjMatrix * vec4(canvasPos, 0.0, 1.0);
}
