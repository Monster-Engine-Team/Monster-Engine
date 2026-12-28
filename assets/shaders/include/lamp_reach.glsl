#ifndef LAMP_REACH_GLSL
#define LAMP_REACH_GLSL
// How far a lamp sees each way past what stands still (LampReach.cpp): the directions on an
// octahedron unfolded into a square.
#define LAMP_REACH_SIZE 256  // (LampReach::kSize)

vec2 lampReachSign(vec2 v) { return vec2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0); }

vec3 lampReachDirection(vec2 uv) {
    vec2 f = uv * 2.0 - 1.0;
    vec3 d = vec3(f, 1.0 - abs(f.x) - abs(f.y));
    if (d.z < 0.0) d.xy = (1.0 - abs(d.yx)) * lampReachSign(d.xy);
    return normalize(d);
}

vec2 lampReachUv(vec3 d) {
    d /= abs(d.x) + abs(d.y) + abs(d.z);
    vec2 f = d.z >= 0.0 ? d.xy : (1.0 - abs(d.yx)) * lampReachSign(d.xy);
    return f * 0.5 + 0.5;
}

// Whether the point `to` (from the lamp) is surely behind something: the lamp stops short of it
// along all four directions kept round its own. Where they differ, or at the square's rim (whose
// neighbours lie elsewhere), it is not sure, and the caller follows the ray itself.
bool lampReachDark(sampler2DArray reach, float layer, vec3 to) {
    float r  = length(to);
    vec2  uv = lampReachUv(to / max(r, 1e-6));
    vec2  p  = uv * float(LAMP_REACH_SIZE);
    if (min(p.x, p.y) < 0.5 || max(p.x, p.y) > float(LAMP_REACH_SIZE) - 0.5) return false;
    vec4  t  = textureGather(reach, vec3(uv, layer));
    return r * 0.995 - 0.02 > max(max(t.x, t.y), max(t.z, t.w));
}

// Whether the point `to` (from the lamp), on a surface facing `face`, is surely lit: along the four
// directions round its own, across the whole of each (their nearest of five rays), the lamp sees as
// far as the surface's plane. What is thinner than half a direction's width (2 cm, 5 m off) can be
// missed by all twenty; anything wider makes them differ, and the caller follows the ray.
bool lampReachLit(sampler2DArray reach, float layer, vec3 to, vec3 face) {
    float r    = length(to);
    vec2  p    = lampReachUv(to / max(r, 1e-6)) * float(LAMP_REACH_SIZE);
    if (min(p.x, p.y) < 0.5 || max(p.x, p.y) > float(LAMP_REACH_SIZE) - 0.5) return false;
    ivec2 at   = ivec2(floor(p - 0.5));
    float away = dot(to, face);
    for (int i = 0; i < 4; ++i) {
        ivec2 q     = at + ivec2(i & 1, i >> 1);
        float along = dot(lampReachDirection((vec2(q) + 0.5) / float(LAMP_REACH_SIZE)), face);
        // (The way to the plane; where that direction runs along it or away from it, to the point's own distance and a half.)
        float plane = along * away > 0.0 ? min(away / along, r * 1.5) : r * 1.5;
        // (Over a surface seen at a slant the nearest of the five rays falls short of the middle's.)
        float slant = sqrt(max(1.0 - along * along, 0.0)) / max(abs(along), 0.05);
        if (texelFetch(reach, ivec3(q, int(layer + 0.5)), 0).g < plane * (0.998 - 0.004 * slant) - 0.01) return false;
    }
    return true;
}

// How much of the point `to` (from the lamp), on a surface facing `face`, the lamp sees by the four
// directions round its own alone, with no ray: a shadow's edge as wide as a direction (4 cm, 5 m off).
// Below 0 at the square's rim: not known.
float lampReachSoft(sampler2DArray reach, float layer, vec3 to, vec3 face) {
    float r = length(to);
    vec2  p = lampReachUv(to / max(r, 1e-6)) * float(LAMP_REACH_SIZE);
    if (min(p.x, p.y) < 0.5 || max(p.x, p.y) > float(LAMP_REACH_SIZE) - 0.5) return -1.0;
    ivec2 at   = ivec2(floor(p - 0.5));
    vec2  part = p - 0.5 - vec2(at);
    float away = dot(to, face), seen = 0.0;
    for (int i = 0; i < 4; ++i) {
        ivec2 side  = ivec2(i & 1, i >> 1);
        float along = dot(lampReachDirection((vec2(at + side) + 0.5) / float(LAMP_REACH_SIZE)), face);
        float plane = along * away > 0.0 ? min(away / along, r * 1.02) : r;
        vec2  share = mix(1.0 - part, part, vec2(side));
        if (texelFetch(reach, ivec3(at + side, int(layer + 0.5)), 0).r > plane * 0.995 - 0.02) seen += share.x * share.y;
    }
    return seen;
}

#endif
