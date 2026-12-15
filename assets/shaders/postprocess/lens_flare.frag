#version 430 core
// Lens flares, second step: one ghost's colour, faded towards the screen's edges (two discs, as
// Unreal's: the screen's own and a smaller one that keeps the big ghosts off the corners).
in vec2 vUV;
in vec2 vScreen;
out vec4 FragColor;
uniform sampler2D uShapes;
uniform vec3      uColor;
float DiscMask(vec2 p) {
    float x = clamp(1.0 - dot(p, p), 0.0, 1.0);
    return x * x;
}
void main() {
    float edge = DiscMask(vScreen) * DiscMask(vScreen * 0.8);
    FragColor  = vec4(texture(uShapes, vUV).rgb * uColor * edge, 1.0);
}
