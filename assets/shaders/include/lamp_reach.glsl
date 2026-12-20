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

#endif
