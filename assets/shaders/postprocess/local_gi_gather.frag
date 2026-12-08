#version 430 core

// The bounced light arriving at each probe of the moving light's volume (LocalGiPass), in parts.
// What a moving light falls on is given as patches: a matte disc each, sending its light by the
// cosine off its face. A probe sums the patches it sees (a ray to each through what stands still)
// into four numbers a colour: the mean over every way a face could look (a quarter of each light)
// and half of each light times the way it comes from. Each probe's patches are shared out among
// uGiSplit pixels side by side, each taking every uGiSplit-th patch: the whole pass is less than
// one wave of the GPU, so its time is that of its longest pixel, and a pixel summing 177 patches
// one after the other took a millisecond. local_gi_sum.frag adds the parts up.

#include "../include/traced_shadow.glsl"

in vec2 vTexCoord;
layout(location = 0) out vec4 OutRed;
layout(location = 1) out vec4 OutGreen;
layout(location = 2) out vec4 OutBlue;

// Three to a patch: xyz where, w its radius squared; xyz its face, w m it reaches; rgb what it
// sends straight out of its face at 1 m.
layout(std430, binding = 10) readonly buffer GiPatches { vec4 uGiPatch[]; };
uniform int  uPatchCount;
uniform int  uGiSplit;      // pixels a probe
uniform vec4 uGiOrigin[2];  // xyz: a level's first probe; w: m between its probes
uniform vec4 uGiInfo;       // xyz: probes along x, y, z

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
    OutRed = r, OutGreen = g, OutBlue = b;
}
