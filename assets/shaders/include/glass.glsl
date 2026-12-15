#ifndef GLASS_GLSL
#define GLASS_GLSL
// What a pane of glass does to the light that goes through it, the same for what is seen through it
// (model.frag) and for the sun's light falling through it (glass_shadow.frag).
#include "value_noise.glsl"

// Across a pane: its two coordinates in its own plane, from the world's.
vec2 glassPlane(vec3 p, vec3 n) { return abs(n.y) > 0.7 ? p.xz : (abs(n.x) > abs(n.z) ? p.zy : p.xy); }

// The dirt on a pane at p (of `dirt` at most): a film of dust, thicker in patches, and the streaks
// a cloth left (fine, along the pane).
float glassDirtAt(vec3 p, vec3 n, float dirt) {
    vec2 g = glassPlane(p, n);
    return dirt * (0.18 + 0.55 * smoothstep(0.45, 0.85, decalNoise(g * 2.1)) + 0.35 * smoothstep(0.5, 0.9, decalNoise(vec2(g.x * 1.3 + g.y * 0.6, g.y * 22.0))) *
                                                                              decalNoise(g * 0.9 + 7.0));
}

// The share of light let through a pane at `cosine` to its face (Unreal's thin translucent glass,
// its slab exact): what each face mirrors (Schlick, 4 %), and what the glass takes on the way,
// `glass` times `tint` straight through and deeper at a slant; the dirt's film a quarter of what it
// covers.
vec3 glassLetThrough(float cosine, float glass, vec3 tint, float dirt) {
    float c = clamp(abs(cosine), 0.0, 1.0) + 1e-5;
    float F = 0.04 + 0.96 * pow(1.0 - c, 5.0);
    vec3  A = exp(log(max(glass * tint, vec3(1e-4))) / c);
    return (1.0 - F) * (1.0 - F) * A / (1.0 - F * F * A * A) * (1.0 - 0.25 * dirt);
}
#endif
