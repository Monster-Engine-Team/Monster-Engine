#version 430 core
// =============================================================================
// Lens flares, second step (as Unreal's lens flare composite): the shapes drawn by the first
// step, laid over the bloom scaled about the middle of the screen by uScale (negative: turned
// through the middle, the ghost on the far side of it from the light). Four vertices, no buffer.
// =============================================================================
uniform float uScale;
out vec2 vUV;
out vec2 vScreen;  // where on the screen, -1..1
void main() {
    vec2 c      = vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1)) * 2.0 - 1.0;
    vScreen     = c * uScale;
    vUV         = c * 0.5 + 0.5;
    gl_Position = vec4(vScreen, 0.0, 1.0);
}
