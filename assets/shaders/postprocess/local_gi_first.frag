#version 430 core

// The first bounce of a moving light at each point of the picture (LocalGiPass), at a quarter of its size.
// The probes hold the bounced light half a metre apart: a shade narrower than that (a pillar's, a
// person's) is lost between them. Here each point sums the patches itself, a ray to each through
// what stands still and past what moves (the blockers: bodies as capsules), so what stands in the
// way of the lit wall shades the floor behind it. The probes then give only what came after.
// Out: rgb the light falling on the surface, a how far ahead of the eye it is (for the scene to
// take the texels of its own surface, local_gi.glsl's giFirst).

#include "../include/traced_shadow.glsl"

vec2 probeOct(vec3 d) {
    d /= max(abs(d.x) + abs(d.y) + abs(d.z), 1e-9);
    vec2 e = d.xy;
    if (d.z < 0.0) e = (vec2(1.0) - abs(d.yx)) * vec2(d.x >= 0.0 ? 1.0 : -1.0, d.y >= 0.0 ? 1.0 : -1.0);
    return e * 0.5 + 0.5;
}
#include "../include/local_gi.glsl"

in vec2 vTexCoord;
layout(location = 0) out vec4 FragColor;
// r: how much of the light from all round (the later bounces, which the probes hold) reaches the
// point past the blockers, 1 none in the way; a: the same for what the surface mirrors towards
// the eye (the light from round the mirrored way); g, b: the normal, folded.
layout(location = 1) out vec4 OutOpen;
// The bounces after the first as the probes hold them, read here once for the scene (a ray to
// each of the probes round every point of the whole picture cost a millisecond there).
layout(location = 2) out vec4 OutLater;
uniform vec3 uEye;
vec2 giOctFold(vec3 d) {
    d /= max(abs(d.x) + abs(d.y) + abs(d.z), 1e-9);
    vec2 e = d.xy;
    if (d.z < 0.0) e = (vec2(1.0) - abs(d.yx)) * vec2(d.x >= 0.0 ? 1.0 : -1.0, d.y >= 0.0 ? 1.0 : -1.0);
    return e * 0.5 + 0.5;
}

layout(binding = 0) uniform sampler2D uDepth;
layout(binding = 1) uniform sampler2D uNormal;  // world
// Three to a patch, as local_gi_gather.frag reads them.
layout(std430, binding = 10) readonly buffer GiPatches { vec4 uGiPatch[]; };
uniform int  uPatchCount;
uniform mat4 uInvViewProj;
uniform vec4 uProj;  // x, y: the projection's [2][2] and [3][2]
#define MAX_GI_BLOCKERS 64
uniform int  uBlockerCount;
uniform vec4 uBlockerA[MAX_GI_BLOCKERS];  // xyz: one end of a capsule's middle line; w: its radius
uniform vec4 uBlockerB[MAX_GI_BLOCKERS];  // xyz: the other end
// The blockers sixteen at a time (a body's limbs follow one another): a ball round each sixteen,
// xyz its middle, w its radius. A ray that misses the ball misses all sixteen.
#define GI_BLOCKER_RUN 16
uniform vec4 uBlockerBound[MAX_GI_BLOCKERS / GI_BLOCKER_RUN];

// How much of a patch `len` away along d (unit) from o is seen past the blockers. A patch is a
// disc, not a point: a blocker's edge shades by degrees, over the width the disc shows from o at
// the blocker's distance. A blocker o itself lies in is left out (a body does not shade its own skin
// from inside its own capsule).
float pastBlockers(vec3 o, vec3 d, float len, float patchRadius) {
    float seen = 1.0;
    for (int run = 0; run * GI_BLOCKER_RUN < uBlockerCount; ++run) {
        vec3  c    = uBlockerBound[run].xyz - o;
        float near = clamp(dot(c, d), 0.0, len);
        vec3  off  = c - d * near;
        float wide = uBlockerBound[run].w + patchRadius;
        if (dot(off, off) > wide * wide) continue;
        int last = min((run + 1) * GI_BLOCKER_RUN, uBlockerCount);
    for (int i = run * GI_BLOCKER_RUN; i < last; ++i) {
        vec3  a = uBlockerA[i].xyz, ab = uBlockerB[i].xyz - a;
        float r = uBlockerA[i].w;
        // The nearest points of the ray's stretch and the capsule's middle line.
        vec3  w   = o - a;
        float bb  = dot(ab, ab), bd = dot(ab, d), wd = dot(w, d), wb = dot(w, ab);
        float den = bb - bd * bd;
        float t   = bb > 1e-8 ? clamp(wb / bb, 0.0, 1.0) : 0.0;  // o's own nearest point on the line
        if (length(w - ab * t) < r * 1.1) continue;
        float s = den > 1e-8 ? clamp((bd * wb - bb * wd) / den, 0.0, len) : 0.0;
        t       = bb > 1e-8 ? clamp((wb + bd * s) / bb, 0.0, 1.0) : 0.0;
        s       = clamp(dot(a + ab * t - o, d), 0.0, len);
        float gap  = length(o + d * s - (a + ab * t)) - r;
        float soft = max(patchRadius * s / max(len, 1e-3), 0.01);
        seen *= smoothstep(-soft, soft, gap);
        if (seen <= 0.002) return 0.0;
    }
    }
    return seen;
}

// The share of the light from all round a point with normal n keeps past the blockers: each
// capsule takes the part of the sky over the surface it covers (its nearest point taken as a
// ball of its radius). One the point lies in is left out.
// (`narrow`: how many times the plain share a blocker takes: 1 for light from all round a
// normal, more for the narrower lot round a mirrored way.)
float openPastBlockers(vec3 p, vec3 n, float narrow) {
    float open = 1.0;
    for (int i = 0; i < uBlockerCount; ++i) {
        vec3  a = uBlockerA[i].xyz, ab = uBlockerB[i].xyz - a, pa = p - a;
        float r = uBlockerA[i].w, bb = dot(ab, ab);
        float h = bb > 1e-8 ? clamp(dot(pa, ab) / bb, 0.0, 1.0) : 0.0;
        vec3  d = pa - ab * h;
        float l = length(d);
        if (l < r * 1.1) continue;
        float o = 1.0 - narrow * max(dot(-d, n), 0.0) * r * r / (l * l * l);
        open *= clamp(o, 0.0, 1.0);
    }
    return open;
}

// What patch i gives a point at `from` with normal n, nothing in the way.
vec3 patchLight(int i, vec3 from, vec3 n) {
    vec4  where = uGiPatch[3 * i], face = uGiPatch[3 * i + 1];
    vec3  to    = where.xyz - from;
    float d2    = dot(to, to), reach2 = face.w * face.w;
    if (d2 >= reach2) return vec3(0.0);
    vec3  w     = to * inversesqrt(max(d2, 1e-8));
    float cosIn = dot(n, w), out1 = dot(face.xyz, -w);
    if (cosIn <= 0.0 || out1 <= 0.0) return vec3(0.0);
    float f     = d2 / reach2, window = clamp(1.0 - f * f, 0.0, 1.0);
    return uGiPatch[3 * i + 2].rgb * (cosIn * out1 * window * window / (d2 + where.w));
}

void main() {
    OutOpen = vec4(1.0, 0.5, 0.5, 1.0);
    OutLater = vec4(0.0);
    float depth = textureLod(uDepth, vTexCoord, 0.0).r;
    if (depth >= 0.99999 || uPatchCount <= 0) {
        FragColor = vec4(0.0, 0.0, 0.0, 1e6);
        return;
    }
    vec4  wp    = uInvViewProj * vec4(vTexCoord * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec3  p     = wp.xyz / wp.w;
    vec3  n     = normalize(textureLod(uNormal, vTexCoord, 0.0).xyz);
    float ahead = uProj.y / (depth * 2.0 - 1.0 + uProj.x);
    if (any(isnan(n))) {
        FragColor = vec4(0.0, 0.0, 0.0, ahead);
        return;
    }
    vec3 from = p + n * (0.02 + 0.002 * ahead);
    // A ray to every patch given (LocalGiPass::First gives the strong ones as they are and the
    // faint ones merged by where they lie: a ray to each of all of them took 3 ms; taking the
    // faint ones as seen as much as the strong ones were made a pillar's shade too dark, 0.66
    // on the wall behind it where the traced reference has 0.77).
    vec3 sum = vec3(0.0);
    for (int i = 0; i < uPatchCount; ++i) {
        vec3 light = patchLight(i, from, n);
        if (max(light.r, max(light.g, light.b)) < 2e-6) continue;
        vec4  where = uGiPatch[3 * i];
        vec3  to    = where.xyz - from;
        float len   = length(to);
        if (occludedStatic(from, where.xyz)) continue;
        sum += light * pastBlockers(from, to / max(len, 1e-4), len, sqrt(where.w));
    }
    FragColor = vec4(sum, ahead);
    vec3 facing, mirrored;
    localGi(p, n, n, facing, mirrored);
    OutLater = vec4(facing, 1.0);
    // (A limb's edge mirrors what lies past it: the trunk beside an arm, not the lit wall.)
    OutOpen   = vec4(openPastBlockers(from, n, 1.0), giOctFold(n), openPastBlockers(from, reflect(normalize(p - uEye), n), 4.0));
}
