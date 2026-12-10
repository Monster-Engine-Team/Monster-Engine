#version 430 core

// The bounced light arriving at each probe of the moving light's volume (LocalGiPass), in parts.
// What a moving light falls on is given as patches: a matte disc each, sending its light by the
// cosine off its face. A probe sums the patches it sees (a ray to each through what stands still)
// into four numbers a colour: the mean over every way a face could look (a quarter of each light)
// and half of each light times the way it comes from. Each probe's patches are shared out among
// uGiSplit pixels side by side, each taking every uGiSplit-th patch: the whole pass is less than
// one wave of the GPU, so its time is that of its longest pixel, and a pixel summing 177 patches
// one after the other took a millisecond. local_gi_sum.frag adds the parts up.
//
// With uGiFeedback, the light after the patches' too: each way of a probe's reach tile, the
// surface its middle ray met (local_gi_reach.frag) sends back its colour over pi times the light
// falling on it, as the probes held it the frame before (local_gi.glsl, read as a pixel there
// reads it). That light holds no light of the lamp itself, only what bounced: the patches are the
// first bounce, this every one after, one more each frame, the probes' blend over frames summing
// the series. Each pixel of a probe takes one row of its tile.

#include "../include/traced_shadow.glsl"

vec2 probeOct(vec3 d) {
    d /= max(abs(d.x) + abs(d.y) + abs(d.z), 1e-9);
    vec2 e = d.xy;
    if (d.z < 0.0) e = (vec2(1.0) - abs(d.yx)) * vec2(d.x >= 0.0 ? 1.0 : -1.0, d.y >= 0.0 ? 1.0 : -1.0);
    return e * 0.5 + 0.5;
}

vec3 octDir(vec2 e) {
    e = e * 2.0 - 1.0;
    vec3 v = vec3(e, 1.0 - abs(e.x) - abs(e.y));
    if (v.z < 0.0) v.xy = (vec2(1.0) - abs(v.yx)) * vec2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
    return normalize(v);
}

uniform vec4 uGiShift[2];  // probes each level's box moved by since the last frame
#define GI_HELD_SHIFT(level) ivec3(round(uGiShift[level].xyz))
#include "../include/local_gi.glsl"

in vec2 vTexCoord;
layout(location = 0) out vec4 OutRed;
layout(location = 1) out vec4 OutGreen;
layout(location = 2) out vec4 OutBlue;
// The same without the patches' own light (what came after the first bounce): where each pixel
// sums the patches itself (local_gi_first.frag), the probes give it only this.
layout(location = 3) out vec4 OutLaterRed;
layout(location = 4) out vec4 OutLaterGreen;
layout(location = 5) out vec4 OutLaterBlue;

// Three to a patch: xyz where, w its radius squared; xyz its face, w m it reaches; rgb what it
// sends straight out of its face at 1 m.
layout(std430, binding = 10) readonly buffer GiPatches { vec4 uGiPatch[]; };
uniform int  uPatchCount;
uniform int  uGiSplit;      // pixels a probe
uniform int  uGiFeedback;   // 1: the light after the patches' too
uniform vec4 uGiSolid[16];  // the steradians of each texel of a reach tile, row by row
layout(binding = 2) uniform sampler2D uGiHit;  // what each texel's middle ray met: rgb its colour, a how far (-1: nothing)

void main() {
    int   nx = int(uGiInfo.x + 0.5), ny = int(uGiInfo.y + 0.5);
    ivec2 px = ivec2(gl_FragCoord.xy);
    int   probe = px.x / uGiSplit, part = px.x - probe * uGiSplit;
    int   level = px.y / ny;
    ivec3 c  = ivec3(probe % nx, px.y % ny, probe / nx);
    vec3  p  = uGiOrigin[level].xyz + vec3(c) * uGiOrigin[level].w;
    vec4  r = vec4(0.0), g = vec4(0.0), b = vec4(0.0);
    for (int i = part; i < uPatchCount; i += uGiSplit) {
        vec4  where = uGiPatch[3 * i], face = uGiPatch[3 * i + 1];
        vec3  to    = where.xyz - p;
        float d2    = dot(to, to), reach2 = face.w * face.w;
        if (d2 >= reach2) continue;
        vec3  w     = to * inversesqrt(max(d2, 1e-8));
        float out1  = dot(face.xyz, -w);
        if (out1 <= 0.0) continue;
        float f     = d2 / reach2, window = clamp(1.0 - f * f, 0.0, 1.0);
        float e     = out1 * window * window / (d2 + where.w);
        vec3  light = uGiPatch[3 * i + 2].rgb * e;
        if (max(light.r, max(light.g, light.b)) < 2e-6) continue;
        if (occludedStatic(p, where.xyz)) continue;
        r += vec4(0.25, 0.5 * w) * light.r;
        g += vec4(0.25, 0.5 * w) * light.g;
        b += vec4(0.25, 0.5 * w) * light.b;
    }
    vec4 lr = vec4(0.0), lg = vec4(0.0), lb = vec4(0.0);
    int tile = int(uGiInfo.w + 0.5);
    if (uGiFeedback != 0 && part < tile) {
        ivec2 corner = ivec2(probe, px.y) * tile;
        for (int k = 0; k < tile; ++k) {
            ivec2 texel = ivec2(k, part);
            vec4  hit   = texelFetch(uGiHit, corner + texel, 0);
            if (hit.a <= 0.0 || max(hit.r, max(hit.g, hit.b)) <= 0.0) continue;
            vec3 w  = octDir((vec2(texel) + 0.5) / float(tile));
            vec3 n  = octDir(texelFetch(uGiReach, corner + texel, 0).ba);
            vec3 facing, mirrored;
            localGi(p + w * hit.a, n, n, facing, mirrored);
            int   j     = part * tile + k;
            vec3  light = hit.rgb * (1.0 / 3.14159265) * facing * uGiSolid[j >> 2][j & 3];
            lr += vec4(0.25, 0.5 * w) * light.r;
            lg += vec4(0.25, 0.5 * w) * light.g;
            lb += vec4(0.25, 0.5 * w) * light.b;
        }
    }
    OutRed = r + lr, OutGreen = g + lg, OutBlue = b + lb;
    OutLaterRed = lr, OutLaterGreen = lg, OutLaterBlue = lb;
}
