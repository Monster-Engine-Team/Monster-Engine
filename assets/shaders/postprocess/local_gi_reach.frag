#version 430 core

// How far each probe of the moving light's volume sees, each way (LocalGiPass): a tile a probe,
// the directions folded onto a square; each texel the mean of four rays through what stands
// still and the mean of their squares. A probe inside something holds -1.
// And what the ray through each texel's middle meets, for the light that surface sends back to
// the probe (local_gi_gather.frag): the way out of it, folded as the directions are, in the
// reach's blue and alpha; its colour and how far it is in the second target (-1: nothing met
// within uGiReachMax.z, or the probe inside something).

#include "../include/traced_shadow.glsl"

in vec2 vTexCoord;
layout(location = 0) out vec4 FragColor;
layout(location = 1) out vec4 OutHit;

uniform vec4 uGiOrigin[2];  // xyz: a level's first probe; w: m between its probes
uniform vec4 uGiInfo;       // xyz: probes along x, y, z; w: texels to a tile's side
uniform vec4 uGiReachMax;   // x, y: the furthest a probe of each level measures; z: the furthest a surface is looked for

vec3 octDir(vec2 e) {
    e = e * 2.0 - 1.0;
    vec3 v = vec3(e, 1.0 - abs(e.x) - abs(e.y));
    if (v.z < 0.0) v.xy = (vec2(1.0) - abs(v.yx)) * vec2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
    return normalize(v);
}

vec2 octFold(vec3 d) {
    d /= max(abs(d.x) + abs(d.y) + abs(d.z), 1e-9);
    vec2 e = d.xy;
    if (d.z < 0.0) e = (vec2(1.0) - abs(d.yx)) * vec2(d.x >= 0.0 ? 1.0 : -1.0, d.y >= 0.0 ? 1.0 : -1.0);
    return e * 0.5 + 0.5;
}

void main() {
    int   tile = int(uGiInfo.w + 0.5), nx = int(uGiInfo.x + 0.5), ny = int(uGiInfo.y + 0.5);
    ivec2 px   = ivec2(gl_FragCoord.xy);
    ivec2 cell = px / tile;
    int   level = cell.y / ny;
    vec3  p    = uGiOrigin[level].xyz + vec3(cell.x % nx, cell.y % ny, cell.x / nx) * uGiOrigin[level].w;
    float far  = level == 0 ? uGiReachMax.x : uGiReachMax.y;
    vec2  at   = vec2(px - cell * tile) + vec2(0.5);
    float sum  = 0.0, sum2 = 0.0;
    bool  inside = false;
    for (int k = 0; k < 4; ++k) {
        vec2  off = vec2(k & 1, k >> 1) * 0.5 - 0.25;
        float t   = closestStatic(p, octDir((at + off) / float(tile)), far);
        inside    = inside || t <= 0.0;
        sum  += t;
        sum2 += t * t;
    }
    vec3  d = octDir(at / float(tile));
    int   shape;
    float t = closestStaticShape(p, d, uGiReachMax.z, shape);
    vec2  n = vec2(0.5);
    OutHit  = vec4(0.0, 0.0, 0.0, -1.0);
    if (!inside && shape >= 0 && t > 0.0) {
        OccluderShape s = uOccShapes[shape];
        n      = octFold(occNormal(s, p + d * t));
        OutHit = vec4(s.color.rgb, t);
    }
    FragColor = inside ? vec4(-1.0, 1.0, n) : vec4(sum * 0.25, sum2 * 0.25, n);
}
