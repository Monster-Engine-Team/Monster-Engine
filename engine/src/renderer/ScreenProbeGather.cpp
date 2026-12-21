#include "engine/renderer/ScreenProbeGather.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <string>

#include "engine/Log.h"
#include "engine/ShaderPreprocessor.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/gi/RadianceCache.h"
#include "engine/renderer/gi/VoxelLighting.h"

namespace se {

namespace {

// What every pass shares: the rays' directions (one an octahedral texel, equal-area, Clarberg
// 2008: as Lumen's EquiAreaSphericalMapping), the jitter of a probe's texel centres this frame, and
// the spherical harmonics' basis (Unreal's order and signs).
const char* kCommon = R"(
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
)";
// (Then the blue noise, assets/shaders/include/blue_noise.glsl, shared with the glass; then this.)
const char* kCommonTail = R"(
// Where in its texel each ray of a probe goes this frame: the probe's blue noise (Lumen's
// BlueNoiseVec2 of the tile), moved each frame by the R2 sequence (Roberts 2018), which covers the
// texel evenly over any run of frames. Moved by white noise probes side by side erred the same way,
// and with 8 directions in turn the error stood still: where a lamp is seen thin along a ceiling the
// wall had blotches three probes wide. Neighbours now err against one another, so the filter between
// probes takes it out, and what is left changes and goes into the history's mean.
vec2 rayJitter(ivec2 probe) {
    return fract(blueNoise(probe) + float(uFrame % 1024u) * vec2(0.7548776662, 0.5698402910));
}
vec3 rayDir(ivec2 probe, ivec2 texel) { return octDir((vec2(texel) + rayJitter(probe)) / 8.0); }
// A ray of the importance sampling: a texel of the 8 x 8 map (level 1) or of the 16 x 16 one under it
// (level 0), packed x | y << 8 | level << 16.
void rayInfo(uint info, out vec2 texel, out float mip) {
    texel = vec2(float(info & 0xFFu), float((info >> 8u) & 0xFFu));
    mip   = float(16u >> ((info >> 16u) & 0xFFu));
}
// Where this frame's probes stand in their tiles: the whole grid moved by one of 8 Hammersley
// points in turn (Lumen's GetScreenTileJitter).
ivec2 tileJitter(int tile) {
    uint i = uFrame % 8u;
    return ivec2(vec2(float(i) / 8.0, float(bitfieldReverse(i) >> 16u) / 65536.0) * float(tile));
}
// The i-th of the eight places in a probe's tile where a probe of its own may be wanted (Lumen's
// GetAdaptiveSampleCoord: Hammersley points, seeded by the tile and the frame).
ivec2 adaptiveSample(ivec2 probe, uint i, int tile) {
    uint h = pcg(uint(probe.x) + pcg(uint(probe.y) + pcg(uFrame)));
    vec2 e = vec2(fract(float(i) / 8.0 + float(h & 0xFFFFu) / 65536.0), float((bitfieldReverse(i) >> 16u) ^ (h >> 16u)) / 65536.0);
    return probe * tile + tileJitter(tile) + clamp(ivec2(e * float(tile)), ivec2(0), ivec2(tile - 1));
}
layout(std430, binding = 3) buffer StatsBuffer { uint uStats[20]; };
uniform int uStatsOn;
float spLum(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
void shBasis(vec3 d, out float y[9]) {
    y[0] = 0.282095;
    y[1] = -0.488603 * d.y;
    y[2] = 0.488603 * d.z;
    y[3] = -0.488603 * d.x;
    y[4] = 1.092548 * d.x * d.y;
    y[5] = -1.092548 * d.y * d.z;
    y[6] = 0.315392 * (3.0 * d.z * d.z - 1.0);
    y[7] = -1.092548 * d.x * d.z;
    y[8] = 0.546274 * (d.x * d.x - d.y * d.y);
}
)";

// 1. A probe for each tile, at the pixel Hammersley picks this frame (8 places in turn).
const char* kPlace = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba32f, binding = 0) uniform writeonly image2D uProbePos;     // world position, depth ahead (0: none)
layout(rgba16f, binding = 1) uniform writeonly image2D uProbeNormal;
layout(rg32f, binding = 2) uniform writeonly image2D uProbeScreen;  // the pixel it stands on
layout(r32ui, binding = 3) uniform writeonly uimage2D uTileHeader;  // how many adaptive probes a tile has
uniform sampler2D uDepth, uNormal, uMoved;
uniform mat4  uInvViewProj;
uniform vec2  uProj;  // the projection's [2][2] and [3][2]
uniform ivec2 uScreen, uProbes, uTotal;  // uProbes: the grid; uTotal: with the rows of adaptive probes under it
uniform int   uTile;
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, uTotal))) return;
    if (p.y >= uProbes.y) {  // an adaptive probe's place: none until one is put there
        imageStore(uProbePos, p, vec4(0.0));
        imageStore(uProbeNormal, p, vec4(0.0));
        imageStore(uProbeScreen, p, vec4(0.0));
        return;
    }
    imageStore(uTileHeader, p, uvec4(0u));
    ivec2 px    = min(p * uTile + tileJitter(uTile), uScreen - 1);
    imageStore(uProbeScreen, p, vec4(vec2(px), 0.0, 0.0));
    vec2  uv    = (vec2(px) + 0.5) / vec2(uScreen);
    float depth = textureLod(uDepth, uv, 0.0).r;
    vec4  nw    = textureLod(uNormal, uv, 0.0);
    vec3  n     = nw.xyz;
    if (depth >= 0.99999 || dot(n, n) < 1e-4 || any(isnan(n))) {
        imageStore(uProbePos, p, vec4(0.0));
        imageStore(uProbeNormal, p, vec4(0.0));
        return;
    }
    vec4 w = uInvViewProj * vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    imageStore(uProbePos, p, vec4(w.xyz / w.w, uProj.y / (depth * 2.0 - 1.0 + uProj.x)));
    // (w: how far its surface went since the last frame, m: a skinned mesh's; else 0)
    imageStore(uProbeNormal, p, vec4(normalize(n), length(textureLod(uMoved, uv, 0.0).xyz)));
}
)";

// 1a. Where a probe of its own is wanted (Lumen's ScreenProbeAdaptivePlacementMarkCS): eight places
// in each tile; at each, the weights of the four grid probes round it as a pixel there would take them;
// under 0.01 in all (none of the four lies on its surface), the place is marked.
const char* kMark = R"(
layout(local_size_x = 4, local_size_y = 2) in;
layout(r32ui, binding = 0) uniform writeonly uimage2D uMask;
uniform sampler2D uDepth, uNormal, uProbePos;
uniform mat4  uInvViewProj;
uniform vec2  uProj;
uniform ivec2 uScreen, uProbes;
uniform int   uTile;
shared uint sMask;
void main() {
    ivec2 probe = ivec2(gl_WorkGroupID.xy);
    uint  i     = gl_LocalInvocationIndex;
    if (i == 0u) sMask = 0u;
    barrier();
    ivec2 px = adaptiveSample(probe, i, uTile);
    if (all(lessThan(px, uScreen))) {
        vec2  uv    = (vec2(px) + 0.5) / vec2(uScreen);
        float depth = textureLod(uDepth, uv, 0.0).r;
        vec3  n     = textureLod(uNormal, uv, 0.0).xyz;
        if (depth < 0.99999 && dot(n, n) > 1e-4 && !any(isnan(n))) {
            n = normalize(n);
            vec4  w     = uInvViewProj * vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
            vec3  p     = w.xyz / w.w;
            float ahead = uProj.y / (depth * 2.0 - 1.0 + uProj.x);
            ivec2 c     = max(px - tileJitter(uTile), ivec2(0));
            ivec2 p0    = min(c / uTile, max(uProbes - 2, ivec2(0)));
            vec2  f     = clamp(vec2(c - p0 * uTile + 1) / float(uTile + 2), 0.0, 1.0);
            float ws    = 0.0;
            for (int k = 0; k < 4; ++k) {
                ivec2 q  = clamp(p0 + ivec2(k & 1, k >> 1), ivec2(0), uProbes - 1);
                vec4  qp = texelFetch(uProbePos, q, 0);
                if (qp.w <= 0.0) continue;
                ws += ((k & 1) == 1 ? f.x : 1.0 - f.x) * ((k >> 1) == 1 ? f.y : 1.0 - f.y) * exp2(-200.0 * abs(dot(qp.xyz - p, n)) / ahead);
            }
            if (ws < 0.01) atomicOr(sMask, 1u << i);
        }
    }
    barrier();
    if (i == 0u) imageStore(uMask, probe, uvec4(sMask));
}
)";

// 1a'. The marked places that no earlier marked place of the four tiles round them already stands
// in for get a probe (Lumen's ScreenProbeAdaptivePlacementSpawnCS), up to uCapacity of them: in the
// rows under the grid, each in its tile's list.
const char* kSpawn = R"(
layout(local_size_x = 4, local_size_y = 2) in;
layout(rgba32f, binding = 0) uniform writeonly image2D uProbePos;
layout(rgba16f, binding = 1) uniform writeonly image2D uProbeNormal;
layout(rg32f, binding = 2) uniform writeonly image2D uProbeScreen;
layout(r32ui, binding = 3) uniform uimage2D uTileHeader;
layout(r32ui, binding = 4) uniform writeonly uimage2D uTileList;
layout(std430, binding = 7) buffer AdaptiveCount { uint uAdaptiveCount; };
uniform usampler2D uMask;
uniform sampler2D  uDepth, uNormal, uMoved;
uniform mat4  uInvViewProj;
uniform vec2  uProj;
uniform ivec2 uScreen, uProbes;
uniform int   uTile, uCapacity;
void main() {
    ivec2 probe = ivec2(gl_WorkGroupID.xy);
    uint  i     = gl_LocalInvocationIndex;
    if ((texelFetch(uMask, probe, 0).r & (1u << i)) == 0u) return;
    ivec2 px    = adaptiveSample(probe, i, uTile);
    vec2  uv    = (vec2(px) + 0.5) / vec2(uScreen);
    float depth = textureLod(uDepth, uv, 0.0).r;
    vec4  nw    = textureLod(uNormal, uv, 0.0);
    vec3  n     = normalize(nw.xyz);
    vec4  w     = uInvViewProj * vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec3  p     = w.xyz / w.w;
    float ahead = uProj.y / (depth * 2.0 - 1.0 + uProj.x);
    ivec2 c00   = min(max(px - tileJitter(uTile), ivec2(0)) / uTile, max(uProbes - 2, ivec2(0)));
    float cover = 0.0;
    for (int k = 0; k < 4 && cover < 0.01; ++k) {
        ivec2 corner = clamp(c00 + ivec2(k & 1, k >> 1), ivec2(0), uProbes - 1);
        uint  mask   = texelFetch(uMask, corner, 0).r;
        float best   = 0.0;
        for (uint j = 0u; j < i; ++j) {
            if ((mask & (1u << j)) == 0u) continue;
            ivec2 s  = adaptiveSample(corner, j, uTile);
            vec2  su = (vec2(s) + 0.5) / vec2(uScreen);
            float sd = textureLod(uDepth, su, 0.0).r;
            if (sd >= 0.99999) continue;
            vec4  sw  = uInvViewProj * vec4(su * 2.0 - 1.0, sd * 2.0 - 1.0, 1.0);
            vec2  off = abs(vec2(s - px));
            best = max(best, exp2(-200.0 * abs(dot(sw.xyz / sw.w - p, n)) / ahead) * (1.0 - clamp(min(off.x, off.y) / float(uTile), 0.0, 1.0)));
        }
        cover += best;
    }
    if (cover >= 0.01) return;
    uint idx = atomicAdd(uAdaptiveCount, 1u);
    if (idx >= uint(uCapacity)) return;
    ivec2 at = ivec2(int(idx % uint(uProbes.x)), uProbes.y + int(idx / uint(uProbes.x)));
    imageStore(uProbePos, at, vec4(p, ahead));
    imageStore(uProbeNormal, at, vec4(n, length(textureLod(uMoved, uv, 0.0).xyz)));
    imageStore(uProbeScreen, at, vec4(vec2(px), 0.0, 0.0));
    uint slot = imageAtomicAdd(uTileHeader, probe, 1u);
    if (slot < 8u) imageStore(uTileList, probe * ivec2(4, 2) + ivec2(int(slot % 4u), int(slot / 4u)), uvec4(idx));
}
)";

// 1b. Where each probe's 64 rays go (Lumen's ScreenProbeGenerateRaysCS, structured importance
// sampling). Each texel's chance is the BRDF's (the cosine lobes of the pixels round the probe that
// lie on its plane, as harmonics) times the light's (what the probe's texels held last frame, from the
// last frame's probes round where it was, if all four lay on its plane; else even). Texels the BRDF
// gives less than MinPdf are not traced; every three of them go to split the likeliest texel into
// four of the 16 x 16 map.
const char* kGenerate = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(r32ui, binding = 0) uniform writeonly uimage2D uRayInfo;
uniform sampler2D uProbePos, uProbeNormal, uDepth, uNormal, uHistPos, uHistRays, uProbeScreen;
uniform sampler2D uMoved;
uniform mat4  uInvViewProj, uPrevViewProj;
uniform ivec2 uScreen, uProbes;
uniform int   uTile, uHasHistory, uImportance;
uniform uint  uPrevFrame;
uniform float uHistoryScale, uMinPdf;
shared float sSH[64][9];
shared float sValid[64], sLight[64], sBrdf[10];
shared uvec2 sRays[128];
shared uint  sSplit;
uvec2 packRay(uvec2 c, uint level, float pdf) { return uvec2(c.x | (c.y << 8u) | (level << 16u), floatBitsToUint(pdf)); }
void main() {
    ivec2 probe = ivec2(gl_WorkGroupID.xy), t = ivec2(gl_LocalInvocationID.xy);
    uint  i     = gl_LocalInvocationIndex;
    vec4  pp    = texelFetch(uProbePos, probe, 0);
    if (pp.w <= 0.0 || uImportance == 0) {
        imageStore(uRayInfo, probe * 8 + t, uvec4(uint(t.x) | (uint(t.y) << 8u) | (1u << 16u)));
        return;
    }
    vec3 pn = texelFetch(uProbeNormal, probe, 0).xyz;

    ivec2 ppx = ivec2(texelFetch(uProbeScreen, probe, 0).xy);
    vec2  off = t == ivec2(4) ? vec2(0.0) : ((vec2(t) + 0.5) / 8.0 * 2.0 - 1.0) * float(uTile);
    vec2  uv  = clamp(vec2(ppx) + 0.5 + off, vec2(0.5), vec2(uScreen) - 0.5) / vec2(uScreen);
    float dz  = textureLod(uDepth, uv, 0.0).r;
    vec3  nn  = textureLod(uNormal, uv, 0.0).xyz;
    for (int k = 0; k < 9; ++k) sSH[i][k] = 0.0;
    sValid[i] = 0.0;
    if (dz < 0.99999 && dot(nn, nn) > 1e-4 && !any(isnan(nn))) {
        nn = normalize(nn);
        vec4  w   = uInvViewProj * vec4(uv * 2.0 - 1.0, dz * 2.0 - 1.0, 1.0);
        float rel = abs(dot(pp.xyz - w.xyz / w.w, nn)) / pp.w;
        if (exp2(-10000.0 * rel * rel) > 0.1 || t == ivec2(4)) {
            float y[9];
            shBasis(nn, y);
            for (int k = 0; k < 9; ++k) sSH[i][k] = y[k] * (k == 0 ? kPi : (k < 4 ? 2.0 * kPi / 3.0 : kPi / 4.0));
            sValid[i] = 1.0;
        }
    }

    float light = 1.0;
    if (uHasHistory == 1) {
        vec3 then = pp.xyz - texelFetch(uMoved, ppx, 0).xyz;
        vec4 was = uPrevViewProj * vec4(then, 1.0);
        vec2 huv = was.xy / max(was.w, 1e-6) * 0.5 + 0.5;
        if (was.w > 0.0 && all(greaterThanEqual(huv, vec2(0.0))) && all(lessThanEqual(huv, vec2(1.0)))) {
            uint  pf = uPrevFrame % 8u;
            ivec2 pj = ivec2(vec2(float(pf) / 8.0, float(bitfieldReverse(pf) >> 16u) / 65536.0) * float(uTile));
            ivec2 b  = ivec2(floor((huv * vec2(uScreen) - 0.5 - vec2(pj)) / float(uTile)));
            vec3  l  = vec3(0.0);
            float ws = 0.0;
            for (int k = 0; k < 4; ++k) {
                ivec2 q  = clamp(b + ivec2(k & 1, k >> 1), ivec2(0), uProbes - 1);
                vec4  hp = texelFetch(uHistPos, q, 0);
                if (hp.w <= 0.0) continue;
                float rel = abs(dot(hp.xyz - then, pn)) / pp.w;
                if (exp2(-10000.0 * rel * rel) <= 0.1) continue;
                l += texelFetch(uHistRays, q * 8 + t, 0).rgb * uHistoryScale;
                ws += 1.0;
            }
            if (ws >= 4.0) light = spLum(l / ws);
        }
    }
    sLight[i] = max(light, 0.0);
    barrier();

    if (i < 9u) {
        float c = 0.0, n = 0.0;
        for (int j = 0; j < 64; ++j) c += sSH[j][i], n += sValid[j];
        sBrdf[i] = c / max(n, 1.0);
    }
    if (i == 0u) sSplit = 0u;
    barrier();
    float y[9];
    shBasis(octDir((vec2(t) + 0.5) / 8.0), y);
    float brdf = 0.0;
    for (int k = 0; k < 9; ++k) brdf += sBrdf[k] * y[k];
    brdf = max(brdf, 0.0);
    float lightSum = 0.0;
    for (int j = 0; j < 64; ++j) lightSum += sLight[j];
    float pdf = brdf * sLight[i] / max(lightSum, 1e-4) * 64.0;
    if (brdf >= uMinPdf) pdf = max(pdf, uMinPdf);
    sRays[i] = packRay(uvec2(t), 1u, pdf);
    barrier();

    uint below = 0u;
    for (uint j = 0u; j < 64u; ++j) {
        float o = uintBitsToFloat(sRays[j].y);
        if (o < pdf || (o == pdf && j > i)) ++below;
    }
    sRays[64u + below] = sRays[i];
    barrier();

    uint part = i % 3u, m = i / 3u;
    uint refine = uint(max(63 - int(m), 0));
    if (m * 3u + 2u < refine && uintBitsToFloat(sRays[64u + m * 3u + 2u].y) < uMinPdf) {
        uint  src = sRays[64u + refine].x;
        uvec2 c   = uvec2(src & 0xFFu, (src >> 8u) & 0xFFu) * 2u + uvec2((part + 1u) % 2u, (part + 1u) / 2u);
        sRays[64u + i] = packRay(c, 0u, 0.0);
        if (part == 0u) atomicAdd(sSplit, 1u);
    }
    barrier();
    if (i < sSplit) {
        uint src = sRays[127u - i].x;
        sRays[127u - i] = packRay(uvec2(src & 0xFFu, (src >> 8u) & 0xFFu) * 2u, 0u, 0.0);
    }
    barrier();
    imageStore(uRayInfo, probe * 8 + ivec2(int(i % 8u), int(i / 8u)), uvec4(sRays[64u + i].x));
}
)";

// 2. One work group a probe, one thread a ray. Along the screen first, at even steps on it up to
// ScreenFraction of it: a ray that comes behind what is shown by less than Thickness of its depth
// has met it, and brings the last frame's picture there; one that goes further behind has passed
// out of what the screen knows. From the last point the screen saw it, through the voxels; then
// the sky.
const char* kTrace = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uRays;
layout(r8, binding = 1) uniform writeonly image2D uMovingOut;
// Where the ray's light came from, in quarters: 1 the screen, 2 a voxel, 3 the world probes, 4 the sky
// (0: no ray). For the debug views and the counts.
layout(r8, binding = 2) uniform writeonly image2D uSourceOut;
uniform sampler2D   uProbePos, uProbeNormal, uDepth, uHistory, uMoved, uHistoryGeo;
uniform float uHistoryDepth;
// How sure a hit near the screen's edge is (Unreal's ComputeHitVignetteFromScreenPos).
float edgeFade(vec2 uv) { vec2 v = clamp(abs(uv * 2.0 - 1.0) * 5.0 - 4.0, 0.0, 1.0); return clamp(1.0 - dot(v, v), 0.0, 1.0); }
// What makes a ray's light one that is changing (Lumen's IsTraceMoving): it meets, on the screen,
// something that moves at another speed than its probe, by more than uMovingSpeed of the probe's
// depth a frame (r.Lumen.ScreenProbeGather.Temporal.RelativeSpeedDifferenceToConsiderLightingMoving);
// or, our own, what it meets is lit by a lamp that moved by more than that of its distance. A ray that
// meets the voxels within uMeshReach (m) counts as one that meets the meshes' own distance fields in
// Lumen (r.Lumen.TraceMeshSDFs.TraceDistance, from probes within CardTraceEndDistanceFromCamera):
// what the voxels hold stands still, so it is changing where the probe itself moves that fast. Without
// it a body running through the shade kept ten frames of the light it had left behind.
uniform float uMovingSpeed, uMeshReach;
uniform int   uMovedCount;
uniform vec4  uMovedPos[8], uMovedDir[8], uMovedBy[8];  // xyz + range; the way it points + its cone's cosine (-2: all round); m and radians it moved
// (A lamp switched on or off comes as one moved by 1e4 m or more: whether one lit p is kept in
// lampSwitched.)
bool lampSwitched = false;
bool lampMoved(vec3 p) {
    lampSwitched = false;
    bool moved   = false;
    for (int i = 0; i < uMovedCount; ++i) {
        vec3  to = p - uMovedPos[i].xyz;
        float d  = length(to);
        if (d >= uMovedPos[i].w) continue;
        if (uMovedDir[i].w > -1.5 && dot(to, uMovedDir[i].xyz) < uMovedDir[i].w * d) continue;
        if ((uMovedBy[i].x + uMovedBy[i].y * d) / max(d, 1.0) > uMovingSpeed) moved = true;
        if (uMovedBy[i].x >= 1.0e3) lampSwitched = true;
    }
    return moved;
}
uniform usampler2D  uRayInfo;
uniform samplerCube uSky;
uniform int   uHasSky, uSteps, uCone, uRcOn, uNear;
uniform float uSkyLod, uSkyScale, uHistoryScale, uFraction, uThickness, uMaxDistance, uMaxRay, uPixelScale;
uniform mat4  uViewProj, uPrevViewProj;
uniform vec2  uProj;
uniform ivec2 uScreen;
float sceneAhead(vec2 uv) { return uProj.y / (textureLod(uDepth, uv, 0.0).r * 2.0 - 1.0 + uProj.x); }
void main() {
    ivec2 probe = ivec2(gl_WorkGroupID.xy), t = ivec2(gl_LocalInvocationID.xy), at = probe * 8 + t;
    vec4  pp    = texelFetch(uProbePos, probe, 0);
    imageStore(uMovingOut, at, vec4(0.0));
    imageStore(uSourceOut, at, vec4(0.0));
    if (pp.w <= 0.0) { imageStore(uRays, at, vec4(0.0)); return; }
    vec4 pn = texelFetch(uProbeNormal, probe, 0);
    vec3 n  = pn.xyz;
    bool moving = false, switched = false;
    vec2  texel;
    float mip;
    rayInfo(texelFetch(uRayInfo, at, 0).r, texel, mip);
    vec3 d = octDir((texel + rayJitter(probe)) / mip);
    if (dot(d, n) <= 0.0) { imageStore(uRays, at, vec4(0.0)); return; }  // into its own surface
    float bias = max(2.0 * pp.w * uPixelScale, 0.005);
    vec3  o    = pp.xyz + n * bias;
    vec3  light = vec3(0.0);
    float dist  = 60000.0;
    bool  done  = false;

    float len = uMaxDistance;
    vec4  c0 = uViewProj * vec4(o, 1.0), c1 = uViewProj * vec4(o + d * len, 1.0);
    if (c1.w < 0.05) {  // ends behind the eye: as far as just before it
        len *= (c0.w - 0.05) / max(c0.w - c1.w, 1e-6);
        c1 = uViewProj * vec4(o + d * len, 1.0);
    }
    vec2  s0 = c0.xy / c0.w * 0.5 + 0.5, s1 = c1.xy / c1.w * 0.5 + 0.5;
    float pixels = max(length((s1 - s0) * vec2(uScreen)), 1e-3);
    float reach  = min(1.0, uFraction * float(max(uScreen.x, uScreen.y)) / pixels);
    float first  = min(1.5 / pixels, reach);
    float grain  = fract(52.9829189 * fract(dot(vec2(at), vec2(0.06711056, 0.00583715))) + float(uFrame % 64u) * 0.618034);
    float w0 = 1.0 / c0.w, w1 = 1.0 / c1.w;
    // (Depth ahead is even along the ray: the distance where the ray is u of the way on the screen.)
    float dw = c1.w - c0.w;
    #define DIST_AT(u) (abs(dw) > 1e-4 ? len * (1.0 / mix(w0, w1, (u)) - c0.w) / dw : len * (u))
    float seen = 0.0;  // how far the screen saw the ray in front of everything
    for (int i = 0; i < uSteps; ++i) {
        float u = mix(first, reach, (float(i) + grain) / float(uSteps));
        vec2  s = mix(s0, s1, u);
        if (any(lessThan(s, vec2(0.0))) || any(greaterThan(s, vec2(1.0)))) break;
        float scene  = sceneAhead(s);
        float behind = 1.0 / mix(w0, w1, u) - scene;
        if (behind <= 0.0) { seen = u; continue; }
        if (behind >= uThickness * scene) break;
        // Met: closer, between the last point in front and this one.
        float a = seen, b = u;
        for (int k = 0; k < 4; ++k) {
            float m = 0.5 * (a + b);
            if (1.0 / mix(w0, w1, m) - sceneAhead(mix(s0, s1, m)) > 0.0) b = m; else a = m;
        }
        float th  = DIST_AT(b);
        // Where what is there was last frame, and whether that is what the last picture shows there
        // (its depth then against the one expected: r.Lumen.ScreenProbeGather.ScreenTraces.
        // HistoryDepthTestRelativeThickness): of what something stood in front of there is no picture,
        // and the light comes from the voxels. Near the screen's edges fewer and fewer rays count.
        vec2  hit = mix(s0, s1, b);
        vec3  by  = textureLod(uMoved, hit, 0.0).xyz;
        vec4  was = uPrevViewProj * vec4(o + d * th - by, 1.0);
        vec2  old = was.xy / max(was.w, 1e-4) * 0.5 + 0.5;
        if (was.w > 0.05 && min(edgeFade(hit), edgeFade(old)) >= max(grain, 1e-3)) {
            float then = textureLod(uHistoryGeo, old, 0.0).w;
            if (then > 0.0 && abs(1.0 / then - 1.0 / was.w) < uHistoryDepth * mix(0.5, 2.0, grain)) {
                light = textureLod(uHistory, old, 0.0).rgb * uHistoryScale;
                dist  = th;
                done  = !any(isnan(light)) && !any(isinf(light));
                moving   = lampMoved(o + d * th) || abs(pn.w - length(by)) / max(pp.w, 1.0) > uMovingSpeed;
                switched = lampSwitched;
            }
        }
        break;
    }
    int src = done ? 1 : 0;
#ifdef SE_VOXELS
    if (!done) {
        int   k  = voxLevelAt(pp.xyz);
        float vs = voxSize(k >= 0 ? k : uVoxLevels - 1);
        int   lv;
        ivec3 cell;
        float th;
        // (with the radiance cache: the voxels only as far as its probes leave off, then their light)
        vec3  cached;
        float reach;
        bool  cache = uRcOn == 1 && rcSample(pp.xyz, d, rcSeen(probe), cached, reach);
        // (From the surface itself, what it meets told by its plane; NearPlanes off: from a voxel out
        // and a voxel on, whole voxels, as before.)
        float from  = max(uNear == 1 ? 0.0 : vs, DIST_AT(seen) - 2.0 * vs);
        vec3  off   = pp.xyz + n * (uNear == 1 ? bias : vs);
        if (cache && from >= reach) {
            light = cached, dist = uMaxDistance, done = true, src = 3;
        } else if (voxMarchNear(off, d, uNear == 1 ? 1.0e6 : 0.0, from, cache ? reach : uMaxDistance, lv, cell, th)) {
            // (the cone's half angle: each of the mip's texels as much of the sphere, as Lumen's)
            float tanHalf = sqrt(max(2.0 * mip * mip - 1.0, 0.0)) / max(mip * mip - 1.0, 1e-3);
            vec3  inside  = off + d * (th + 0.05 * voxSize(lv));
            light = uCone == 1 ? voxRadianceCone(lv, cell, inside, d, tanHalf * th) : voxRadiance(lv, cell, d);
            dist  = th;
            done  = true, src = 2;
            moving   = lampMoved(inside) || (pp.w < 40.0 && th <= uMeshReach && pn.w / max(pp.w, 1.0) > uMovingSpeed);
            switched = lampSwitched;
        } else if (voxBack) {
            light = vec3(0.0), dist = uMaxDistance, done = true, src = 2;
        } else if (cache) {
            light = cached, dist = uMaxDistance, done = true, src = 3;
        }
    }
#endif
    if (!done) {
        src   = 4;
        light = uHasSky == 1 ? textureLod(uSky, d, uSkyLod).rgb * uSkyScale : vec3(0.0);
    }
    float top = max(max(light.r, light.g), light.b);
    if (top > uMaxRay) light *= uMaxRay / top;
    imageStore(uRays, at, vec4(max(light, vec3(0.0)), max(dist, 1e-3)));
    imageStore(uSourceOut, at, vec4(float(src) / 4.0));
    if (uStatsOn == 1) atomicAdd(uStats[10 + src], 1u);
    // (1: its light is from a lamp switched on or off; 0.5: changing otherwise)
    if (moving) imageStore(uMovingOut, at, vec4(switched ? 1.0 : 0.5));
}
)";

// 2b. The rays into the probe's texels (Lumen's ScreenProbeCompositeTracesWithScatterCS): each ray
// goes to the texel its exact direction is nearest or to a neighbour, at random by how far from the
// texel centres it is (a bilinear dither, wrapped over the octahedron's edges), and a texel holds the
// sum of what came to it (0, 1 or more rays) and the shortest hit among them (alpha 0: none came).
const char* kComposite = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
uniform sampler2D  uRaysIn;
uniform usampler2D uRayInfo;
uniform float uMaxRay;
shared uint sAcc[64][5];
ivec2 octWrap(ivec2 q) {
    q += 1;  // in a map of 10 with a border of 1, as Lumen's OctahedralMapWrapBorder
    if (q.x < 1) { q.x = 1 - q.x; q.y = 9 - q.y; }
    if (q.x >= 9) { q.x = 9 - (q.x - 8); q.y = 9 - q.y; }
    if (q.y < 1) { q.y = 1 - q.y; q.x = 9 - q.x; }
    if (q.y >= 9) { q.y = 9 - (q.y - 8); q.x = 9 - q.x; }
    return clamp(q - 1, ivec2(0), ivec2(7));
}
void main() {
    ivec2 probe = ivec2(gl_WorkGroupID.xy), t = ivec2(gl_LocalInvocationID.xy);
    uint  i     = gl_LocalInvocationIndex;
    sAcc[i][0] = sAcc[i][1] = sAcc[i][2] = sAcc[i][3] = 0u;
    sAcc[i][4] = floatBitsToUint(60000.0);
    barrier();
    vec4 r = texelFetch(uRaysIn, probe * 8 + t, 0);
    if (r.a > 0.0) {
        vec2  texel;
        float mip;
        rayInfo(texelFetch(uRayInfo, probe * 8 + t, 0).r, texel, mip);
        vec2  g   = (texel + rayJitter(probe)) * (8.0 / mip) - 0.5;
        // (the dither: another place of the noise and other steps, so that it does not go with the rays')
        vec2  rnd = fract(blueNoise(probe + ivec2(17, 11)) + float(uFrame % 1024u) * vec2(0.6180339887, 0.4142135624));
        ivec2 q   = octWrap(ivec2(floor(g)) + ivec2(greaterThanEqual(fract(g), rnd)));
        uint  k   = uint(q.y * 8 + q.x);
        vec3  l   = r.rgb * (8.0 / mip) * (8.0 / mip);
        float top = max(max(l.r, l.g), l.b);
        if (top > uMaxRay) l *= uMaxRay / top;
        uvec3 ql = uvec3(l * (4294967295.0 / 64.0 / uMaxRay));
        atomicAdd(sAcc[k][0], ql.r);
        atomicAdd(sAcc[k][1], ql.g);
        atomicAdd(sAcc[k][2], ql.b);
        atomicOr(sAcc[k][3], 1u);
        atomicMin(sAcc[k][4], floatBitsToUint(r.a));
    }
    barrier();
    vec4 o = vec4(0.0);
    if (sAcc[i][3] != 0u)
        o = vec4(vec3(sAcc[i][0], sAcc[i][1], sAcc[i][2]) * (uMaxRay * 64.0 / 4294967295.0), uintBitsToFloat(sAcc[i][4]));
    imageStore(uOut, probe * 8 + t, o);
}
)";

// 2c. The share of each probe's rays whose light is changing (Lumen's ScreenProbeCalculateMovingCS).
const char* kMoving = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(r16f, binding = 0) uniform writeonly image2D uOut;
uniform sampler2D uMovingIn;
shared float sMove[64];
void main() {
    ivec2 probe = ivec2(gl_WorkGroupID.xy);
    sMove[gl_LocalInvocationIndex] = texelFetch(uMovingIn, probe * 8 + ivec2(gl_LocalInvocationID.xy), 0).r;
    barrier();
    if (gl_LocalInvocationIndex == 0u) {
        float mv = 0.0;
        for (int j = 0; j < 64; ++j) mv += sMove[j] > 0.25 ? 1.0 : 0.0;
        imageStore(uOut, probe, vec4(mv / 64.0));
    }
}
)";

// 3. Each ray mixed with the same ray of the four probes beside it (Lumen's FilterRadianceWithGather),
// as far as their depths agree (exp2(-1000 d^2)) and the neighbour's hit, placed along this ray's
// own direction at the neighbour's distance (no further than this ray's own), is seen from here
// within 10 degrees of it: only the parallax between the two probes counts, not their jitters.
// Where the probe's light is changing (more than 1 % of its rays) the history will be cut short, so
// more is taken from round about, as Lumen does: twelve probes (two off each way and the diagonals
// too), by their depths alone.
const char* kFilter = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
uniform sampler2D uRaysIn, uProbePos, uProbeMoving, uProbeScreen;
uniform ivec2 uProbes;
uniform int   uTile;
uniform float uFilterAngle;
void main() {
    ivec2 probe = ivec2(gl_WorkGroupID.xy), t = ivec2(gl_LocalInvocationID.xy), at = probe * 8 + t;
    vec4  me    = texelFetch(uRaysIn, at, 0);
    bool  wide  = texelFetch(uProbeMoving, probe, 0).r > 0.01;
    vec4  pp    = texelFetch(uProbePos, probe, 0);
    if (pp.w <= 0.0) { imageStore(uOut, at, vec4(0.0)); return; }
    vec3  d   = rayDir(probe, t);
    bool  has = me.a > 0.0;
    vec3  sum = has ? me.rgb : vec3(0.0);
    float ws  = has ? 1.0 : 0.0;
    const ivec2 kAround[12] = ivec2[12](ivec2(-1, 0), ivec2(1, 0), ivec2(0, -1), ivec2(0, 1), ivec2(-2, 0), ivec2(2, 0), ivec2(0, -2), ivec2(0, 2),
                                        ivec2(-1, 1), ivec2(1, 1), ivec2(-1, -1), ivec2(1, -1));
    // (an adaptive probe: round the tile it stands in, as Lumen's GetScreenTileCoord of its place)
    ivec2 tileOf = probe.y < uProbes.y ? probe : clamp((ivec2(texelFetch(uProbeScreen, probe, 0).xy) - tileJitter(uTile)) / uTile, ivec2(0), uProbes - 1);
    for (int k = 0; k < (wide ? 12 : 4); ++k) {
        ivec2 q = tileOf + kAround[k];
        if (any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, uProbes))) continue;
        vec4 qp = texelFetch(uProbePos, q, 0);
        if (qp.w <= 0.0) continue;
        vec4 other = texelFetch(uRaysIn, q * 8 + t, 0);
        if (other.a <= 0.0) continue;
        float rel  = (qp.w - pp.w) / pp.w;
        float w    = exp2(-1000.0 * rel * rel);
        if (!wide) {
            vec3  hit  = qp.xyz + d * (has ? min(other.a, me.a) : other.a);
            vec3  to   = hit - pp.xyz;
            float cosA = dot(to, d) / max(length(to), 1e-6);
            w *= clamp(1.0 - acos(clamp(cosA, -1.0, 1.0)) / radians(uFilterAngle), 0.0, 1.0);
        }
        sum += other.rgb * w;
        ws += w;
    }
    imageStore(uOut, at, vec4(ws > 0.0 ? sum / ws : vec3(0.0), me.a));
}
)";

// 4. A probe's 64 texels as third-order spherical harmonics of the light coming in, each at its
// texel's centre (each stands for 4 pi / 64 of the sphere).
const char* kProject = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uSH;
uniform sampler2D uRaysIn, uProbePos, uMovingIn;
shared vec3 sPart[64][9];
shared float sMove[64];
void main() {
    ivec2 probe = ivec2(gl_WorkGroupID.xy), t = ivec2(gl_LocalInvocationID.xy);
    uint  index = gl_LocalInvocationIndex;
    vec3  l     = texelFetch(uRaysIn, probe * 8 + t, 0).rgb;
    float y[9];
    shBasis(octDir((vec2(t) + 0.5) / 8.0), y);
    for (int i = 0; i < 9; ++i) sPart[index][i] = l * y[i];
    sMove[index] = texelFetch(uMovingIn, probe * 8 + t, 0).r;
    barrier();
    if (index < 9u) {
        vec3 c = vec3(0.0);
        for (int j = 0; j < 64; ++j) c += sPart[j][index];
        bool none = texelFetch(uProbePos, probe, 0).w <= 0.0;
        // (alpha: the share of the probe's rays whose light is changing, Lumen's ScreenProbeMoving;
        // the second texel's: the share whose light is from a lamp switched on or off)
        float mv = 0.0, sw = 0.0;
        for (int j = 0; j < 64; ++j) mv += sMove[j] > 0.25 ? 1.0 : 0.0, sw += sMove[j] > 0.75 ? 1.0 : 0.0;
        imageStore(uSH, probe * 3 + ivec2(int(index) % 3, int(index) / 3), vec4(none ? vec3(0.0) : c * (4.0 * kPi / 64.0), none ? 0.0 : (index == 1u ? sw : mv) / 64.0));
    }
}
)";

// 5. Each pixel: the four probes around it, by the bilinear weights of where they stand this frame
// (the grid moved by its jitter; the weights spread over a pixel more each side, as Lumen's
// BilinearExpand) and by how far each is from the pixel's plane, each probe's irradiance for the pixel's normal (the harmonics
// convolved with the cosine: pi, 2 pi / 3, pi / 4), divided by pi.
const char* kIntegrate = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
layout(rgba16f, binding = 1) uniform writeonly image2D uOutSpec;
uniform sampler2D uDepth, uNormal, uSH, uProbePos, uProbeScreen;
uniform usampler2D uTileHeader, uTileList;
uniform mat4  uInvViewProj;
uniform vec2  uProj;
uniform vec3  uEye;
uniform ivec2 uScreen, uProbes;
uniform int   uTile, uStochastic, uAdaptive;
vec3 irradiance(ivec2 probe, vec3 n) {
    float y[9];
    shBasis(n, y);
    vec3 e = vec3(0.0);
    for (int i = 0; i < 9; ++i) {
        float band = i == 0 ? kPi : (i < 4 ? 2.0 * kPi / 3.0 : kPi / 4.0);
        e += texelFetch(uSH, probe * 3 + ivec2(i % 3, i / 3), 0).rgb * (band * y[i]);
    }
    return max(e, vec3(0.0));
}
void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(px, uScreen))) return;
    vec2  uv    = (vec2(px) + 0.5) / vec2(uScreen);
    float depth = textureLod(uDepth, uv, 0.0).r;
    vec3  n     = textureLod(uNormal, uv, 0.0).xyz;
    if (depth >= 0.99999 || dot(n, n) < 1e-4 || any(isnan(n))) { imageStore(uOut, px, vec4(0.0)); imageStore(uOutSpec, px, vec4(0.0)); return; }
    n = normalize(n);
    vec4  w     = uInvViewProj * vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec3  p     = w.xyz / w.w;
    // (the way the surface mirrors the eye: Lumen's rough specular is the probes' light along it)
    vec3  mirrorWay = reflect(normalize(p - uEye), n);
    vec3  sumS = vec3(0.0), looseS = vec3(0.0);
    float ahead = uProj.y / (depth * 2.0 - 1.0 + uProj.x);
    ivec2 c     = max(px - tileJitter(uTile), ivec2(0));
    ivec2 p0    = min(c / uTile, max(uProbes - 2, ivec2(0)));
    vec2  f     = clamp(vec2(c - p0 * uTile + 1) / float(uTile + 2), 0.0, 1.0);
    vec3  sum = vec3(0.0), loose = vec3(0.0);
    float ws = 0.0, wl = 0.0, mv = 0.0, ml = 0.0, sw = 0.0, sl = 0.0;
    // One probe of the four, picked by its weight (Lumen's r.Lumen.ScreenProbeGather.StochasticInterpolation):
    // the weights first, then one draw. What is left is noise a pixel wide, for the history here and
    // the picture's own temporal resolve to average, where four probes mixed left it a tile wide.
    float kw[4], dw[4], bw[4];
    ivec2 qc[4];
    for (int c = 0; c < 4; ++c) {
        ivec2 q  = clamp(p0 + ivec2(c & 1, c >> 1), ivec2(0), uProbes - 1);
        vec4  qp = texelFetch(uProbePos, q, 0);
        qc[c] = q;
        bw[c] = qp.w <= 0.0 ? 0.0 : ((c & 1) == 1 ? f.x : 1.0 - f.x) * ((c >> 1) == 1 ? f.y : 1.0 - f.y);
        kw[c] = bw[c] * exp2(-200.0 * abs(dot(qp.xyz - p, n)) / ahead);
        dw[c] = bw[c] * exp2(-25.0 * abs(qp.w - ahead) / ahead);
    }
    // A corner whose probe does not lie on the pixel's surface (weight under 0.01): the adaptive probes
    // of that corner's tile instead, the one that weighs most (by its distance from the pixel's plane
    // and how near it is on the screen: Lumen's GetAdaptiveProbeInterpolationWeight).
    if (uAdaptive == 1) {
        for (int c = 0; c < 4; ++c) {
            if (kw[c] >= 0.01) continue;
            ivec2 tileAt = qc[c];
            uint  count  = min(texelFetch(uTileHeader, tileAt, 0).r, 8u);
            for (uint j = 0u; j < count; ++j) {
                uint  idx = texelFetch(uTileList, tileAt * ivec2(4, 2) + ivec2(int(j % 4u), int(j / 4u)), 0).r;
                ivec2 a   = ivec2(int(idx % uint(uProbes.x)), uProbes.y + int(idx / uint(uProbes.x)));
                vec4  ap  = texelFetch(uProbePos, a, 0);
                if (ap.w <= 0.0) continue;
                vec2  off = abs(texelFetch(uProbeScreen, a, 0).xy - vec2(px));
                float w   = exp2(-200.0 * abs(dot(ap.xyz - p, n)) / ahead) * (1.0 - clamp(min(off.x, off.y) / float(uTile), 0.0, 1.0));
                if (w > kw[c]) {
                    kw[c] = w;
                    bw[c] = max(bw[c], w);
                    dw[c] = bw[c] * exp2(-25.0 * abs(ap.w - ahead) / ahead);
                    qc[c] = a;
                }
            }
        }
    }
    float wd = 0.0;
    for (int c = 0; c < 4; ++c) ws += kw[c], wd += dw[c], wl += bw[c];
    int only = -1;
    if (uStochastic == 1) {
        bool  plane = ws > 0.01, near = !plane && wd > 1e-4;
        float u = fract(52.9829189 * fract(dot(vec2(px), vec2(0.06711056, 0.00583715))) + float(uFrame % 64u) * 0.618034) * (plane ? ws : (near ? wd : wl));
        for (int c = 0; c < 4; ++c) {
            float w = plane ? kw[c] : (near ? dw[c] : bw[c]);
            if (w <= 0.0) continue;
            only = c;
            if (u < w) break;
            u -= w;
        }
    }
    vec3  nearSum = vec3(0.0), nearS = vec3(0.0);
    float mn = 0.0, sn = 0.0;
    for (int c = 0; c < 4; ++c) {
        if (bw[c] <= 0.0 || (only >= 0 && c != only)) continue;
        ivec2 q = qc[c];
        float m = texelFetch(uSH, q * 3, 0).a, s = texelFetch(uSH, q * 3 + ivec2(1, 0), 0).a;
        vec3  e = irradiance(q, n);
        // (the one probe drawn stands for them all: by the whole weight)
        float k = only >= 0 ? ws : kw[c], d = only >= 0 ? wd : dw[c], b = only >= 0 ? wl : bw[c];
        vec3  es = irradiance(q, mirrorWay);
        sum += e * k, mv += m * k, sw += s * k, sumS += es * k;
        nearSum += e * d, mn += m * d, sn += s * d, nearS += es * d;
        loose += e * b, ml += m * b, sl += s * b, looseS += es * b;
    }
    // (None on its plane: prefer probes near the pixel's depth before falling back to all four, so
    // curved bodies and silhouettes do not pull light from a background wall metres behind them.)
    bool  usePlane = ws > 0.01, useNear = !usePlane && wd > 1e-4;
    vec3  e     = usePlane ? sum / ws : (useNear ? nearSum / wd : (wl > 0.0 ? loose / wl : vec3(0.0)));
    vec3  es    = usePlane ? sumS / ws : (useNear ? nearS / wd : (wl > 0.0 ? looseS / wl : vec3(0.0)));
    float mvOut = usePlane ? mv / ws : (useNear ? mn / wd : (wl > 0.0 ? ml / wl : 0.0));
    float swOut = usePlane ? sw / ws : (useNear ? sn / wd : (wl > 0.0 ? sl / wl : 0.0));
    if (uStatsOn == 1) {
        atomicAdd(uStats[7], 1u);
        if (ws <= 0.01) atomicAdd(uStats[6], 1u);
    }
    // (alpha: how much of the pixel's light is changing, from its probes)
    imageStore(uOut, px, vec4(e / kPi, mvOut));
    // (the reflection's alpha: how much is from a lamp switched on or off)
    imageStore(uOutSpec, px, vec4(es / kPi, swOut));
}
)";

// 6. What each pixel had: seen where it was last frame, from the four pixels there whose surface
// faces within 45 degrees and lies within 1 % of the depth expected.
// 5b. Each pixel's short range AO (Lumen's ScreenSpaceShortRangeAOCS with its horizon search, the
// ground-truth AO of Jimenez et al. 2016): in two slices of the view round the pixel, each at a random
// turn, the highest horizon on either side among three samples out to two probe tiles (nearer at the
// start, by the square of the step); a sample nearer the eye or further than ShortAoReject of the
// depth counts toward the lowest horizon by how far; the cosine-weighted share of the slice above the
// horizons.
const char* kShortAo = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(r16f, binding = 0) uniform writeonly image2D uOut;
uniform sampler2D uDepth, uNormal;
uniform mat4  uView, uInvProj;
uniform ivec2 uScreen;
uniform float uReach, uReject;
uniform int   uOn;
vec3 viewAt(vec2 uv) {
    vec4 v = uInvProj * vec4(uv * 2.0 - 1.0, textureLod(uDepth, uv, 0.0).r * 2.0 - 1.0, 1.0);
    return v.xyz / v.w;
}
void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(px, uScreen))) return;
    vec2  uv    = (vec2(px) + 0.5) / vec2(uScreen);
    float depth = textureLod(uDepth, uv, 0.0).r;
    vec3  wn    = textureLod(uNormal, uv, 0.0).xyz;
    if (uOn == 0 || depth >= 0.99999 || dot(wn, wn) < 1e-4 || any(isnan(wn))) { imageStore(uOut, px, vec4(1.0)); return; }
    vec3  P     = viewAt(uv);
    float ahead = -P.z;
    vec3  V     = -normalize(P);
    vec3  N     = normalize(mat3(uView) * normalize(wn));
    float invFg = 1.0 / (ahead * uReject);
    float ign   = fract(52.9829189 * fract(dot(vec2(px), vec2(0.06711056, 0.00583715))));
    vec2  rnd   = fract(vec2(ign) + float(uFrame % 64u) * vec2(0.618034, 0.754878) + vec2(0.0, 0.5));
    float vis   = 0.0;
    const float kSlices = 2.0, kSteps = 3.0;
    for (float s = 0.0; s < kSlices; s += 1.0) {
        float phi   = (s + rnd.x) / kSlices * kPi;
        vec3  dir   = vec3(cos(phi), sin(phi), 0.0);
        vec3  ortho = dir - dot(dir, V) * V;
        vec3  axis  = normalize(cross(ortho, V));
        vec3  pn    = N - axis * dot(N, axis);
        float pl    = length(pn);
        float cosN  = clamp(dot(pn, V) / max(pl, 1e-6), 0.0, 1.0);
        float na    = sign(dot(ortho, pn)) * acos(cosN);
        float low0 = cos(na + 0.5 * kPi), low1 = cos(na - 0.5 * kPi);
        float h0 = low0, h1 = low1;
        for (float k = 0.0; k < kSteps; k += 1.0) {
            float f   = (k + fract(rnd.y + (s + k * kSteps) * 0.618034)) / kSteps;
            vec2  off = (f * f * uReach + 1.0) * dir.xy;
            for (int side = 0; side < 2; ++side) {
                vec2 q = (vec2(px) + 0.5 + (side == 0 ? off : -off)) / vec2(uScreen);
                if (any(lessThan(q, vec2(0.0))) || any(greaterThan(q, vec2(1.0)))) continue;
                vec3  delta = viewAt(q) - P;
                float c     = dot(delta / max(length(delta), 1e-6), V);
                float low   = side == 0 ? low0 : low1;
                c = mix(c, low, clamp(abs(delta.z) * invFg, 0.0, 1.0));
                if (side == 0) h0 = max(h0, c); else h1 = max(h1, c);
            }
        }
        float a0 = -acos(clamp(h1, -1.0, 1.0)), a1 = acos(clamp(h0, -1.0, 1.0));
        float arc0 = (cosN + 2.0 * a0 * sin(na) - cos(2.0 * a0 - na)) / 4.0;
        float arc1 = (cosN + 2.0 * a1 * sin(na) - cos(2.0 * a1 - na)) / 4.0;
        vis += pl * (arc0 + arc1);
    }
    imageStore(uOut, px, vec4(clamp(vis / kSlices, 0.03, 1.0)));
}
)";

const char* kTemporal = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
layout(rgba16f, binding = 1) uniform writeonly image2D uOutGeo;
layout(r16f, binding = 2) uniform writeonly image2D uOutFrames;
layout(rgba16f, binding = 3) uniform writeonly image2D uOutSpec;
// r: how much the light shown changed from the history, of the history; g: the frames kept, of
// uMaxFrames; b: the fast update amount; a: 1 where the history was lost (0.75: and begun from its surroundings').
layout(rgba16f, binding = 4) uniform writeonly image2D uOutDebug;
uniform sampler2D uNow, uHistory, uHistoryGeo, uDepth, uNormal, uAo, uFrames, uNowSpec, uHistorySpec, uMoved;
uniform mat4  uInvViewProj, uPrevViewProj, uPrevInvViewProj;
uniform int   uBorrow;
uniform vec2  uProj;
uniform ivec2 uScreen;
uniform float uHistoryScale, uHistoryDistance, uFastFraction, uMaxFast;
uniform int   uCutSwitched;
uniform vec3  uEye;
uniform int   uMaxFrames, uHistoryValid;
void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(px, uScreen))) return;
    vec2  uv    = (vec2(px) + 0.5) / vec2(uScreen);
    float depth = textureLod(uDepth, uv, 0.0).r;
    vec3  n     = textureLod(uNormal, uv, 0.0).xyz;
    if (depth >= 0.99999 || dot(n, n) < 1e-4 || any(isnan(n))) {
        imageStore(uOut, px, vec4(0.0, 0.0, 0.0, 1.0));
        imageStore(uOutGeo, px, vec4(0.0));
        imageStore(uOutFrames, px, vec4(0.0));
        imageStore(uOutSpec, px, vec4(0.0));
        imageStore(uOutDebug, px, vec4(0.0));
        return;
    }
    n = normalize(n);
    float aoNow = texelFetch(uAo, px, 0).r;
    vec4  w     = uInvViewProj * vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec3  p     = w.xyz / w.w;
    float ahead = uProj.y / (depth * 2.0 - 1.0 + uProj.x);
    vec4  nowM  = texelFetch(uNow, px, 0);
    vec3  now   = nowM.rgb;
    vec4  nowSM = texelFetch(uNowSpec, px, 0);
    vec3  had   = vec3(0.0), hadS = vec3(0.0), nowS = nowSM.rgb;
    float frames = 0.0, ws = 0.0, aoHad = 0.0, fastHad = 0.0;
    // Where the light is changing the history is cut short (Lumen's fast update mode): by the share of
    // the pixel's light that is changing over FractionOfLightingMovingForFastUpdateMode, no more than
    // MaxFastUpdateModeAmount; kept a frame on round where what moved was.
    float fast = clamp(nowM.a / uFastFraction, 0.0, 1.0);
    fast = clamp(min((fast - 0.2) / 0.8, uMaxFast), 0.0, 1.0);
    float fastNow = fast;
    bool  lost = false, borrowed = false;
    if (uHistoryValid == 1) {
        // (where the surface was: what moved by itself is followed)
        vec4 was = uPrevViewProj * vec4(p - texelFetch(uMoved, px, 0).xyz, 1.0);
        vec2 old = was.xy / max(was.w, 1e-4) * 0.5 + 0.5;
        float noise = fract(52.9829189 * fract(dot(vec2(px), vec2(0.06711056, 0.00583715))) + float(uFrame % 64u) * 0.618034);
        if (was.w > 0.05 && all(greaterThan(old, vec2(0.0))) && all(lessThan(old, vec2(1.0)))) {
            float limit = uHistoryDistance * mix(0.5, 1.5, noise) / clamp(dot(normalize(uEye - p), n), 0.1, 1.0);
            vec2  at = old * vec2(uScreen) - 0.5;
            ivec2 b  = ivec2(floor(at));
            vec2  f  = at - vec2(b);
            for (int j = 0; j <= 1; ++j)
                for (int i = 0; i <= 1; ++i) {
                    ivec2 q = clamp(b + ivec2(i, j), ivec2(0), uScreen - 1);
                    vec4  g = texelFetch(uHistoryGeo, q, 0);
                    if (g.w <= 0.0 || dot(g.xyz, n) < 0.7071 || abs(g.w - was.w) >= limit * was.w) continue;
                    float k = (i == 1 ? f.x : 1.0 - f.x) * (j == 1 ? f.y : 1.0 - f.y);
                    vec4  h = texelFetch(uHistory, q, 0);
                    // (frames kept, and 32 x the fast update amount in fifteenths)
                    float v = texelFetch(uFrames, q, 0).r, fa = floor(v / 32.0);
                    hadS += texelFetch(uHistorySpec, q, 0).rgb * k;
                    had += h.rgb * k, aoHad += h.a * k, frames += (v - 32.0 * fa) * k, fastHad += fa / 15.0 * k, ws += k;
                }
        }
        lost = ws <= 1e-3;
        if (lost && uBorrow == 1 && was.w > 0.05) {
            // Something stood in front of it, or it was off the screen: there is no history of it, and one
            // frame's light is off by a third in patches. Begun from that alone, each strip a moving body
            // uncovered stood out beside the wall it belongs to: its outline, again and again behind it.
            // It is begun from the light the same surface had round about (the same plane and normal),
            // the nearest and the longest gathered counting most, on five rings of up to 96 pixels.
            vec3 then = p - texelFetch(uMoved, px, 0).xyz;
            vec2 mid  = old * vec2(uScreen);
            float sum = 0.0;
            for (int r = 0; r < 5; ++r) {
                float reach = 6.0 * float(1 << r) * mix(0.75, 1.25, fract(noise * 7.31 + 0.37 * float(r)));
                for (int k = 0; k < 12; ++k) {  // (turned and stretched by chance: the rings do not show)
                    float a = 6.2831853 * (float(k) + noise + 0.5 * float(r & 1)) / 12.0;
                    ivec2 q = ivec2(floor(mid + reach * vec2(cos(a), sin(a))));
                    if (any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, uScreen))) continue;
                    vec4 g = texelFetch(uHistoryGeo, q, 0);
                    if (g.w <= 0.0 || dot(g.xyz, n) < 0.95) continue;
                    vec4 h = uPrevInvViewProj * vec4((vec2(q) + 0.5) / vec2(uScreen) * 2.0 - 1.0, uProj.y / g.w - uProj.x, 1.0);
                    if (abs(dot(h.xyz / h.w - then, n)) > 0.01 * was.w) continue;
                    float v = texelFetch(uFrames, q, 0).r, kf = v - 32.0 * floor(v / 32.0);
                    float by = kf * kf / (reach * reach);
                    had += texelFetch(uHistory, q, 0).rgb * by, hadS += texelFetch(uHistorySpec, q, 0).rgb * by;
                    frames += kf * by, sum += by;
                }
            }
            if (sum > 1e-5) {
                // One surface, but not one light: the ground goes on through a door, and what came into
                // view outside had the room's light on it. The more it differs from this frame's own (off by
                // a third at most, but for that) the less of it is kept.
                vec3  a   = had / sum * uHistoryScale, d = abs(a - now);
                float off = max(max(d.r, d.g), d.b) / max(max(max(max(a.r, a.g), a.b), max(max(now.r, now.g), now.b)), 1e-5);
                had /= sum, hadS /= sum, ws = 1.0, borrowed = true;
                frames = min(frames / sum, 0.6 * float(uMaxFrames)) * (1.0 - smoothstep(0.3, 0.6, off));
            }
        }
    }
    vec3  result = now;
    float kept   = 0.0, ao = aoNow, changed = 0.0;
    if (ws > 1e-3) {
        had /= ws;
        kept = min(floor(frames / ws + 0.5), float(uMaxFrames));
        fast = max(fast, min(fastHad / ws, uMaxFast));
        kept = min(kept, (1.0 - fast) * float(uMaxFrames));
        // Light from a lamp switched on or off (a shot's flash, for one frame): what the history holds
        // is another light, not the same one moved, so it is cut by the same share but with no frame
        // kept at the most. (Lumen keeps a frame where the light moves, MaxFastUpdateModeAmount: a
        // flash's bounce stayed half the next frame and a tenth four frames on.)
        float gone = uCutSwitched == 1 ? clamp((clamp(nowSM.a / uFastFraction, 0.0, 1.0) - 0.2) / 0.8, 0.0, 1.0) : 0.0;
        kept = min(kept, (1.0 - gone) * float(uMaxFrames));
        result = mix(had * uHistoryScale, now, 1.0 / (1.0 + kept));
        changed = abs(spLum(result) - spLum(had * uHistoryScale)) / max(spLum(had * uHistoryScale), 0.02);
        nowS   = mix(hadS / ws * uHistoryScale, nowS, 1.0 / (1.0 + kept));
        // (the AO's history held within one deviation of the new AO round the pixel, as Lumen's
        // ShortRangeAO.Temporal.NeighborhoodClampScale 1)
        float m1 = 0.0, m2 = 0.0;
        for (int j = -1; j <= 1; ++j)
            for (int i = -1; i <= 1; ++i) {
                float a = texelFetch(uAo, clamp(px + ivec2(i, j), ivec2(0), uScreen - 1), 0).r;
                m1 += a, m2 += a * a;
            }
        m1 /= 9.0, m2 /= 9.0;
        float dev = sqrt(max(m2 - m1 * m1, 0.0));
        if (!borrowed) ao = mix(clamp(aoHad / ws, m1 - dev, m1 + dev), aoNow, 1.0 / (1.0 + kept));
        if (uStatsOn == 1) {
            // (Sums, read as one over the other: the change for the light there is, not for the dark.)
            float h = spLum(had * uHistoryScale);
            atomicAdd(uStats[5], uint(min(h, 2.0) * 1000.0 + 0.5));
            if (ws < 0.999) atomicAdd(uStats[2], 1u);
            atomicAdd(uStats[3], uint(min(abs(spLum(now) - h), 2.0) * 1000.0 + 0.5));
            atomicAdd(uStats[4], uint(min(abs(spLum(result) - h), 2.0) * 1000.0 + 0.5));
            if (fast > 0.0) atomicAdd(uStats[16], uint(min(abs(spLum(result) - h), 2.0) * 1000.0 + 0.5));
        }
    }
    if (uStatsOn == 1) {
        atomicAdd(uStats[0], 1u);
        atomicAdd(uStats[8], uint(clamp(ao, 0.0, 1.0) * 1000.0 + 0.5));
        atomicAdd(uStats[9], uint(clamp(aoNow, 0.0, 1.0) * 1000.0 + 0.5));
        if (lost) atomicAdd(uStats[1], 1u);
        if (fast > 0.0) atomicAdd(uStats[15], 1u);
    }
    imageStore(uOutDebug, px, vec4(changed, kept / float(uMaxFrames), fast, lost ? (borrowed ? 0.75 : 1.0) : 0.0));
    imageStore(uOut, px, vec4(result, ao));
    imageStore(uOutSpec, px, vec4(nowS, 1.0));
    imageStore(uOutGeo, px, vec4(n, ahead));
    imageStore(uOutFrames, px, vec4(floor(min(kept + 1.0, float(uMaxFrames)) + 0.5) + 32.0 * ceil(fastNow * 15.0)));
}
)";

// The debug views of the voxels: for each pixel, the voxel its surface lies in (at the surface, or
// half a voxel in or out along the normal: a surface on a voxel's face is in either), its light (2)
// or colour (3) on the sides facing the eye, or which level it is in (6). uView 0: counts only.
const char* kSurface = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
layout(std430, binding = 3) buffer StatsBuffer { uint uStats[20]; };
uniform sampler2D  uDepth, uNormal;
uniform sampler3D  uVoxAlbedo;
uniform mat4  uInvViewProj;
uniform vec3  uEye;
uniform ivec2 uScreen;
uniform int   uView, uStatsOn;
void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(px, uScreen))) return;
    vec2  uv    = (vec2(px) + 0.5) / vec2(uScreen);
    float depth = textureLod(uDepth, uv, 0.0).r;
    vec4  nw    = textureLod(uNormal, uv, 0.0);
    vec3  n     = nw.xyz;
    if (depth >= 0.99999 || dot(n, n) < 1e-4 || any(isnan(n))) {
        if (uView != 0) imageStore(uOut, px, vec4(0.0));
        return;
    }
    n = normalize(n);
    vec4 w = uInvViewProj * vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec3 p = w.xyz / w.w, d = normalize(p - uEye);
    int  k = voxLevelAt(p);
    if (k < 0) {  // dark grey: outside every level
        if (uView != 0) imageStore(uOut, px, vec4(0.03, 0.03, 0.03, 1.0));
        return;
    }
    float s = uVoxLevel[k].w;
    ivec3 c = ivec3(0);
    uint  m = 0u;
    for (int i = 0; i < 3 && m == 0u; ++i) {
        vec3 q = p + n * ((i == 0 ? 0.0 : i == 1 ? -0.5 : 0.5) * s);
        c = ivec3(floor((q - uVoxLevel[k].xyz) / s));
        m = texelFetch(uVoxMask, ivec3(c.x, c.y, c.z + k * uVoxRes), 0).r;
    }
    // (the G-buffer's speed: what moves is left out of the voxels on purpose)
    bool moves = max(-nw.w, 0.0) > 0.0005;
    if (uStatsOn == 1) atomicAdd(uStats[m != 0u ? 17 : moves ? 19 : 18], 1u);
    if (uView == 0) return;
    if (m == 0u) {  // no voxel: yellow where the surface moves (meant), red where it stands still (a gap)
        imageStore(uOut, px, moves ? vec4(1.0, 0.8, 0.0, 1.0) : vec4(1.0, 0.0, 0.0, 1.0));
        return;
    }
    vec3 shown = vec3(0.0);
    if (uView == 6) {  // the level: green the finest, then cyan, blue, violet
        const vec3 kLevel[4] = vec3[4](vec3(0.1, 0.8, 0.2), vec3(0.1, 0.7, 0.8), vec3(0.2, 0.3, 0.9), vec3(0.6, 0.3, 0.9));
        ivec3 lines = c & 1;
        shown = kLevel[clamp(k, 0, 3)] * ((lines.x ^ lines.y ^ lines.z) == 1 ? 1.0 : 0.7);
    } else if (uView == 2) shown = voxRadiance(k, c, d);
    else {
        float ws = 0.0;
        for (int a = 0; a < 3; ++a) {
            int side = 2 * a + (d[a] > 0.0 ? 0 : 1);
            if ((m & (1u << uint(side))) != 0u) {
                shown += d[a] * d[a] * texelFetch(uVoxAlbedo, ivec3(c.x + side * uVoxRes, c.y, c.z + k * uVoxRes), 0).rgb;
                ws += d[a] * d[a];
            }
        }
        shown = ws > 1e-3 ? shown / ws : vec3(0.0, 1.0, 1.0);  // cyan: no side faces the eye
    }
    imageStore(uOut, px, vec4(shown, 1.0));
}
)";

// The world probes' cache (gi::RadianceCache) as it is after this frame's update, for views 18 to 20.
// 18: the light it holds for the surface under each pixel: 16 directions spread by the cosine round
// the normal, each from the probes round the place that exist and are traced, whatever stands between
// (the gather itself leaves out those its screen probe does not see). Dim magenta: none there.
// 19: how old that light is: the oldest of the eight probes round the place, green traced this frame,
// yellow a round of the schedule ago (uRound frames), red two rounds and over, of those that have light;
// magenta stripes where some of the eight are missing or not yet traced, wider the more (all magenta:
// none has light yet); dark violet where there is none (nothing reads the cache there); dark grey
// outside every grid. A cell in two is darker, and each coarser grid.
// 20: the atlas itself, square in the middle of the screen: the first uShown x uShown probes, a tile
// each (uRcRes texels a side, octahedral), the tiles of free probes black, texels with no light (met something nearer than the
// probe's own cell) dark blue.
const char* kCacheView = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
uniform sampler2D uDepth, uNormal;
uniform mat4  uInvViewProj;
uniform ivec2 uScreen;
uniform int   uView, uRound, uShown;
uniform uint  uFrameNo;
// A probe of the eight round g (in cells of grid c): its place in the list + 1, 0 none; traced: it has light.
uint cvProbe(ivec3 a, int c, out bool traced) {
    traced = false;
    uint v = rcIndirect[rcSlot(a, c)];
    if (v == 0u || v == kTaken || rcProbes[v - 1u].cell != ivec4(a, c)) return 0u;
    traced = rcProbes[v - 1u].state.y != 0u;
    return v;
}
void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(px, uScreen))) return;
    if (uView == 20) {
        // (the first uShown x uShown probes of the list, the lowest first: they are given out from there)
        int   side = min(uScreen.x, uScreen.y);
        ivec2 in1  = px - (uScreen - side) / 2;
        vec3  shown = vec3(0.0);
        if (all(greaterThanEqual(in1, ivec2(0))) && all(lessThan(in1, ivec2(side)))) {
            vec2  g  = vec2(in1) * float(uShown) / float(side);
            ivec2 of = min(ivec2(g), ivec2(uShown - 1));
            int   q  = of.y * uShown + of.x;
            ivec2 at = ivec2(q % uRcSide, q / uRcSide) * uRcRes + min(ivec2(fract(g) * float(uRcRes)), ivec2(uRcRes - 1));
            if (q < uRcSide * uRcSide && rcProbes[q].cell.w >= 0) {
                vec4 t = texelFetch(uRcAtlasMap, at, 0);
                shown  = t.a > 0.0 ? t.rgb : vec3(0.0, 0.0, 0.004);
            }
        }
        imageStore(uOut, px, vec4(shown, 1.0));
        return;
    }
    vec2  uv    = (vec2(px) + 0.5) / vec2(uScreen);
    float depth = textureLod(uDepth, uv, 0.0).r;
    vec3  n     = textureLod(uNormal, uv, 0.0).xyz;
    if (depth >= 0.99999 || dot(n, n) < 1e-4 || any(isnan(n))) { imageStore(uOut, px, vec4(0.0)); return; }
    n = normalize(n);
    vec4 w = uInvViewProj * vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec3 p = w.xyz / w.w, g;
    int  c = rcClipmap(p, g);
    if (c < 0) { imageStore(uOut, px, vec4(0.03, 0.03, 0.03, 1.0)); return; }
    ivec3 lo = ivec3(floor(g - 0.5));
    vec3  f  = g - 0.5 - vec3(lo);
    uint  at8[8];
    int   none = 0, never = 0;
    uint  oldest = 0u;
    for (int k = 0; k < 8; ++k) {
        bool traced;
        at8[k] = cvProbe(uRcCorner[c].xyz + lo + ivec3(k & 1, (k >> 1) & 1, k >> 2), c, traced);
        if (at8[k] == 0u) ++none;
        else if (!traced) ++never, at8[k] = 0u;
        else oldest = max(oldest, uFrameNo - rcProbes[at8[k] - 1u].state.y);
    }
    vec3 shown;
    if (uView == 19) {
        if (none + never == 8) shown = none == 8 ? vec3(0.10, 0.0, 0.14) : vec3(0.9, 0.0, 0.9);
        else {
            float t = float(oldest) / float(max(uRound, 1));
            shown   = t < 1.0 ? vec3(t, 0.8, 0.1) : vec3(0.9, max(0.8 * (2.0 - t), 0.0), 0.05);
            // (stripes of magenta, wider the more of the eight are missing or not yet traced)
            if (fract((float(px.x) + float(px.y)) / 16.0) < float(none + never) / 16.0) shown = vec3(0.9, 0.0, 0.9);
        }
        ivec3 cell = ivec3(floor(g));
        if (((cell.x ^ cell.y ^ cell.z) & 1) == 1) shown *= 0.8;
        shown *= 1.0 - 0.12 * float(c);
    } else {
        vec3  u = normalize(abs(n.y) < 0.9 ? cross(n, vec3(0.0, 1.0, 0.0)) : cross(n, vec3(1.0, 0.0, 0.0))), v = cross(n, u);
        vec3  sum = vec3(0.0);
        float all1 = 0.0;
        for (int i = 0; i < 16; ++i) {
            float r2 = (float(i % 4) + 0.5) / 4.0, a = 6.2831853 * (float(i / 4) + 0.5) / 4.0;
            vec3  d  = normalize(sqrt(r2) * (cos(a) * u + sin(a) * v) + sqrt(1.0 - r2) * n);
            for (int k = 0; k < 8; ++k) {
                if (at8[k] == 0u) continue;
                vec3 t = mix(vec3(1.0) - f, f, vec3(k & 1, (k >> 1) & 1, k >> 2));
                vec4 l = rcProbeLight(at8[k] - 1u, d) * (t.x * t.y * t.z);
                sum += l.rgb, all1 += l.a;
            }
        }
        shown = all1 > 1e-4 ? sum / all1 : vec3(0.05, 0.0, 0.05);
    }
    imageStore(uOut, px, vec4(shown, 1.0));
}
)";

// The debug views of the gather itself: 7 where the rays of the probe nearest each pixel got their
// light (red the screen, green the voxels and the world probes, blue the sky); 8 how much the light
// shown changed from the last frame's (black none, red 10 %, yellow 20 % and over); 9 the history
// (green by the frames kept, blue by the fast update, red where it was lost); 10 the surfaces the
// gather is given (the G-buffer's normal as a colour; black: none there, the sky; magenta: a normal
// that is not a number; red: no normal). 13 to 17: the header.
const char* kGatherView = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
uniform sampler2D uDepth, uSource, uDebug, uNormal, uPicture, uGi, uMoved, uVoxels, uAge, uTraced, uFiltered, uNow, uProbePos, uProbeScreen;
uniform ivec2 uScreen, uProbes;
uniform vec2  uProj;
uniform int   uView, uTile;
float aheadAt(ivec2 q) { return uProj.y / (texelFetch(uDepth, q, 0).r * 2.0 - 1.0 + uProj.x); }
// The grid's probe that stands nearest the pixel on the screen, whatever surface it is on (-1: none
// round it; the adaptive probes are left out).
ivec2 nearestProbe(ivec2 px) {
    ivec2 tile = px / uTile, best = ivec2(-1);
    float near = 1.0e9;
    for (int j = -1; j <= 1; ++j)
        for (int i = -1; i <= 1; ++i) {
            ivec2 q = tile + ivec2(i, j);
            if (any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, uProbes)) || texelFetch(uProbePos, q, 0).w <= 0.0) continue;
            vec2  off = texelFetch(uProbeScreen, q, 0).xy - vec2(px);
            float by  = dot(off, off);
            if (by < near) near = by, best = q;
        }
    return best;
}
// What the integrate pass would make of one probe's 64 texels alone for a surface facing n: the harmonics of
// the project pass and their cosine, over pi.
vec3 gathered(ivec2 probe, vec3 n, bool filtered) {
    float yn[9], yd[9];
    shBasis(n, yn);
    vec3 e = vec3(0.0);
    for (int j = 0; j < 64; ++j) {
        ivec2 t = ivec2(j & 7, j >> 3), at = probe * 8 + t;
        shBasis(octDir((vec2(t) + 0.5) / 8.0), yd);
        float w = 0.0;
        for (int i = 0; i < 9; ++i) w += (i == 0 ? kPi : (i < 4 ? 2.0 * kPi / 3.0 : kPi / 4.0)) * yn[i] * yd[i];
        e += (filtered ? texelFetch(uFiltered, at, 0).rgb : texelFetch(uTraced, at, 0).rgb) * w;
    }
    return max(e * (4.0 * kPi / 64.0), vec3(0.0)) / kPi;
}
void main() {
    ivec2 to = ivec2(gl_GlobalInvocationID.xy), px = to;
    if (any(greaterThanEqual(to, uScreen))) return;
    int view = uView;
    if (view == 17) {
        const int kSix[6] = int[6](15, 1, 5, 2, 13, 14);  // (rows from the bottom)
        ivec2 cell = uScreen / 3, in6 = to - ivec2(0, (uScreen.y - 2 * cell.y) / 2);
        ivec2 c    = in6 / max(cell, ivec2(1));
        if (in6.y < 0 || c.x > 2 || c.y > 1) { imageStore(uOut, to, vec4(0.0, 0.0, 0.0, 1.0)); return; }
        view = kSix[c.y * 3 + c.x];
        px   = min((in6 - c * cell) * 3 + 1, uScreen - 1);
    }
    if (view == 20) { imageStore(uOut, to, vec4(texelFetch(uVoxels, px, 0).rgb, 1.0)); return; }  // (the cache's atlas: not the scene)
    if (texelFetch(uDepth, px, 0).r >= 0.99999) { imageStore(uOut, to, vec4(texelFetch(uPicture, px, 0).rgb, 1.0)); return; }
    vec3  shown = vec3(0.0);
    float alpha = 1.0;
    vec4 gi    = texelFetch(uGi, px, 0), d = texelFetch(uDebug, px, 0);
    if (view == 1) shown = gi.rgb;
    else if (view == 4) shown = vec3(gi.a);
    else if (view == 5) shown = gi.rgb * gi.a;
    else if (view == 2 || view == 3 || view == 6 || view == 18 || view == 19) shown = texelFetch(uVoxels, px, 0).rgb;
    else if (view == 10) {
        vec3 n = texelFetch(uNormal, px, 0).xyz;
        shown  = any(isnan(n)) ? vec3(1.0, 0.0, 1.0) : dot(n, n) < 1e-4 ? vec3(1.0, 0.0, 0.0) : normalize(n) * 0.5 + 0.5;
    } else if (view == 13 || view == 14) {
        ivec2 probe = nearestProbe(px);
        vec3  n     = texelFetch(uNormal, px, 0).xyz;
        if (probe.x >= 0 && dot(n, n) > 1e-4 && !any(isnan(n))) shown = gathered(probe, normalize(n), view == 14);
    } else if (view == 15) {
        shown = texelFetch(uNow, px, 0).rgb;
    } else if (view == 16) {
        ivec2 probe = nearestProbe(px);
        float top = 0.0, sum = 0.0;
        for (int j = 0; j < 64 && probe.x >= 0; ++j) {
            float l = spLum(texelFetch(uTraced, probe * 8 + ivec2(j & 7, j >> 3), 0).rgb);
            top = max(top, l), sum += l;
        }
        alpha   = sum > 0.0 ? top * 64.0 / sum : 1.0;
        float h = clamp(log2(alpha) / 2.0, 0.0, 3.0);  // 1, 4, 16, 64 at 0, 1, 2, 3
        shown   = h < 1.0 ? vec3(0.0, 0.0, h) : h < 2.0 ? vec3(0.0, h - 1.0, 2.0 - h) : vec3(h - 2.0, 3.0 - h, 0.0);
    } else if (view == 7) {
        ivec2 probe = clamp(px / uTile, ivec2(0), uProbes - 1);
        vec4  from  = vec4(0.0);
        for (int j = 0; j < 8; ++j)
            for (int i = 0; i < 8; ++i) {
                int s = int(texelFetch(uSource, probe * 8 + ivec2(i, j), 0).r * 4.0 + 0.5);
                if (s > 0) from[s - 1] += 1.0;
            }
        shown = vec3(from.x, from.y + from.z, from.w) / max(from.x + from.y + from.z + from.w, 1.0);
    } else if (view == 11) {
        // What was uncovered in the last 32 frames, against the same surface round it that was not: the
        // rest is plain grey, so that only a trail has a colour.
        float ahead = aheadAt(px), sum = 0.0, w = 0.0;
        vec3  mine  = normalize(texelFetch(uNormal, px, 0).xyz);
        shown = vec3(0.10 + 0.10 * abs(mine.y) + 0.05 * abs(mine.x));
        if (texelFetch(uAge, px, 0).g < 32.0) {
            for (int r = 0; r < 6; ++r)
                for (int k = 0; k < 16; ++k) {
                    float a = 6.2831853 * (float(k) + 0.5 * float(r & 1)) / 16.0, reach = 6.0 * float(1 << r);
                    ivec2 q = px + ivec2(reach * vec2(cos(a), sin(a)));
                    if (any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, uScreen)) || texelFetch(uAge, q, 0).g < 32.0) continue;
                    if (dot(texelFetch(uNormal, q, 0).xyz, mine) < 0.95 || abs(aheadAt(q) - ahead) > 0.002 * reach * ahead) continue;
                    sum += spLum(texelFetch(uGi, q, 0).rgb) / (reach * reach), w += 1.0 / (reach * reach);
                }
            float off = w > 0.0 ? clamp((spLum(gi.rgb) * w / max(sum, 1e-6) - 1.0) / 0.2, -1.0, 1.0) : 0.0;
            shown += off > 0.0 ? vec3(off, 0.0, 0.0) : vec3(0.0, -0.4 * off, -off);
        }
    } else if (view == 12) {
        float by = length(texelFetch(uMoved, px, 0).xyz);
        shown = d.a > 0.9 ? vec3(1.0, 0.0, 0.0) : d.a > 0.5 ? vec3(1.0, 0.35, 0.0) : vec3(0.9, 0.7, 0.0) * (1.0 - clamp(d.g, 0.0, 1.0));
        shown += vec3(0.0, 0.0, clamp(sqrt(by * 50.0), 0.0, 1.0));
    } else if (view == 8) {
        float h = clamp(d.r * 5.0, 0.0, 1.0);
        shown = vec3(min(h * 2.0, 1.0), max(h * 2.0 - 1.0, 0.0), 0.0);
    } else shown = d.a > 0.5 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, d.g, d.b);
    imageStore(uOut, to, vec4(shown, alpha));
}
)";

std::shared_ptr<ComputeShader> Make(const std::string& body, const char* name) {
    auto shader = std::make_shared<ComputeShader>();
    if (!shader->LoadFromSource("#version 430 core\n" + body)) {
        SE_LOG_ERROR("[screen probes] the {} shader did not build", name);
        return nullptr;
    }
    shader->SetLabel(std::string("screen probes: ") + name);
    return shader;
}

uint32_t Make2D(GLenum format, int w, int h) {
    uint32_t tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, format, w, h);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    return tex;
}

void Bind2D(int unit, uint32_t tex) {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, tex);
}

}  // namespace

ScreenProbeGather::ScreenProbeGather() = default;
ScreenProbeGather::~ScreenProbeGather() { Shutdown(); }

bool ScreenProbeGather::Init() {
    const std::string common = std::string(kCommon) + ShaderPreprocessor::ProcessFile("assets/shaders/include/blue_noise.glsl") + kCommonTail;
    place_     = Make(common + kPlace, "place");
    mark_      = Make(common + kMark, "adaptive mark");
    spawn_     = Make(common + kSpawn, "adaptive spawn");
    generate_  = Make(common + kGenerate, "rays");
    trace_     = Make("#define SE_VOXELS\n" + std::string(gi::VoxelLighting::TraceGlsl()) + gi::VoxelLighting::NearGlsl() + gi::RadianceCache::SampleGlsl() + common + kTrace, "trace");
    traceScreen_ = Make(common + kTrace, "screen trace");
    composite_ = Make(common + kComposite, "composite");
    filter_    = Make(common + kFilter, "filter");
    movingShare_ = Make(common + kMoving, "moving share");
    project_   = Make(common + kProject, "harmonics");
    integrate_ = Make(common + kIntegrate, "integrate");
    temporal_  = Make(common + kTemporal, "temporal");
    shortAo_   = Make(common + kShortAo, "short range AO");
    surface_   = Make(std::string(gi::VoxelLighting::TraceGlsl()) + kSurface, "voxel view");
    cacheView_ = Make(std::string(gi::RadianceCache::SampleGlsl()) + kCacheView, "cache view");
    gatherView_ = Make(common + kGatherView, "gather view");
    ready_     = place_ && generate_ && trace_ && traceScreen_ && composite_ && filter_ && project_ && integrate_ && temporal_ && shortAo_ && movingShare_ && mark_ && spawn_;
    return ready_;
}

void ScreenProbeGather::Destroy() {
    if (statsBuffer_) glDeleteBuffers(1, &statsBuffer_), statsBuffer_ = 0;
    if (adaptiveBuffer_) glDeleteBuffers(1, &adaptiveBuffer_), adaptiveBuffer_ = 0;
    for (uint32_t* t : {&probePos_[0], &probePos_[1], &probeNormal_, &rayInfo_, &rays_[0], &rays_[1], &rays_[2], &rays_[3], &sh_, &now_, &history_[0], &history_[1], &geo_[0], &geo_[1], &aoNow_, &frames_[0], &frames_[1], &moving_, &probeMoving_, &specNow_, &spec_[0], &spec_[1], &probeScreen_, &tileHeader_, &tileList_, &placeMask_, &source_, &debug_, &view_, &viewOut_, &traced_})
        if (*t) glDeleteTextures(1, t), *t = 0;
    width_ = height_ = 0;
    historyValid_ = probeHistory_ = false;
}

void ScreenProbeGather::Shutdown() {
    Destroy();
    mark_.reset(), spawn_.reset(), movingShare_.reset(), place_.reset(), generate_.reset(), trace_.reset(), traceScreen_.reset(), composite_.reset(), filter_.reset(), project_.reset(), integrate_.reset(), temporal_.reset(), shortAo_.reset(), surface_.reset(), cacheView_.reset(), gatherView_.reset();
    cache_.reset();
    ready_ = false;
}

void ScreenProbeGather::Resize(int width, int height) {
    if (width == width_ && height == height_ && probePos_[0]) return;
    Destroy();
    width_ = width, height_ = height;
    const int tile = std::max(4, config_.TileSize);
    probesX_ = (width + tile - 1) / tile, probesY_ = (height + tile - 1) / tile;
    // (Under the grid, rows for the adaptive probes: half as many as the grid has, Lumen's
    // AdaptiveProbeAllocationFraction.)
    totalY_ = probesY_ + (probesY_ + 1) / 2;
    for (uint32_t& p : probePos_) p = Make2D(GL_RGBA32F, probesX_, totalY_);
    rayInfo_     = Make2D(GL_R32UI, probesX_ * 8, totalY_ * 8);
    probeNormal_ = Make2D(GL_RGBA16F, probesX_, totalY_);
    probeScreen_ = Make2D(GL_RG32F, probesX_, totalY_);
    tileHeader_  = Make2D(GL_R32UI, probesX_, probesY_);
    tileList_    = Make2D(GL_R32UI, probesX_ * 4, probesY_ * 2);
    placeMask_   = Make2D(GL_R32UI, probesX_, probesY_);
    for (uint32_t& r : rays_) r = Make2D(GL_RGBA16F, probesX_ * 8, totalY_ * 8);
    sh_  = Make2D(GL_RGBA16F, probesX_ * 3, totalY_ * 3);
    now_ = Make2D(GL_RGBA16F, width, height);
    for (int i = 0; i < 2; ++i) history_[i] = Make2D(GL_RGBA16F, width, height), geo_[i] = Make2D(GL_RGBA16F, width, height), frames_[i] = Make2D(GL_R16F, width, height);
    aoNow_ = Make2D(GL_R16F, width, height);
    moving_ = Make2D(GL_R8, probesX_ * 8, totalY_ * 8);
    source_ = Make2D(GL_R8, probesX_ * 8, totalY_ * 8);
    debug_  = Make2D(GL_RGBA16F, width, height);
    view_    = Make2D(GL_RGBA16F, width, height);
    viewOut_ = Make2D(GL_RGBA16F, width, height);
    probeMoving_ = Make2D(GL_R16F, probesX_, totalY_);
    specNow_ = Make2D(GL_RGBA16F, width, height);
    for (uint32_t& s : spec_) s = Make2D(GL_RGBA16F, width, height);
    historyValid_ = false;
}

bool ScreenProbeGather::Execute(int width, int height, const Inputs& in, const gi::VoxelLighting* voxels) {
    if (width <= 0 || height <= 0 || !in.Depth || !in.Normal || !in.Moved) return false;
    if (!ready_ && !Init()) return false;
    Resize(width, height);
    ++frame_;
    const uint32_t jitterFrame = config_.Jitter ? frame_ : 0u;
    if (!statsBuffer_) {
        const uint32_t zero[20] = {};
        glGenBuffers(1, &statsBuffer_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, statsBuffer_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof zero, zero, GL_DYNAMIC_READ);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    }
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, statsBuffer_);
    const int       tile     = std::max(4, config_.TileSize);
    const glm::mat4 viewProj = in.Projection * in.View, inv = glm::inverse(viewProj);
    const glm::vec2 proj(in.Projection[2][2], in.Projection[3][2]);
    const glm::ivec2 screen(width, height), probes(probesX_, probesY_);
    const GLbitfield wrote = GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT;

    pos_ = 1 - pos_;
    const uint32_t probePos = probePos_[pos_];
    if (!historyValid_) probeHistory_ = false;
    place_->Bind();
    glBindImageTexture(0, probePos, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    glBindImageTexture(1, probeNormal_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(2, probeScreen_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RG32F);
    glBindImageTexture(3, tileHeader_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32UI);
    glUniform2i(glGetUniformLocation(place_->GetID(), "uTotal"), probesX_, totalY_);
    Bind2D(0, in.Depth), Bind2D(1, in.Normal), Bind2D(2, in.Moved);
    place_->SetInt("uDepth", 0), place_->SetInt("uNormal", 1), place_->SetInt("uMoved", 2);
    place_->SetMat4("uInvViewProj", inv);
    place_->SetVec2("uProj", proj);
    place_->SetInt("uTile", tile);
    glUniform2i(glGetUniformLocation(place_->GetID(), "uScreen"), width, height);
    glUniform2i(glGetUniformLocation(place_->GetID(), "uProbes"), probesX_, probesY_);
    glUniform1ui(glGetUniformLocation(place_->GetID(), "uFrame"), jitterFrame);
    place_->Dispatch((probesX_ + 7) / 8, (totalY_ + 7) / 8, 1);
    if (Marks) Marks->Mark("probes: place");
    glMemoryBarrier(wrote);

    // The adaptive probes: where one is wanted, then those put (Lumen's two placement passes).
    if (!adaptiveBuffer_) {
        glGenBuffers(1, &adaptiveBuffer_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, adaptiveBuffer_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(uint32_t), nullptr, GL_DYNAMIC_READ);
    }
    {
        const uint32_t none = 0;
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, adaptiveBuffer_);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof none, &none);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    }
    if (config_.AdaptiveProbes) {
        for (ComputeShader* s : {mark_.get(), spawn_.get()}) {
            s->Bind();
            s->SetMat4("uInvViewProj", inv);
            s->SetVec2("uProj", proj);
            s->SetInt("uTile", tile);
            glUniform2i(glGetUniformLocation(s->GetID(), "uScreen"), width, height);
            glUniform2i(glGetUniformLocation(s->GetID(), "uProbes"), probesX_, probesY_);
            glUniform1ui(glGetUniformLocation(s->GetID(), "uFrame"), jitterFrame);
            if (s == mark_.get()) {
                glBindImageTexture(0, placeMask_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32UI);
                Bind2D(0, in.Depth), Bind2D(1, in.Normal), Bind2D(2, probePos);
                s->SetInt("uDepth", 0), s->SetInt("uNormal", 1), s->SetInt("uProbePos", 2);
            } else {
                glBindImageTexture(0, probePos, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
                glBindImageTexture(1, probeNormal_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
                glBindImageTexture(2, probeScreen_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RG32F);
                glBindImageTexture(3, tileHeader_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI);
                glBindImageTexture(4, tileList_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32UI);
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, adaptiveBuffer_);
                Bind2D(0, in.Depth), Bind2D(1, in.Normal), Bind2D(2, placeMask_), Bind2D(3, in.Moved);
                s->SetInt("uDepth", 0), s->SetInt("uNormal", 1), s->SetInt("uMask", 2), s->SetInt("uMoved", 3);
                s->SetInt("uCapacity", probesX_ * (totalY_ - probesY_));
            }
            s->Dispatch(probesX_, probesY_, 1);
            if (Marks) Marks->Mark("probes: adaptive");
            glMemoryBarrier(wrote | GL_SHADER_STORAGE_BARRIER_BIT);
        }
    }

    generate_->Bind();
    glBindImageTexture(0, rayInfo_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32UI);
    Bind2D(0, probePos), Bind2D(1, probeNormal_), Bind2D(2, in.Depth), Bind2D(3, in.Normal);
    Bind2D(4, probePos_[1 - pos_]), Bind2D(5, rays_[finalRays_]), Bind2D(6, probeScreen_);
    generate_->SetInt("uProbeScreen", 6);
    Bind2D(7, in.Moved);
    generate_->SetInt("uMoved", 7);
    generate_->SetInt("uProbePos", 0), generate_->SetInt("uProbeNormal", 1), generate_->SetInt("uDepth", 2);
    generate_->SetInt("uNormal", 3), generate_->SetInt("uHistPos", 4), generate_->SetInt("uHistRays", 5);
    generate_->SetMat4("uInvViewProj", inv);
    generate_->SetMat4("uPrevViewProj", in.PrevViewProj);
    generate_->SetInt("uTile", tile);
    generate_->SetInt("uHasHistory", probeHistory_ ? 1 : 0);
    generate_->SetInt("uImportance", config_.Importance ? 1 : 0);
    generate_->SetFloat("uHistoryScale", in.HistoryScale);
    generate_->SetFloat("uMinPdf", config_.MinPdf);
    glUniform2i(glGetUniformLocation(generate_->GetID(), "uScreen"), width, height);
    glUniform2i(glGetUniformLocation(generate_->GetID(), "uProbes"), probesX_, probesY_);
    glUniform1ui(glGetUniformLocation(generate_->GetID(), "uFrame"), jitterFrame);
    glUniform1ui(glGetUniformLocation(generate_->GetID(), "uPrevFrame"), lastJitter_);
    generate_->Dispatch(probesX_, totalY_, 1);
    if (Marks) Marks->Mark("probes: rays chosen");
    glMemoryBarrier(wrote);

    ComputeShader& trace = config_.Voxels && voxels && voxels->Ready() ? *trace_ : *traceScreen_;
    const bool     cacheOn = &trace == trace_.get() && config_.RadianceCache;
    if (cacheOn) {
        if (!cache_) cache_ = std::make_unique<gi::RadianceCache>();
        if (!historyValid_) cache_->Reset();
        cache_->Marks = Marks;
        const glm::vec3 eye = glm::vec3(glm::inverse(in.View)[3]);
        // (A lamp moved: the world probes are traced again eight times as fast, for as many frames as
        // takes them all: in turn at 100 a frame the last of them held the old light for 0.7 s.)
        if (config_.FastUpdate && in.MovedCount > 0) cacheHurry_ = 8;
        const int budget = cache_->Config().TraceBudget;
        if (cacheHurry_ > 0) cache_->Config().TraceBudget = budget * 8, --cacheHurry_;
        cache_->Update(probePos, probeNormal_, probesX_, totalY_, eye, *voxels, in.Sky, in.SkyLod, in.SkyScale, in.HistoryScale);
        cache_->Config().TraceBudget = budget;
        if (Marks) Marks->Mark("probes: radiance cache");
    }
    trace.Bind();
    if (&trace == trace_.get()) {
        voxels->Bind(trace, 6);
        voxels->BindNear(trace, 14);
        trace.SetInt("uNear", config_.NearPlanes ? 1 : 0);
        trace.SetInt("uRcOn", cacheOn ? 1 : 0);
        if (cache_) cache_->Bind(trace, 8);
    }
    glBindImageTexture(0, rays_[0], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(1, moving_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R8);
    glBindImageTexture(2, source_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R8);
    trace.SetInt("uStatsOn", config_.Stats ? 1 : 0);
    Bind2D(12, in.Moved), Bind2D(13, geo_[cur_]);  // (geo_: the last frame's still)
    trace.SetInt("uMoved", 12), trace.SetInt("uHistoryGeo", 13);
    trace.SetFloat("uHistoryDepth", config_.HistoryDepth);
    trace.SetFloat("uMovingSpeed", config_.MovingSpeed);
    trace.SetFloat("uMeshReach", config_.MeshReach);
    const int moved = config_.FastUpdate ? std::clamp(in.MovedCount, 0, 8) : 0;
    trace.SetInt("uMovedCount", moved);
    for (int i = 0; i < moved; ++i) {
        const std::string at = "[" + std::to_string(i) + "]";
        trace.SetVec4("uMovedPos" + at, in.MovedLamps[i].PosRange);
        trace.SetVec4("uMovedDir" + at, in.MovedLamps[i].DirCone);
        trace.SetVec4("uMovedBy" + at, in.MovedLamps[i].By);
    }
    Bind2D(0, probePos), Bind2D(1, probeNormal_), Bind2D(2, in.Depth), Bind2D(3, in.History ? in.History : in.Normal), Bind2D(5, rayInfo_);
    trace.SetInt("uProbePos", 0), trace.SetInt("uProbeNormal", 1), trace.SetInt("uDepth", 2), trace.SetInt("uHistory", 3);
    trace.SetInt("uRayInfo", 5);
    trace.SetInt("uCone", config_.ConeFootprint ? 1 : 0);
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_CUBE_MAP, in.Sky);
    trace.SetInt("uSky", 4);
    trace.SetInt("uHasSky", in.Sky ? 1 : 0);
    trace.SetFloat("uSkyLod", in.SkyLod);
    trace.SetFloat("uSkyScale", in.SkyScale);
    trace.SetFloat("uHistoryScale", in.HistoryScale);
    trace.SetFloat("uFraction", config_.ScreenFraction);
    trace.SetFloat("uThickness", config_.Thickness);
    trace.SetFloat("uMaxDistance", config_.MaxDistance);
    trace.SetFloat("uMaxRay", config_.MaxRayIntensity);
    trace.SetFloat("uPixelScale", 2.0f / (std::max(in.Projection[1][1], 1e-6f) * static_cast<float>(height)));
    // Before the first valid gather the previous HDR frame may contain baked light.
    trace.SetInt("uSteps", in.History && historyValid_ && config_.ScreenFraction > 0.0f ? std::max(1, config_.ScreenSteps) : 0);
    trace.SetMat4("uViewProj", viewProj);
    trace.SetMat4("uPrevViewProj", in.PrevViewProj);
    trace.SetVec2("uProj", proj);
    glUniform2i(glGetUniformLocation(trace.GetID(), "uScreen"), width, height);
    glUniform1ui(glGetUniformLocation(trace.GetID(), "uFrame"), jitterFrame);
    trace.Dispatch(probesX_, totalY_, 1);
    if (Marks) Marks->Mark("probes: trace");
    glMemoryBarrier(wrote);

    int a = 1, b = 2;
    if (a == finalRays_) a = 3;
    if (b == finalRays_) b = 3;
    composite_->Bind();
    glBindImageTexture(0, rays_[a], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    Bind2D(0, rays_[0]), Bind2D(1, rayInfo_);
    composite_->SetInt("uRaysIn", 0), composite_->SetInt("uRayInfo", 1);
    composite_->SetFloat("uMaxRay", config_.MaxRayIntensity);
    glUniform1ui(glGetUniformLocation(composite_->GetID(), "uFrame"), jitterFrame);
    composite_->Dispatch(probesX_, totalY_, 1);
    if (Marks) Marks->Mark("probes: composite");
    glMemoryBarrier(wrote);
    if (config_.KeepTraced || config_.DebugView == 13 || config_.DebugView == 16 || config_.DebugView == kViewGrid) {
        if (!traced_) traced_ = Make2D(GL_RGBA16F, probesX_ * 8, totalY_ * 8);
        glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
        glCopyImageSubData(rays_[a], GL_TEXTURE_2D, 0, 0, 0, 0, traced_, GL_TEXTURE_2D, 0, 0, 0, 0, probesX_ * 8, totalY_ * 8, 1);
    }

    movingShare_->Bind();
    glBindImageTexture(0, probeMoving_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R16F);
    Bind2D(0, moving_);
    movingShare_->SetInt("uMovingIn", 0);
    movingShare_->Dispatch(probesX_, totalY_, 1);
    if (Marks) Marks->Mark("probes: moving share");
    glMemoryBarrier(wrote);

    int from = a;
    filter_->Bind();
    filter_->SetInt("uRaysIn", 0), filter_->SetInt("uProbePos", 1), filter_->SetInt("uProbeMoving", 2);
    Bind2D(2, probeMoving_), Bind2D(3, probeScreen_);
    filter_->SetInt("uProbeScreen", 3);
    filter_->SetInt("uTile", tile);
    filter_->SetFloat("uFilterAngle", std::max(1.0f, config_.FilterAngle));
    glUniform2i(glGetUniformLocation(filter_->GetID(), "uProbes"), probesX_, probesY_);
    glUniform1ui(glGetUniformLocation(filter_->GetID(), "uFrame"), jitterFrame);
    Bind2D(1, probePos);
    for (int pass = 0; pass < config_.SpatialPasses; ++pass) {
        const int to = from == a ? b : a;
        glBindImageTexture(0, rays_[to], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        Bind2D(0, rays_[from]);
        filter_->Dispatch(probesX_, totalY_, 1);
        if (Marks) Marks->Mark("probes: filter");
        glMemoryBarrier(wrote);
        from = to;
    }
    finalRays_    = from;
    probeHistory_ = true;
    lastJitter_   = jitterFrame;

    project_->Bind();
    glBindImageTexture(0, sh_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    Bind2D(0, rays_[from]), Bind2D(1, probePos), Bind2D(2, moving_);
    project_->SetInt("uRaysIn", 0), project_->SetInt("uProbePos", 1), project_->SetInt("uMovingIn", 2);
    glUniform1ui(glGetUniformLocation(project_->GetID(), "uFrame"), jitterFrame);
    project_->Dispatch(probesX_, totalY_, 1);
    if (Marks) Marks->Mark("probes: project");
    glMemoryBarrier(wrote);

    integrate_->Bind();
    glBindImageTexture(0, now_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(1, specNow_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    integrate_->SetVec3("uEye", glm::vec3(glm::inverse(in.View)[3]));
    Bind2D(0, in.Depth), Bind2D(1, in.Normal), Bind2D(2, sh_), Bind2D(3, probePos);
    integrate_->SetInt("uDepth", 0), integrate_->SetInt("uNormal", 1), integrate_->SetInt("uSH", 2), integrate_->SetInt("uProbePos", 3);
    integrate_->SetMat4("uInvViewProj", inv);
    integrate_->SetVec2("uProj", proj);
    integrate_->SetInt("uTile", tile);
    integrate_->SetInt("uStatsOn", config_.Stats ? 1 : 0);
    integrate_->SetInt("uStochastic", config_.StochasticInterpolation ? 1 : 0);
    integrate_->SetInt("uAdaptive", config_.AdaptiveProbes ? 1 : 0);
    Bind2D(4, probeScreen_), Bind2D(5, tileHeader_), Bind2D(6, tileList_);
    integrate_->SetInt("uProbeScreen", 4), integrate_->SetInt("uTileHeader", 5), integrate_->SetInt("uTileList", 6);
    glUniform1ui(glGetUniformLocation(integrate_->GetID(), "uFrame"), jitterFrame);
    glUniform2i(glGetUniformLocation(integrate_->GetID(), "uScreen"), width, height);
    glUniform2i(glGetUniformLocation(integrate_->GetID(), "uProbes"), probesX_, probesY_);
    integrate_->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    if (Marks) Marks->Mark("probes: integrate");
    glMemoryBarrier(wrote);

    shortAo_->Bind();
    glBindImageTexture(0, aoNow_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R16F);
    Bind2D(0, in.Depth), Bind2D(1, in.Normal);
    shortAo_->SetInt("uDepth", 0), shortAo_->SetInt("uNormal", 1);
    shortAo_->SetMat4("uView", in.View);
    shortAo_->SetMat4("uInvProj", glm::inverse(in.Projection));
    shortAo_->SetFloat("uReach", 2.0f * static_cast<float>(tile));
    shortAo_->SetFloat("uReject", config_.ShortAoReject);
    shortAo_->SetInt("uOn", config_.ShortRangeAO ? 1 : 0);
    glUniform1ui(glGetUniformLocation(shortAo_->GetID(), "uFrame"), frame_);
    glUniform2i(glGetUniformLocation(shortAo_->GetID(), "uScreen"), width, height);
    shortAo_->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    if (Marks) Marks->Mark("probes: short ao");
    glMemoryBarrier(wrote);

    const int prev = cur_;
    cur_           = 1 - cur_;
    temporal_->Bind();
    glBindImageTexture(0, history_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(1, geo_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(2, frames_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R16F);
    glBindImageTexture(3, spec_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(4, debug_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    Bind2D(7, specNow_), Bind2D(8, spec_[prev]);
    temporal_->SetInt("uNowSpec", 7), temporal_->SetInt("uHistorySpec", 8);
    Bind2D(0, now_), Bind2D(1, history_[prev]), Bind2D(2, geo_[prev]), Bind2D(3, in.Depth), Bind2D(4, in.Normal);
    Bind2D(5, aoNow_), Bind2D(6, frames_[prev]);
    temporal_->SetInt("uNow", 0), temporal_->SetInt("uHistory", 1), temporal_->SetInt("uHistoryGeo", 2), temporal_->SetInt("uDepth", 3), temporal_->SetInt("uNormal", 4);
    Bind2D(9, in.Moved);
    temporal_->SetInt("uAo", 5), temporal_->SetInt("uFrames", 6), temporal_->SetInt("uMoved", 9);
    temporal_->SetMat4("uInvViewProj", inv);
    temporal_->SetMat4("uPrevViewProj", in.PrevViewProj);
    temporal_->SetMat4("uPrevInvViewProj", glm::inverse(in.PrevViewProj));
    temporal_->SetInt("uBorrow", config_.Borrow ? 1 : 0);
    temporal_->SetVec2("uProj", proj);
    temporal_->SetFloat("uHistoryScale", in.HistoryScale);
    temporal_->SetInt("uMaxFrames", std::max(1, config_.MaxFrames));
    temporal_->SetInt("uHistoryValid", historyValid_ ? 1 : 0);
    temporal_->SetInt("uStatsOn", config_.Stats ? 1 : 0);
    temporal_->SetFloat("uHistoryDistance", config_.HistoryDistance);
    temporal_->SetFloat("uFastFraction", config_.FastFraction);
    temporal_->SetFloat("uMaxFast", config_.FastUpdate ? config_.MaxFast : 0.0f);
    temporal_->SetInt("uCutSwitched", config_.FastUpdate && config_.CutSwitched ? 1 : 0);
    temporal_->SetVec3("uEye", glm::vec3(glm::inverse(in.View)[3]));
    glUniform1ui(glGetUniformLocation(temporal_->GetID(), "uFrame"), frame_);
    glUniform2i(glGetUniformLocation(temporal_->GetID(), "uScreen"), width, height);
    temporal_->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    if (Marks) Marks->Mark("probes: temporal");
    glMemoryBarrier(wrote | GL_BUFFER_UPDATE_BARRIER_BIT);
    // The voxel views (2, 3, 6) and, with the counts on, how many surfaces have a voxel.
    const int  view       = config_.DebugView == kViewGrid ? 2 : config_.DebugView;
    const bool voxelView  = view == 2 || view == 3 || view == 6;
    const bool haveVoxels = surface_ && voxels && voxels->Ready();
    if (haveVoxels && (voxelView || config_.Stats)) {
        DrawVoxels(in, *voxels, voxelView ? view : 0, config_.Stats);
        if (Marks) Marks->Mark("probes: surface view");
        glMemoryBarrier(wrote | GL_BUFFER_UPDATE_BARRIER_BIT);
    }
    if (config_.Stats) {
        uint32_t       c[20] = {};
        const uint32_t zero[20] = {};
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, statsBuffer_);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof c, c);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof zero, zero);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        const float px = static_cast<float>(std::max(c[0], 1u)), kept = static_cast<float>(std::max(c[5], 1u));  // (c[5]: the history's light)
        stats_.Pixels      = c[0];
        stats_.Ao          = static_cast<float>(c[8]) / (1000.0f * px);
        stats_.AoNow       = static_cast<float>(c[9]) / (1000.0f * px);
        stats_.Rejected    = static_cast<float>(c[1]) / px;
        stats_.Partial     = static_cast<float>(c[2]) / px;
        stats_.NoPlane     = static_cast<float>(c[6]) / static_cast<float>(std::max(c[7], 1u));
        stats_.NowChange   = static_cast<float>(c[3]) / kept;
        stats_.ShownChange = static_cast<float>(c[4]) / kept;
        const float rays = static_cast<float>(std::max(c[11] + c[12] + c[13] + c[14], 1u));
        stats_.RaysScreen  = static_cast<float>(c[11]) / rays;
        stats_.RaysVoxels  = static_cast<float>(c[12]) / rays;
        stats_.RaysCache   = static_cast<float>(c[13]) / rays;
        stats_.RaysSky     = static_cast<float>(c[14]) / rays;
        stats_.Moving       = static_cast<float>(c[15]) / px;
        stats_.MovingChange = static_cast<float>(c[16]) / static_cast<float>(std::max(c[4], 1u));
        stats_.HasVoxel      = haveVoxels ? static_cast<float>(c[17]) / px : 0.0f;
        stats_.NoVoxelStill  = haveVoxels ? static_cast<float>(c[18]) / px : 0.0f;
        stats_.NoVoxelMoving = haveVoxels ? static_cast<float>(c[19]) / px : 0.0f;
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, adaptiveBuffer_);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(uint32_t), &stats_.Adaptive);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        stats_.Adaptive = std::min(stats_.Adaptive, static_cast<uint32_t>(probesX_ * (totalY_ - probesY_)));
    }
    glActiveTexture(GL_TEXTURE0);
    historyValid_ = true;
    return true;
}

// The voxels where each surface is, into view_ (view 0: counted only).
void ScreenProbeGather::DrawVoxels(const Inputs& in, const gi::VoxelLighting& voxels, int view, bool count) {
    surface_->Bind();
    voxels.Bind(*surface_, 6);
    glActiveTexture(GL_TEXTURE8);
    glBindTexture(GL_TEXTURE_3D, voxels.AlbedoTexture());
    surface_->SetInt("uVoxAlbedo", 8);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, statsBuffer_);
    glBindImageTexture(0, view_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    Bind2D(0, in.Depth), Bind2D(1, in.Normal);
    surface_->SetInt("uDepth", 0), surface_->SetInt("uNormal", 1);
    surface_->SetMat4("uInvViewProj", glm::inverse(in.Projection * in.View));
    surface_->SetVec3("uEye", glm::vec3(glm::inverse(in.View)[3]));
    surface_->SetInt("uView", view);
    surface_->SetInt("uStatsOn", count ? 1 : 0);
    glUniform2i(glGetUniformLocation(surface_->GetID(), "uScreen"), width_, height_);
    surface_->Dispatch((width_ + 7) / 8, (height_ + 7) / 8, 1);
}

bool ScreenProbeGather::DrawCache(const Inputs& in, int view) {
    if (!cacheView_ || !cache_ || !cache_->Live()) return false;
    cacheView_->Bind();
    cache_->Bind(*cacheView_, 2);
    glBindImageTexture(0, view_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    Bind2D(0, in.Depth), Bind2D(1, in.Normal);
    cacheView_->SetInt("uDepth", 0), cacheView_->SetInt("uNormal", 1);
    cacheView_->SetMat4("uInvViewProj", glm::inverse(in.Projection * in.View));
    cacheView_->SetInt("uView", view);
    cacheView_->SetInt("uRound", cache_->Round());
    // (As many tiles a side as hold the probes in use, when they are counted: with Stats. Else 16.)
    const int kept = static_cast<int>(cache_->ProbesKept());
    cacheView_->SetInt("uShown", kept > 0 ? std::clamp(static_cast<int>(std::ceil(std::sqrt(kept * 1.5f))), 8, std::max(8, cache_->Config().AtlasProbes)) : 16);
    glUniform1ui(glGetUniformLocation(cacheView_->GetID(), "uFrameNo"), cache_->Frame());
    glUniform2i(glGetUniformLocation(cacheView_->GetID(), "uScreen"), width_, height_);
    cacheView_->Dispatch((width_ + 7) / 8, (height_ + 7) / 8, 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    return true;
}

uint32_t ScreenProbeGather::DrawView(const Inputs& in, uint32_t picture, uint32_t gi, uint32_t age, int view, const gi::VoxelLighting* voxels) {
    if (view <= 0) view = config_.DebugView;
    if (view <= 0 || !gatherView_ || !ready_ || !picture || !gi) return 0;
    if (view >= 18 && view <= 20 && !DrawCache(in, view)) return 0;  // (no cache: the picture as it is)
    if (const int of = view == kViewGrid ? 2 : view; voxels && voxels->Ready() && surface_ && (of == 2 || of == 3 || of == 6)) {
        DrawVoxels(in, *voxels, of, false);
        glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    }
    gatherView_->Bind();
    glBindImageTexture(0, viewOut_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    const char*    names[] = {"uDepth", "uSource", "uDebug", "uNormal", "uPicture", "uGi", "uMoved", "uVoxels", "uAge", "uTraced", "uFiltered", "uNow", "uProbePos", "uProbeScreen"};
    const uint32_t maps[]  = {in.Depth, source_, debug_, in.Normal, picture, gi, in.Moved, view_, age ? age : frames_[cur_], traced_, rays_[finalRays_], now_, probePos_[pos_], probeScreen_};
    for (int i = 0; i < 14; ++i) Bind2D(i, maps[i]), gatherView_->SetInt(names[i], i);
    gatherView_->SetInt("uView", view);
    gatherView_->SetInt("uTile", std::max(4, config_.TileSize));
    gatherView_->SetVec2("uProj", glm::vec2(in.Projection[2][2], in.Projection[3][2]));
    glUniform2i(glGetUniformLocation(gatherView_->GetID(), "uScreen"), width_, height_);
    glUniform2i(glGetUniformLocation(gatherView_->GetID(), "uProbes"), probesX_, probesY_);
    gatherView_->Dispatch((width_ + 7) / 8, (height_ + 7) / 8, 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT);
    glActiveTexture(GL_TEXTURE0);
    return viewOut_;
}

}  // namespace se
