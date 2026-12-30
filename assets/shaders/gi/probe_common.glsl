// What every pass shares: the rays' directions (one an octahedral texel, equal-area, Clarberg
// 2008: as Lumen's EquiAreaSphericalMapping), the jitter of a probe's texel centres this frame, and
// the spherical harmonics' basis (Unreal's order and signs).
const float kPi = 3.14159265;
uniform uint uFrame;
vec3 octDir(vec2 uv) {
    uv = uv * 2.0 - 1.0;
    vec2  a   = abs(uv);
    float dd  = 1.0 - (a.x + a.y);
    float r   = 1.0 - abs(dd);
    float phi = r == 0.0 ? 0.0 : (kPi / 4.0) * ((a.y - a.x) / r + 1.0);
    float f   = r * sqrt(max(2.0 - r * r, 0.0));
    return normalize(vec3(f * sign(uv.x) * abs(cos(phi)), f * sign(uv.y) * abs(sin(phi)), sign(dd) * (1.0 - r * r)));
}
uint pcg(uint v) {
    uint s = v * 747796405u + 2891336453u;
    uint w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
    return (w >> 22u) ^ w;
}
