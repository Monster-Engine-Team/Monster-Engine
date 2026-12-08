#version 430 core

// How far each probe of the moving light's volume sees, each way (LocalGiPass): a tile a probe,
// the directions folded onto a square; each texel the mean of four rays through what stands
// still and the mean of their squares. A probe inside something holds -1.

#include "../include/traced_shadow.glsl"

in vec2 vTexCoord;
out vec4 FragColor;

uniform vec4 uGiOrigin[2];  // xyz: a level's first probe; w: m between its probes
uniform vec4 uGiInfo;       // xyz: probes along x, y, z; w: texels to a tile's side
uniform vec4 uGiReachMax;   // x, y: the furthest a probe of each level measures

vec3 octDir(vec2 e) {
    e = e * 2.0 - 1.0;
    vec3 v = vec3(e, 1.0 - abs(e.x) - abs(e.y));
    if (v.z < 0.0) v.xy = (vec2(1.0) - abs(v.yx)) * vec2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
    return normalize(v);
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
    FragColor = inside ? vec4(-1.0, 1.0, 0.0, 1.0) : vec4(sum * 0.25, sum2 * 0.25, 0.0, 1.0);
}
