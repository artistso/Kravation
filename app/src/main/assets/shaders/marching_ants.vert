#version 320 es
precision highp float;

layout(location = 0) in vec2 aCanvasPx;

uniform mat4 uViewProjMatrix;

void main() {
    gl_Position = uViewProjMatrix * vec4(aCanvasPx, 0.0, 1.0);
}
