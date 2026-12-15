#ifndef VALUE_NOISE_GLSL
#define VALUE_NOISE_GLSL
// Smooth noise in 0..1 over a plane, a cell a unit (the marks' shapes, the glass's dirt).
float decalHash(vec2 p) {
    vec3 q = fract(vec3(p.xyx) * 0.1031);
    q += dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z);
}
float decalNoise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    f      = f * f * (3.0 - 2.0 * f);
    return mix(mix(decalHash(i), decalHash(i + vec2(1.0, 0.0)), f.x), mix(decalHash(i + vec2(0.0, 1.0)), decalHash(i + vec2(1.0, 1.0)), f.x), f.y);
}
#endif
