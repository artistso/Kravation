#version 450

layout(location = 0) out vec2 vUV;

void main() {
    // Fullscreen triangle covering NDC [-1, 1] without a vertex buffer
    vec2 pos = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    vUV = pos;
    gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}
