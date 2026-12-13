#version 320 es
precision highp float;

uniform float uPhase;
uniform int uDashed;

out vec4 oColor;

void main() {
    if (uDashed == 0) {
        vec3 ink = vec3(0.62, 0.78, 1.0) * 0.42;
        oColor = vec4(ink, 0.42);
        return;
    }
    // Diagonal ants in screen pixels so the dash stays crisp at any zoom.
    float dash = fract((gl_FragCoord.x + gl_FragCoord.y) * 0.11 + uPhase);
    vec3 col = mix(vec3(0.04), vec3(0.96), step(0.5, dash));
    oColor = vec4(col, 1.0);
}
