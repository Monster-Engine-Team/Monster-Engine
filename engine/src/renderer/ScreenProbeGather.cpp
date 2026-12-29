#include "engine/renderer/ScreenProbeGather.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <string>

#include "engine/Log.h"
#include "engine/gfx/VkGl.h"
#include "engine/ShaderPreprocessor.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/gi/RadianceCache.h"
#include "engine/renderer/gi/SplitCascades.h"
#include "engine/renderer/gi/VoxelLighting.h"
#include "engine/renderer/gi/WorldCascades.h"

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
    if (any(greaterThanEqual(p * uTile, uScreen))) {  // (the split cascades' grid goes on past the screen)
        imageStore(uProbePos, p, vec4(0.0));
        imageStore(uProbeNormal, p, vec4(0.0));
        return;
    }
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
#ifdef SE_SPLIT
layout(local_size_x = 64) in;
layout(std430, binding = 5) readonly buffer SplitRays { uvec4 args, count; uint list[]; };
#else
layout(local_size_x = 8, local_size_y = 8) in;
#endif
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
uniform vec4  uMovedPos[8], uMovedDir[8], uMovedBy[8];  // xyz + range; the way it points + its cone's cosine (-2: all round); m and radians it moved, 1: a door
uniform int   uFollow;  // the history follows what a door changes: it is not cut there
#if defined(SE_SPLIT) && defined(SE_VOXELS)
layout(rg32ui, binding = 3) uniform writeonly uimage2D uReadOut;
// What the ray read, for the next frame to read again (SplitCascades::ReadTexture): the side of voxel c of level
// k that faces it, or light that is the same whatever the voxels hold.
void splitNote(ivec2 at, int k, ivec3 c, vec3 d, vec3 light, float square, bool far) {
    int  side = -1;
    uint raw  = 0u;
    if (k >= 0 && all(greaterThanEqual(c, ivec3(0))) && all(lessThan(c, ivec3(uVoxRes)))) {
        side = voxMet;
        if (side < 0) {
            uint  m    = texelFetch(uVoxMask, voxTexel(k, c), 0).r;
            float most = 0.0;
            for (int a = 0; a < 3; ++a) {
                int s = 2 * a + (d[a] > 0.0 ? 0 : 1);
                if ((m & (1u << uint(s))) != 0u && d[a] * d[a] > most) most = d[a] * d[a], side = s;
            }
        }
        if (side >= 0) raw = texelFetch(uVoxLight, voxSideTexel(k, c, side), 0).r;
    }
    if (side < 0) side = 7, c = ivec3(0), k = 0, raw = voxPack(light);
    imageStore(uReadOut, at, uvec4(uint(c.x) | uint(c.y) << 7u | uint(c.z) << 14u | uint(side) << 21u | uint(k) << 24u | (far ? 1u << 26u : 0u) |
                                   uint(clamp(square * 31.0 + 0.5, 1.0, 31.0)) << 27u, raw, 0u, 0u));
}
#endif
// (A lamp switched on or off comes as one moved by 1e4 m or more: whether one lit p is kept in
// lampSwitched.)
bool lampSwitched = false;
bool lampMoved(vec3 p) {
    lampSwitched = false;
    bool moved   = false;
    for (int i = 0; i < uMovedCount; ++i) {
        vec3  to = p - uMovedPos[i].xyz;
        float d  = length(to);
        if (d >= uMovedPos[i].w || (uFollow == 1 && uMovedBy[i].z > 0.5)) continue;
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
#ifdef SE_SPLIT
    if (gl_GlobalInvocationID.x >= min(count.x, uint(list.length()))) return;
    uint  ray   = list[gl_GlobalInvocationID.x];
    ivec2 probe = ivec2(int(ray & 1023u), int((ray >> 10u) & 1023u)), t = ivec2(int((ray >> 20u) & 7u), int(ray >> 23u)), at = probe * 8 + t;
#else
    ivec2 probe = ivec2(gl_WorkGroupID.xy), t = ivec2(gl_LocalInvocationID.xy), at = probe * 8 + t;
#endif
    vec4  pp    = texelFetch(uProbePos, probe, 0);
    imageStore(uMovingOut, at, vec4(0.0));
    imageStore(uSourceOut, at, vec4(0.0));
#if defined(SE_SPLIT) && defined(SE_VOXELS)
    imageStore(uReadOut, at, uvec4(0u));
    int   readLevel = -1;
    ivec3 readCell  = ivec3(0);
#endif
    if (pp.w <= 0.0) { imageStore(uRays, at, vec4(0.0)); return; }
    vec4 pn = texelFetch(uProbeNormal, probe, 0);
    vec3 n  = pn.xyz;
    bool moving = false, switched = false;
#ifdef SE_SPLIT
    float mip = 64.0;
    vec3  d   = splitDir(probe, t);
    bool  stops   = splitStops(probe, t);
    float longest = stops ? splitEnds(2, pp.w) : uMaxDistance;
#else
    vec2  texel;
    float mip;
    rayInfo(texelFetch(uRayInfo, at, 0).r, texel, mip);
    vec3 d = octDir((texel + rayJitter(probe)) / mip);
    const bool stops = false;
    float longest = uMaxDistance;
#endif
    if (dot(d, n) <= 0.0) { imageStore(uRays, at, vec4(0.0)); return; }  // into its own surface
    float bias = max(2.0 * pp.w * uPixelScale, 0.005);
    vec3  o    = pp.xyz + n * bias;
    vec3  light = vec3(0.0);
    float dist  = 60000.0;
    bool  done  = false;

    float len = longest;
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
#if defined(SE_SPLIT) && defined(SE_VOXELS)
                if (done) {
                    vec3 inside = o + d * th;
                    readLevel   = voxLevelAt(inside);
                    if (readLevel >= 0) readCell = ivec3(floor((inside + d * 0.05 * voxSize(readLevel) - uVoxLevel[readLevel].xyz) / voxSize(readLevel)));
                }
#endif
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
#ifdef SE_SPLIT
        const bool cache = false;
#else
        bool  cache = uRcOn == 1 && rcSample(pp.xyz, d, rcSeen(probe), cached, reach);
#endif
        // (From the surface itself, what it meets told by its plane; NearPlanes off: from a voxel out
        // and a voxel on, whole voxels, as before.)
        float from  = max(uNear == 1 ? 0.0 : vs, DIST_AT(seen) - 2.0 * vs);
        vec3  off   = pp.xyz + n * (uNear == 1 ? bias : vs);
        if (cache && from >= reach) {
            light = cached, dist = uMaxDistance, done = true, src = 3;
        } else if (voxMarchNear(off, d, uNear == 1 ? 1.0e6 : 0.0, from, cache ? reach : longest, lv, cell, th)) {
#ifdef SE_SPLIT
            mip = float(8 << splitCascade(th, pp.w));  // (as wide as the directions of the cascade that takes it)
#endif
            // (the cone's half angle: each of the mip's texels as much of the sphere, as Lumen's)
            float tanHalf = sqrt(max(2.0 * mip * mip - 1.0, 0.0)) / max(mip * mip - 1.0, 1e-3);
            vec3  inside  = off + d * (th + 0.05 * voxSize(lv));
            light = uCone == 1 ? voxRadianceCone(lv, cell, inside, d, tanHalf * th) : voxRadiance(lv, cell, d);
            dist  = th;
            done  = true, src = 2;
#ifdef SE_SPLIT
            readLevel = lv, readCell = cell;
#endif
            moving   = lampMoved(inside) || (pp.w < 40.0 && th <= uMeshReach && pn.w / max(pp.w, 1.0) > uMovingSpeed);
            switched = lampSwitched;
        } else if (voxBack && !stops) {
            light = vec3(0.0), dist = uMaxDistance, done = true, src = 2;
        } else if (cache) {
            light = cached, dist = uMaxDistance, done = true, src = 3;
        }
    }
#endif
#ifdef SE_SPLIT
    if (!done && stops) { imageStore(uRays, at, vec4(0.0, 0.0, 0.0, kSplitStopped)); return; }
#endif
    if (!done) {
        src   = 4;
        light = uHasSky == 1 ? textureLod(uSky, d, uSkyLod).rgb * uSkyScale : vec3(0.0);
    }
    float top = max(max(light.r, light.g), light.b);
    if (top > uMaxRay) light *= uMaxRay / top;
    imageStore(uRays, at, vec4(max(light, vec3(0.0)), max(dist, 1e-3)));
    imageStore(uSourceOut, at, vec4(float(src) / 4.0));
#if defined(SE_SPLIT) && defined(SE_VOXELS)
    splitNote(at, readLevel, readCell, d, light, dot(d, n), dist > splitEnds(0, pp.w));
#endif
    if (uStatsOn == 1) atomicAdd(uStats[10 + src], 1u);
    // (1: its light is from a lamp switched on or off; 0.5: changing otherwise)
    if (moving) imageStore(uMovingOut, at, vec4(switched ? 1.0 : 0.5));
}
)";

// Rays into the probes of the world (gi::WorldCascades), one for each few pixels: on the screen as far as it shows what
// is there (kTrace's march), then through the voxels, then the sky.
const char* kWorldMeets = R"(
// The side of voxel c of level k that a ray along d met.
int sideOf(int k, ivec3 c, vec3 d) {
    if (k < 0 || any(lessThan(c, ivec3(0))) || any(greaterThanEqual(c, ivec3(uVoxRes)))) return -1;
    if (voxMet >= 0) return voxMet;
    uint  m    = texelFetch(uVoxMask, voxTexel(k, c), 0).r;
    int   side = -1;
    float most = 0.0;
    for (int a = 0; a < 3; ++a) {
        int s = 2 * a + (d[a] > 0.0 ? 0 : 1);
        if ((m & (1u << uint(s))) != 0u && d[a] * d[a] > most) most = d[a] * d[a], side = s;
    }
    return side;
}
// A place light landed at keeps the way it came by (in w, 12 and 11 bits): that way all is open, where by the foot of a
// wall the place itself may lie a hair past the floor as the voxels have it.
float cameBy(vec3 d) {
    vec3  a = abs(d) / (abs(d.x) + abs(d.y) + abs(d.z));
    vec2  s = vec2(d.x < 0.0 ? -1.0 : 1.0, d.z < 0.0 ? -1.0 : 1.0), q = d.y >= 0.0 ? a.xz * s : (1.0 - a.zx) * s;
    uvec2 u = uvec2(clamp((q * 0.5 + 0.5) * vec2(4095.0, 2047.0) + 0.5, vec2(0.0), vec2(4095.0, 2047.0)));
    return 1.0 + float(u.x | u.y << 12u);
}
vec3 wayBack(float w) {
    uint u = uint(w - 1.0);
    vec2 q = vec2(float(u & 4095u) / 4095.0, float(u >> 12u) / 2047.0) * 2.0 - 1.0;
    vec3 d = vec3(q.x, 1.0 - abs(q.x) - abs(q.y), q.y);
    if (d.y < 0.0) d.xz = (1.0 - abs(d.zx)) * vec2(d.x < 0.0 ? -1.0 : 1.0, d.z < 0.0 ? -1.0 : 1.0);
    return -normalize(d);
}
// How many ways the surfaces face in the voxel p is in, where it holds what the exact shapes do not have (else 0).
int sidesAt(int k, vec3 p) {
    uint m = voxSides(k, ivec3(floor((p - uVoxLevel[k].xyz) / voxSize(k))));
    return m >> 30u == 0u ? 0 : bitCount(m & 63u);
}
vec3 voxFaced = vec3(0.0);  // which way what the ray met faces
bool voxExact = false;       // it met one of the exact shapes
float voxWide = 0.0;         // over 0: how wide the ray is (its half width a metre), whoever takes it
uniform int   uHitExact;
uniform float uHitPre, uHitPreWas;
uniform vec3  uHitSunDir, uHitSunLight;
// Something stands between p and the sun: what stands still as it is, what moves as a box where it is now, the rest as
// the voxels have it.
bool sunWasStopped = false;  // ... the last frame, by what moves
bool sunStopped(vec3 p) {
    sunWasStopped = true;
    if (occludedStatic(p, p + uHitSunDir * 200.0)) return true;
    int   met = voxMet, moved = voxMoved, lv;  // (of the ray whose light this is)
    bool  back = voxBack, alone = voxAlone;
    ivec3 cell;
    float th;
    voxAlone = uWorldThenOn == 1;
    bool  stopped = voxMarchElse(p, uHitSunDir, 0.0, 200.0, lv, cell, th) || voxBack;
    voxAlone = alone, sunWasStopped = stopped;
    if (!stopped && uWorldThenOn == 1) sunWasStopped = voxMoverAt(p, uHitSunDir, 0.0, 200.0, true) < 200.0, stopped = voxMoverAt(p, uHitSunDir, 0.0, 200.0, false) < 200.0;
    voxMet = met, voxMoved = moved, voxBack = back;
    return stopped;
}
// What arrives over pi where a ray ended, at p on what faces n: the probes' light, and the sun's by a ray to it. sure: how
// well the probes know.
vec3 arrived = vec3(0.0);  // ... and what arrived there the last frame
// (Diagnostic, XH 14: the light of the lamp room's panel at p, by Lambert's formula, in place of the cells'.)
float lampFace(vec3 p, vec3 n, vec3 a, vec3 b, vec3 c, vec3 d) {
    if (dot(cross(b - a, d - a), p - a) <= 0.0) return 0.0;
    vec3  v[4] = vec3[4](normalize(a - p), normalize(b - p), normalize(c - p), normalize(d - p));
    float sum = 0.0;
    for (int i = 0; i < 4; ++i) { vec3 x = cross(v[i], v[(i + 1) & 3]); float l = length(x); if (l > 1e-7) sum += atan(l, dot(v[i], v[(i + 1) & 3])) * dot(x / l, n); }
    return abs(sum) * 0.15915494;
}
float lampLight(vec3 p, vec3 n) {
    p -= vec3(288.0, 0.0, 0.0);
    const float r = 0.6, y0 = 3.98, y1 = 4.0;
    float e = lampFace(p, n, vec3(-r, y0, -r), vec3(r, y0, -r), vec3(r, y0, r), vec3(-r, y0, r));
    e += lampFace(p, n, vec3(r, y0, -r), vec3(r, y1, -r), vec3(r, y1, r), vec3(r, y0, r));
    e += lampFace(p, n, vec3(-r, y0, r), vec3(-r, y1, r), vec3(-r, y1, -r), vec3(-r, y0, -r));
    e += lampFace(p, n, vec3(r, y0, r), vec3(r, y1, r), vec3(-r, y1, r), vec3(-r, y0, r));
    e += lampFace(p, n, vec3(-r, y0, -r), vec3(-r, y1, -r), vec3(r, y1, -r), vec3(r, y0, -r));
    return 6.0 * e;
}
vec3 arrivesAt(vec3 p, vec3 n, out float sure) {
    vec4  told = worldLight(p, n, 0), was = worldWas;  // (where the eye sees its cells are as fine as there)
    float fresh = worldFresh;
    if (uHitExact == 2) told = vec4(0.0);
    if (told.a < (uHitExact == 11 || uHitExact == 16 ? 0.02 : uHitExact == 13 || uHitExact == 17 ? 2.0 : 0.5)) {
        vec4  wide = worldLight(p, n, uWorldSecond);
        float own  = uHitExact == 11 || uHitExact == 16 ? smoothstep(0.0, 0.02, told.a) : uHitExact == 13 || uHitExact == 17 ? (wide.a > 0.02 ? 0.0 : 1.0) : smoothstep(0.0, 0.5, told.a);
        told = vec4(mix(wide.rgb, told.rgb, own), mix(wide.a, 1.0, own)), was = vec4(mix(worldWas.rgb, was.rgb, own), mix(worldWas.a, 1.0, own));
    }
    else if (fresh < 0.25) {  // (behind who stands before it: no ray starts there now, and it has the light of when it was seen)
        vec4  now = worldLight(p, n, uWorldSecond);
        float own = 1.0 - smoothstep(0.02, 0.25, worldFresh) * (1.0 - smoothstep(0.02, 0.25, fresh));
        told.rgb = mix(now.rgb, told.rgb, own), was.rgb = mix(worldWas.rgb, was.rgb, own);
    }
    float nl = dot(n, uHitSunDir);
    vec3  e  = told.rgb;
    arrived = was.a > 1e-3 ? was.rgb : e;
    sure = smoothstep(0.0, 0.5, told.a);
    if (uHitExact == 3) sure = 1.0, e = arrived = vec3(0.0);
    if (uHitExact == 9 || uHitExact == 11 || uHitExact == 13) sure = 1.0;
    if (uHitExact == 12) sure = 1.0, e = arrived = vec3(1.0);
    if (uHitExact >= 15 && uHitExact <= 17) sure = 1.0, e = arrived = vec3(0.0, told.r, lampLight(p, n));
    if (uHitExact >= 100) {
        int face = n.y > 0.5 ? 0 : n.y < -0.5 ? 1 : n.x > 0.5 ? 2 : n.x < -0.5 ? 3 : n.z > 0.5 ? 4 : 5, band = (uHitExact - 100) / 10;
        float in_ = face == (uHitExact - 100) % 10 && (band == 0 || int(p.y) + 1 == band) ? 1.0 : 0.0;
        sure = 1.0, e = arrived = vec3(0.0, told.r, lampLight(p, n)) * in_;
    }
    if (uHitExact == 14) sure = 1.0, e = arrived = vec3(lampLight(p, n));
    if (uHitExact == 10) e = arrived = vec3(1.0 - sure), sure = 1.0;
    if (uHitExact != 7 && nl > 0.0 && dot(uHitSunLight, uHitSunLight) > 0.0 && dot(p, p) >= 0.0) {
        bool stopped = sunStopped(p + n * 0.004);
        if (!stopped) e += uHitSunLight * nl * 0.31830989;
        if (!sunWasStopped) arrived += uHitSunLight * nl * 0.31830989;
    }
    return e;
}
// The light of the shape a ray met at p, worked out there: what it sends of its own, and of what arrives the share it
// gives back. byVoxel: the same as the voxels have it, where no probe knows.
vec3 lightWas = vec3(0.0);  // what that sent the last frame, where wasKnown (while uWorldThenOn is 1)
bool wasKnown = false;
vec3 shapeLight(OccluderShape s, vec3 p, vec3 n, vec3 byVoxel) {
    float sure;
    vec3  e = arrivesAt(p, n, sure);
    lightWas = mix(byVoxel, s.glow.rgb * uHitPreWas + s.color.rgb * arrived, sure), wasKnown = true;
    return mix(byVoxel, s.glow.rgb * uHitPre + s.color.rgb * e, sure);
}
// The same of what moves (no voxel has it).
vec3 moverLight(int i, vec3 p, vec3 n) {
    float sure;
    vec3  e = arrivesAt(p, n, sure);
    lightWas = uMovers[5 * i + 4].rgb * uHitPreWas + uMovers[5 * i + 3].rgb * arrived;
    return uMovers[5 * i + 4].rgb * uHitPre + uMovers[5 * i + 3].rgb * e;
}
// The light of the shape a ray met at p, which faces n: of the voxel that has that face. False: none has.
bool shapeTells(vec3 p, vec3 n, float radius, out vec3 light, out int lv, out ivec3 cell) {
    light = vec3(0.0), cell = ivec3(0), lv = voxLevelAt(p);
    if (lv < 0) return false;
    for (int i = 0; i < 3; ++i) {
        // (just inside of it; else a little out: a shape is a bevel smaller than what is drawn of it, and voxelized)
        vec3 q = p + n * (i == 0 ? -0.002 : i == 1 ? 0.02 : -0.03);
        cell = ivec3(floor((q - uVoxLevel[lv].xyz) / voxSize(lv)));
        uint  m    = voxSides(lv, cell);
        float most = 0.2;
        int   side = -1;
        for (int a = 0; a < 3; ++a) {
            int s = 2 * a + (n[a] > 0.0 ? 1 : 0);
            if ((m & (1u << uint(s))) != 0u && n[a] * n[a] > most) most = n[a] * n[a], side = s;
        }
        if (side < 0) continue;
        voxMet = side;
        light  = max(voxRadianceCone(lv, cell, q, -n, radius), vec3(0.0));
        return true;
    }
    return false;
}
// Whether what a ray met (in level lv) is there as it is: one of the exact shapes, or what moves.
bool onto(int lv) { return voxExact || (lv < 0 && voxMoved >= 0); }
// What the voxels have for a ray from p, off its surface already: 2 light, 0 nothing in the way, 3 nothing to be told: it
// met a surface from behind, so it came from inside a wall. open: a way in which all is open for `clear` m. size: of
// the cell that takes the ray.
uniform float uFirst;
// Where the surface itself is that p stands off from (w 0: not told). The exact shapes are met from there: as far off as the
// voxels need, a ray in a gap of a few centimetres has a tenth of it behind it.
vec4 voxStart = vec4(0.0);
vec3 voxAt = vec3(0.0);  // where it met something
uniform float uGives;
float voxGives = 1.0;  // how much of the light what it met gives back, where that is known
int voxelsTell(vec3 p, vec3 d, float past, float far, vec3 open, float clear, float size, out vec3 light, out float dist, out int lv, out ivec3 cell) {
    int   k = voxLevelAt(p);
    float th;
    light = vec3(0.0), dist = far, voxBack = voxExact = wasKnown = false, voxGives = 1.0;
    // What stands still as it is, and what else there is before it from the voxels.
    int   shape = -1;
    vec3  start = voxStart.w > 0.0 ? voxStart.xyz : p;
    float solid = closestStaticShape(start, d, far, shape);
    if (shape >= 0 && solid <= 0.0 && voxStart.w > 0.0) start = p, solid = closestStaticShape(p, d, far, shape);
    if (shape >= 0 && solid <= 0.0) { lv = -1, cell = ivec3(0); return 3; }
    bool  met = voxMarchElse(p, d, past, solid, lv, cell, th);
    // (By an inside corner the place may lie a hair past the other surface as the voxels have it, and a ray that all
    // but slides along a roof may pass between two voxels that have it a hair apart: through a wall thinner than a
    // voxel both were out. What they see out there must be seen from further off the surface too.)
    if (!met && !voxBack && shape < 0 && (min(abs(d.x), min(abs(d.y), abs(d.z))) < 0.03 || (k >= 0 && max(sidesAt(k, p), sidesAt(k, p + d * 0.75 * voxSize(k))) > 1))) {
        p += open * clear;
        met = voxMarchElse(p, d, past, far, lv, cell, th);
    }
    vec3 a = abs(d);
    if (!met && !voxBack && shape < 0 && min(a.x, min(a.y, a.z)) < 0.01) {
        // (Still nothing: leaning as little the other way it must see out as well, or it slid along a roof.)
        vec3  lean = vec3(a.x < 0.01 ? -d.x : d.x, a.y < 0.01 ? -d.y : d.y, a.z < 0.01 ? -d.z : d.z);
        int   l;
        ivec3 c;
        if (voxMarchElse(p, lean, past, 16.0, l, c, th) || voxBack) { lv = -1; return 3; }
    }
    // (However far off that surface is: a ray that all but slides along a wall is in it for metres.)
    if (voxBack || (!met && shape < 0)) { lv = -1; return voxBack ? 3 : 0; }
    if (!met) th = solid;
    // (as wide as a quarter of a direction of the cascade that takes it)
    float ends = uFirst * size, mip = th <= ends ? 8.0 : th <= 4.0 * ends ? 16.0 : th <= 16.0 * ends ? 32.0 : 64.0;
    float tanHalf = voxWide > 0.0 ? voxWide : sqrt(max(2.0 * mip * mip - 1.0, 0.0)) / max(mip * mip - 1.0, 1e-3);
    dist = th, voxExact = !met;
    voxAt = (met ? p : start) + d * th;
    if (!met) {
        voxFaced = occNormal(uOccShapes[shape], voxAt);
        if (uOccShapes[shape].color.a > 0.5) voxGives = max(uOccShapes[shape].color.r, max(uOccShapes[shape].color.g, uOccShapes[shape].color.b));
        bool told = shapeTells(voxAt, voxFaced, tanHalf * th, light, lv, cell);
        if (uHitExact > 0 && uOccShapes[shape].color.a > 0.5) light = shapeLight(uOccShapes[shape], voxAt, voxFaced, light), told = true;
        if (told) return 2;
        lv = -1;
        return 3;
    }
    if (lv < 0 && voxMoved >= 0) {
        voxFaced = voxMoverFaces(voxMoved, p + d * th), light = moverLight(voxMoved, p + d * th, voxFaced);
        return 2;
    }
    light = max(voxRadianceCone(lv, cell, p + d * (th + 0.05 * voxSize(lv)), d, tanHalf * th), vec3(0.0));
    int side = sideOf(lv, cell, d);
    if (side >= 0) voxFaced = voxPlane(lv, cell, side).xyz;
    return 2;
}
)";
// What a ray told now and the last frame, where voxelsTell left out what moves: that is met here, where it is and where
// it was. was: what it told then and how far off that was (0: not known).
const char* kWorldThen = R"(
void moversTell(vec3 o, vec3 d, inout int src, inout vec3 light, inout float dist, inout int lv, out vec4 was) {
    was = src == 0 ? vec4(light, dist) : wasKnown ? vec4(lightWas, dist) : vec4(0.0);
    float then = voxMoverAt(o, d, 0.0, dist, true);
    int   i = voxMoved;
    if (i >= 0) { vec3 p = o + d * then; moverLight(i, p, voxMoverFacing(i, p, true)), was = vec4(lightWas, max(then, 1e-3)); }
    float now = voxMoverAt(o, d, 0.0, dist, false);
    i = voxMoved;
    if (i >= 0) voxAt = o + d * now, voxFaced = voxMoverFacing(i, voxAt, false), light = moverLight(i, voxAt, voxFaced), dist = now, src = 2, lv = -1, voxExact = false, voxMoved = i;
}
)";
// What the last frame shows of a place.
const char* kWorldShown = R"(
uniform sampler2D uDepth, uNormal, uMoved, uHistory, uHistoryGeo;
uniform float uHistoryScale, uHistoryDepth;
uniform mat4  uViewProj, uPrevViewProj;
uniform vec2  uProj;
float edgeFade(vec2 uv) { vec2 v = clamp(abs(uv * 2.0 - 1.0) * 5.0 - 4.0, 0.0, 1.0); return clamp(1.0 - dot(v, v), 0.0, 1.0); }
float sceneAhead(vec2 uv) { return uProj.y / (textureLod(uDepth, uv, 0.0).r * 2.0 - 1.0 + uProj.x); }
// The light p had on the last frame, where that frame shows it (p is on the screen at `at` now).
bool shownLight(vec3 p, vec2 at, float grain, out vec3 light) {
    vec4 was = uPrevViewProj * vec4(p - textureLod(uMoved, at, 0.0).xyz, 1.0);
    vec2 old = was.xy / max(was.w, 1e-4) * 0.5 + 0.5;
    light = vec3(0.0);
    if (was.w <= 0.05 || min(edgeFade(at), edgeFade(old)) < max(grain, 1e-3)) return false;
    float then = textureLod(uHistoryGeo, old, 0.0).w;
    if (then <= 0.0 || abs(1.0 / then - 1.0 / was.w) >= uHistoryDepth * mix(0.5, 2.0, grain)) return false;
    light = textureLod(uHistory, old, 0.0).rgb * uHistoryScale;
    return !any(isnan(light)) && !any(isinf(light));
}
uint  grainOf = 0u;  // 1: the last frame's
float grainAt(vec2 at) { return fract(52.9829189 * fract(dot(at, vec2(0.06711056, 0.00583715))) + float((uFrame - grainOf) % 64u) * 0.618034); }
// The same for a place met by a ray, which the screen shows or not. (Not of a mirror: its picture there is what it shows
// the eye.)
bool shownAt(vec3 p, float grain, out vec3 light) {
    vec4 c  = uViewProj * vec4(p, 1.0);
    vec2 at = c.xy / max(c.w, 1e-4) * 0.5 + 0.5;
    light   = vec3(0.0);
    return c.w > 0.05 && all(greaterThan(at, vec2(0.0))) && all(lessThan(at, vec2(1.0))) && abs(sceneAhead(at) - c.w) < 0.02 + 0.004 * c.w &&
           textureLod(uNormal, at, 0.0).w < 1.05 && shownLight(p, at, grain, light);
}
)";
// Where the rays of the first set start: on what the pixels show.
const char* kWorldStarts = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba32f, binding = 0) uniform image2D uFromOut;
layout(rgba16f, binding = 1) uniform writeonly image2D uFacingOut;
layout(rgba16f, binding = 2) uniform image2D uThenOut;
uniform sampler2D uDepth, uNormal;
uniform mat4  uInvViewProj, uViewProj;
uniform vec2  uProj;
uniform ivec2 uScreen;
void main() {
    ivec2 ray = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(ray, imageSize(uFromOut)))) return;
    if (worldRepeats(ray)) {  // (unless what it left from has gone, and it would start in the air)
        vec4 w = imageLoad(uFromOut, ray), c = uViewProj * vec4(w.xyz, 1.0);
        vec2 at = c.xy / max(c.w, 1e-4) * 0.5 + 0.5;
        if (imageLoad(uThenOut, ray).w > 0.0 && w.w > 0.0 &&
            !(c.w > 0.05 && all(greaterThan(at, vec2(0.0))) && all(lessThan(at, vec2(1.0))) && uProj.y / (textureLod(uDepth, at, 0.0).r * 2.0 - 1.0 + uProj.x) > c.w * 1.02 + 0.02)) return;
        imageStore(uThenOut, ray, vec4(0.0));
    }
    ivec2 px    = min(worldPixel(ray), uScreen - 1);
    float depth = texelFetch(uDepth, px, 0).r;
    vec3  n     = texelFetch(uNormal, px, 0).xyz;
    if (depth >= 0.99999 || dot(n, n) < 1e-4 || any(isnan(n))) { imageStore(uFromOut, ray, vec4(0.0)); return; }
    vec4 w = uInvViewProj * vec4((vec2(px) + 0.5) / vec2(uScreen) * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    imageStore(uFromOut, ray, vec4(w.xyz / w.w, 1.0)), imageStore(uFacingOut, ray, vec4(normalize(n), 0.0));
}
)";
const char* kWorldRays = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba32f, binding = 0) uniform readonly image2D uFrom;
layout(rgba16f, binding = 1) uniform readonly image2D uFacing;
layout(rgba16f, binding = 2) uniform writeonly image2D uFoundOut;
layout(rgba32f, binding = 3) uniform writeonly image2D uOnFromOut;
layout(rg32ui, binding = 4) uniform readonly uimage2D uWay;
layout(rgba16f, binding = 5) uniform writeonly image2D uOnFacingOut;
layout(rgba32f, binding = 6) uniform readonly image2D uLanded;
layout(rgba16f, binding = 7) uniform readonly image2D uLandedFacing;
layout(rgba16f, binding = 8) uniform writeonly image2D uThenOut;
uniform samplerCube uSky;
uniform vec3  uEyeAt;
uniform int   uHasSky, uSteps, uOnward;
uniform float uSkyLod, uSkyScale, uFraction, uThickness, uMaxDistance, uPixelScale, uBack;
uniform mat4  uInvViewProj;
uniform ivec2 uScreen;
// The light of what the ray meets on the screen and how far off it is; 0: nothing told there. from: as far as the
// screen saw the ray in front of everything.
float onScreen(vec3 o, vec3 d, vec2 at, out vec3 light, out float from) {
    float len = uMaxDistance;
    vec4  c0 = uViewProj * vec4(o, 1.0), c1 = uViewProj * vec4(o + d * len, 1.0);
    from = 0.0, light = vec3(0.0);
    if (c1.w < 0.05) len *= (c0.w - 0.05) / max(c0.w - c1.w, 1e-6), c1 = uViewProj * vec4(o + d * len, 1.0);
    vec2  s0 = c0.xy / c0.w * 0.5 + 0.5, s1 = c1.xy / c1.w * 0.5 + 0.5;
    float pixels = max(length((s1 - s0) * vec2(uScreen)), 1e-3);
    float reach  = min(1.0, uFraction * float(max(uScreen.x, uScreen.y)) / pixels), first = min(1.5 / pixels, reach);
    float grain  = grainAt(at);
    float w0 = 1.0 / c0.w, w1 = 1.0 / c1.w, dw = c1.w - c0.w, seen = 0.0;
    #define WAY(u) (abs(dw) > 1e-4 ? len * (1.0 / mix(w0, w1, (u)) - c0.w) / dw : len * (u))
    for (int i = 0; i < uSteps; ++i) {
        float u = mix(first, reach, (float(i) + grain) / float(uSteps));
        vec2  s = mix(s0, s1, u);
        if (any(lessThan(s, vec2(0.0))) || any(greaterThan(s, vec2(1.0)))) break;
        float scene = sceneAhead(s), behind = 1.0 / mix(w0, w1, u) - scene;
        if (behind <= 0.0) { seen = u; continue; }
        if (behind >= uThickness * scene) break;
        float a = seen, b = u;
        for (int k = 0; k < 4; ++k) {
            float m = 0.5 * (a + b);
            if (1.0 / mix(w0, w1, m) - sceneAhead(mix(s0, s1, m)) > 0.0) b = m; else a = m;
        }
        float th  = WAY(b);
        vec2  hit = mix(s0, s1, b);
        // (What stands still is met as it is, not as thick as it may be behind what is shown of it: a ray that passed
        // behind a slat of 3 cm ended there. By what is shown, not by where the ray is: that is behind it.)
        vec3 met = o + d * th;
        vec4 there = uInvViewProj * vec4(hit * 2.0 - 1.0, textureLod(uDepth, hit, 0.0).r * 2.0 - 1.0, 1.0);
        there.xyz /= there.w;
        if (!onShape(there.xyz, there.xyz, there.xyz) && shownLight(met, hit, grain, light)) return th;
        break;
    }
    from = WAY(seen);
    return 0.0;
}
void main() {
    ivec2 ray = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(ray, imageSize(uFrom)))) return;
    bool goesOn = worldGoesOn(ray) && !worldRepeats(ray / 2);
    if (goesOn) imageStore(uOnFromOut, ray / 2, vec4(0.0));
    if (worldRepeats(ray)) grainOf = 1u;
    vec4 from0 = imageLoad(uFrom, ray), way = worldAimed(imageLoad(uWay, ray).xy), was = vec4(0.0);
    if (uWorldThenOn == 1) imageStore(uThenOut, ray, was);
    if (from0.w == 0.0 || way.w <= 0.0) { imageStore(uFoundOut, ray, vec4(0.0)); return; }
    vec3  p     = from0.xyz, n = imageLoad(uFacing, ray).xyz, d = way.xyz, light;
    float ahead = max((uViewProj * vec4(p, 1.0)).w, 0.05), bias = max(2.0 * ahead * uPixelScale, 0.005), seen;
    float dist  = onScreen(p + n * bias, d, vec2(ray), light, seen);
    voxAlone = uWorldThenOn == 1;
    if (dist > 0.0 && voxAlone && min(voxMoverAt(p + n * bias, d, 0.0, dist * 1.05 + 0.05, false), voxMoverAt(p + n * bias, d, 0.0, dist * 1.05 + 0.05, true)) < dist * 1.05 + 0.05) dist = 0.0, seen = 0.0;
    int   src   = 1, lv = -1;
    ivec3 cell  = ivec3(0);
    if (dist > 0.0) {
        vec3 inside = p + n * bias + d * dist;
        lv = voxLevelAt(inside), voxMet = -1;
        if (lv >= 0) cell = ivec3(floor((inside + d * 0.05 * voxSize(lv) - uVoxLevel[lv].xyz) / voxSize(lv)));
    } else {
        int k = voxLevelAt(p);
        voxStart = vec4(p + n * (0.0005 + 1e-4 * ahead), 1.0);
        src = voxelsTell(p + n * bias, d, max(0.0, seen - 2.0 * voxSize(k >= 0 ? k : uVoxLevels - 1)), uMaxDistance, normalize(uEyeAt - p), min(uBack, 0.25 * ahead), worldSize(int(worldLevel(p))),
                         light, dist, lv, cell);
        if (src == 3) { imageStore(uFoundOut, ray, uHitExact == 5 ? vec4(1.0, 0.0, 0.0, 0.5) : vec4(0.0)); return; }
        if (src == 0) light = uHasSky == 1 ? textureLod(uSky, d, uSkyLod).rgb * uSkyScale : vec3(0.0), dist = kWorldSky;
        if (voxAlone) moversTell(voxStart.xyz, d, src, light, dist, lv, was), imageStore(uThenOut, ray, worldHalf(was));
        if (src == 0) src = 4;
        // An exact shape, where the screen shows it: with the light of that very place, finer than a voxel's.
        if (src == 2 && voxExact && uSteps > 0 && uHitExact == 0) {
            vec3 shown;
            if (shownAt(voxAt, grainAt(vec2(ray)), shown)) light = shown;
        }
    }
    int side = sideOf(lv, cell, d);
    if (uHitExact == 8) {  // (R: does not know what it told the last frame, G: does. The same for then as for now, or the change counts it again)
        light = was.w > 0.0 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0), dist = 0.5;
        imageStore(uThenOut, ray, vec4(light, was.w > 0.0 ? 0.5 : 0.0));
    }
    if (uHitExact == 5) light = vec3(0.0, src == 1 ? 1.0 : 0.0, src != 1 ? 1.0 : 0.0), dist = 0.5;  // (it goes on, or the second set has none to count)
    imageStore(uFoundOut, ray, worldHalf(vec4(max(light, vec3(0.0)), max(dist, 1e-3))));
    // Where it landed the light goes on from (one in four of these from where the last of them did: so there are probes
    // out of sight too).
    if (goesOn) {
        vec4 from = vec4(0.0), facing = vec4(0.0), last = imageLoad(uLanded, ray / 2);
        if (uOnward == 0) from.w = 0.0;
        else if (worldWanders(ray / 2) && last.w > 0.0) from = last, facing = imageLoad(uLandedFacing, ray / 2);
        else if ((side >= 0 || (src == 2 && onto(lv))) && (src != 2 || voxGives >= uGives)) from = vec4(src == 2 ? voxAt : p + n * bias + d * dist, cameBy(d)), facing = vec4(src == 1 ? voxPlane(lv, cell, side).xyz : voxFaced, 0.0);
        imageStore(uOnFromOut, ray / 2, from), imageStore(uOnFacingOut, ray / 2, facing);
    }
    if (uStatsOn == 1) atomicAdd(uStats[10 + src], 1u);
}
)";
// The second set: from where those landed, through the voxels alone.
const char* kWorldOn = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba32f, binding = 0) uniform readonly image2D uFrom;
layout(rgba16f, binding = 1) uniform readonly image2D uFacing;
layout(rgba16f, binding = 2) uniform writeonly image2D uFoundOut;
layout(rg32ui, binding = 4) uniform readonly uimage2D uWay;
layout(rgba32f, binding = 6) uniform writeonly image2D uLandedOut;
layout(rgba16f, binding = 7) uniform writeonly image2D uLandedFacingOut;
layout(rgba16f, binding = 8) uniform writeonly image2D uThenOut;
uniform samplerCube uSky;
uniform int   uHasSky;
uniform float uSkyLod, uSkyScale, uMaxDistance;
void main() {
    ivec2 ray = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(ray, imageSize(uFrom)))) return;
    vec4  p = imageLoad(uFrom, ray), found = vec4(0.0), landed = vec4(0.0), facing = vec4(0.0), was = vec4(0.0);
    voxAlone = uWorldThenOn == 1;
    vec4 way = worldAimed(imageLoad(uWay, ray).xy);
    if (p.w > 0.0 && way.w > 0.0) {
        vec3  n = imageLoad(uFacing, ray).xyz, d = way.xyz, back = wayBack(p.w), o = p.xyz + n * 0.01, light;
        int   k = voxLevelAt(o);
        if (k >= 0 && sidesAt(k, o) > 1) o += back * 0.1;
        float dist;
        int   lv;
        ivec3 cell;
        voxStart = vec4(p.xyz + n * 0.001, 1.0);
        int src = voxelsTell(o, d, 0.0, uMaxDistance, back, 0.1, worldSize(int(worldLevel(p.xyz)) + uWorldSecond), light, dist, lv, cell);
        if (src == 0)
            light = uHasSky == 1 ? textureLod(uSky, d, uSkyLod).rgb * uSkyScale : vec3(0.0), dist = kWorldSky;
        if (voxAlone && src != 3) moversTell(voxStart.xyz, d, src, light, dist, lv, was);
        found = vec4(light, max(dist, 1e-3));
        int side = sideOf(lv, cell, d);
        // (One that met a surface from behind came from inside a wall, as where the roof stands on it: it tells nothing.)
        if (src == 3) found.w = 0.0, side = -1;
        if (uHitExact == 8 && src != 3) found = vec4(was.w > 0.0 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0), 0.5), was = vec4(found.rgb, was.w > 0.0 ? 0.5 : 0.0);
        if (uHitExact == 5) found = vec4(src == 3 ? 1.0 : 0.0, 0.0, src == 3 ? 0.0 : 1.0, 0.5);
        if ((side >= 0 || (src == 2 && onto(lv))) && voxGives >= uGives) landed = vec4(voxAt, cameBy(d)), facing = vec4(voxFaced, 0.0);
    }
    imageStore(uFoundOut, ray, worldHalf(found)), imageStore(uLandedOut, ray, landed), imageStore(uLandedFacingOut, ray, facing);
    if (uWorldThenOn == 1) imageStore(uThenOut, ray, worldHalf(was));
}
)";
const char* kWorldArriving = R"(
vec4 voxArriving(vec3 p, vec3 n) { return worldLight(p, n, uWorldSecond); }
)";
const char* kWorldBlocked = R"(
bool worldBlocked(vec3 a, vec3 b) {
    vec3  d = b - a;
    float t = length(d), th;
    int   lv;
    ivec3 cell;
    return t > 1e-4 && (occludedStatic(a, b) || voxMarchElse(a, d / t, 0.0, t, lv, cell, th) || voxBack);
}
)";
// How much more light a pixel gets than the cells round it have, for what stands near it: the mean of what its own rays
// said, as a share of the cells' light, so that it holds while the light comes and goes.
const char* kWorldNear = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
uniform sampler2D uDepth, uNormal, uMoved, uSaid, uHad, uHadGeo;
uniform mat4  uInvViewProj, uPrevViewProj;
uniform ivec2 uScreen;
uniform int   uHas;
uniform float uFrames;
void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(px, uScreen))) return;
    float depth = texelFetch(uDepth, px, 0).r;
    vec3  n     = texelFetch(uNormal, px, 0).xyz;
    imageStore(uOut, px, vec4(0.0));
    if (depth >= 0.99999 || dot(n, n) < 1e-4 || any(isnan(n))) return;
    n = normalize(n);
    vec4 w = uInvViewProj * vec4((vec2(px) + 0.5) / vec2(uScreen) * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0), had = vec4(0.0);
    vec3 p = w.xyz / w.w;
    if (uHas == 1) {
        vec4  was = uPrevViewProj * vec4(p - texelFetch(uMoved, px, 0).xyz, 1.0);
        ivec2 old = ivec2(floor((was.xy / max(was.w, 1e-4) * 0.5 + 0.5) * vec2(uScreen)));
        if (was.w > 0.05 && all(greaterThanEqual(old, ivec2(0))) && all(lessThan(old, uScreen))) {
            vec4 geo = texelFetch(uHadGeo, old, 0);
            if (abs(geo.w - was.w) < 0.02 * was.w && dot(geo.xyz, n) > 0.8) had = texelFetch(uHad, old, 0);
            if (any(isnan(had)) || any(isinf(had))) had = vec4(0.0);
        }
    }
    ivec2 ray = px / uWorldApart;
    if (worldPixel(ray) == px) {
        vec4 said = texelFetch(uSaid, ray, 0);
        if (said.w > 0.0) {
            vec4 has = worldLight(p, n, 0);
            vec3 share = clamp(said.rgb / max(has.rgb, 0.02 * dot(has.rgb, vec3(0.3333)) + 1e-5), vec3(-64.0), vec3(64.0));
            had.w = min(had.w + said.w, max(uFrames, said.w)), had.rgb += (share - had.rgb) * said.w / had.w;
        }
    }
    imageStore(uOut, px, worldHalf(had));  // (told anew each frame: cut each time, a mean of 32 frames sank by half a hundredth)
}
)";

// Each pixel's light from the probes round it: what falls on it, and what a rough surface mirrors of it. Alpha -1: no
// probe knows it.
const char* kWorldPixels = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
layout(rgba16f, binding = 1) uniform writeonly image2D uOutSpec;
uniform sampler2D uDepth, uNormal, uNear;
uniform mat4  uInvViewProj;
uniform vec3  uEye;
uniform ivec2 uScreen;
uniform int   uNearWide;
uniform vec2  uProj;
void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(px, uScreen))) return;
    float depth = texelFetch(uDepth, px, 0).r;
    vec3  n     = texelFetch(uNormal, px, 0).xyz;
    if (depth >= 0.99999 || dot(n, n) < 1e-4 || any(isnan(n))) { imageStore(uOut, px, vec4(0.0)); imageStore(uOutSpec, px, vec4(0.0)); return; }
    n = normalize(n);
    vec4 w = uInvViewProj * vec4((vec2(px) + 0.5) / vec2(uScreen) * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0), light, along;
    vec3 p = w.xyz / w.w;
    worldLights(p, n, normalize(reflect(normalize(p - uEye), n)), light, along);
    if (uNearWide == -2) light = worldLight(p, n, uWorldSecond), light.a = 1.0;
    if (uNearWide == -3) light = vec4(worldLight(p, n, 0).a, worldLight(p, n, 1).a, worldLight(p, n, 2).a, 1.0);
    if (uNearWide >= 0) {  // (with what the pixels of the same surface beside it were told)
        float ahead = uProj.y / (depth * 2.0 - 1.0 + uProj.x), size = worldSize(int(worldLevel(p)));
        vec4  sum = vec4(0.0);
        for (int y = -uNearWide; y <= uNearWide; ++y)
            for (int x = -uNearWide; x <= uNearWide; ++x) {
                ivec2 q = px + ivec2(x, y);
                if (any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, uScreen))) continue;
                vec4 had = texelFetch(uNear, q, 0);
                if (had.w <= 0.0) continue;
                vec4 o = uInvViewProj * vec4((vec2(q) + 0.5) / vec2(uScreen) * 2.0 - 1.0, texelFetch(uDepth, q, 0).r * 2.0 - 1.0, 1.0);
                float off = abs(dot(o.xyz / o.w - p, n)) / (0.1 * size), turn = max(dot(normalize(texelFetch(uNormal, q, 0).xyz), n), 0.0);
                sum += vec4(had.rgb, 1.0) * had.w * exp(-off * off - float(x * x + y * y) / float(max(uNearWide * uNearWide, 1))) * pow(turn, 8.0);
            }
        if (sum.w > 0.0) light.rgb *= max(1.0 + sum.rgb / sum.w, 0.0);
    }
    imageStore(uOut, px, vec4(light.rgb, light.a > 0.0 ? 0.0 : -1.0)), imageStore(uOutSpec, px, vec4(along.a > 0.0 ? along.rgb : light.rgb, 0.0));
}
)";

// What the smooth surfaces mirror: one ray a pixel along the mirrored way, to the exact shapes and the voxels; over the
// probes' light along it (kWorldPixels) as the surface is rougher. Alpha 1: told, the whole sky's picture is not asked.
const char* kWorldMirror = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 1) uniform image2D uSpec;
uniform samplerCube uSky;
uniform int   uHasSky;
uniform float uSkyMips, uSkyScale, uMaxDistance, uPixelScale;
uniform mat4  uInvViewProj;
uniform vec3  uEyeAt;
uniform ivec2 uScreen;
void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(px, uScreen))) return;
    float depth = texelFetch(uDepth, px, 0).r, rough = texelFetch(uMoved, px, 0).a;
    if (depth >= 0.99999 || rough >= 0.4) return;
    vec3 n = texelFetch(uNormal, px, 0).xyz;
    if (dot(n, n) < 1e-4 || any(isnan(n))) return;
    n = normalize(n);
    vec4  w = uInvViewProj * vec4((vec2(px) + 0.5) / vec2(uScreen) * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec3  p = w.xyz / w.w, eye = normalize(uEyeAt - p), d = normalize(reflect(-eye, n)), light, shown;
    float ahead = uProj.y / (depth * 2.0 - 1.0 + uProj.x), dist;
    vec4  soft  = imageLoad(uSpec, px);
    int   lv;
    ivec3 cell;
    vec3  o = p + n * max(2.0 * ahead * uPixelScale, 0.005);
    voxWide = max(rough * rough, 0.01);
    int src = voxelsTell(o, d, 0.0, uMaxDistance, eye, min(0.15, 0.25 * ahead), worldSize(int(worldLevel(p))), light, dist, lv, cell);
    if (src == 0) light = uHasSky == 1 ? textureLod(uSky, d, rough * uSkyMips).rgb * uSkyScale : vec3(0.0);
    else if (src == 3) light = soft.rgb;
    else if (voxExact && shownAt(o + d * dist, 0.5, shown)) light = shown;
    imageStore(uSpec, px, vec4(mix(max(light, vec3(0.0)), soft.rgb, clamp((rough - 0.3) / 0.1, 0.0, 1.0)), 1.0));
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
uniform sampler2D uNow, uHistory, uHistoryGeo, uDepth, uNormal, uAo, uFrames, uNowSpec, uHistorySpec, uMoved, uTurn, uTurnPlace;
uniform int   uStill;      // the light needs no history here
uniform int   uAlone;      // 0: a leaf come into view looks for its surface's light round about like a wall
uniform int   uTurnOn;     // by how much the last frame's light has changed is known (SplitCascades::TurnTexture)
uniform float uTurnTile;   // pixels a texel of it
uniform mat4  uInvViewProj, uPrevViewProj, uPrevInvViewProj;
uniform int   uBorrow;
uniform vec2  uProj;
uniform ivec2 uScreen;
uniform float uHistoryScale, uHistoryDistance, uFastFraction, uMaxFast;
uniform int   uCutSwitched;
uniform vec3  uEye;
uniform int   uMaxFrames, uHistoryValid;
uniform float uRound, uYoung;  // the frames roundNow counts as, and the most a pixel begins with
uniform float uRoundReach;     // px roundNow looks round; 0: kRoundNear, and what falls off the picture is left out
const float kRoundNear = 72.0;  // px
const float kAlone     = 1024.0;  // in the frames kept: nothing of this surface was round about when it came into view
bool onSurface(ivec2 q, vec3 p, vec3 n, float ahead) {
    if (any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, uScreen))) return false;
    if (dot(texelFetch(uNormal, q, 0).xyz, n) < 0.95) return false;
    vec4 h = uInvViewProj * vec4((vec2(q) + 0.5) / vec2(uScreen) * 2.0 - 1.0, texelFetch(uDepth, q, 0).r * 2.0 - 1.0, 1.0);
    return abs(dot(h.xyz / h.w - p, n)) <= 0.01 * ahead;
}
// This frame's light round about on the surface at p that faces n: one probe's frame of a small bright window is
// a speck or nothing. Probes near each other share a block's few rays and are wrong together: it looks past that block,
// and nearer again where that is another surface. The share of the taps that were on that surface.
float roundNow(ivec2 px, vec3 p, vec3 n, float ahead, float noise, inout vec3 light, inout vec3 spec) {
    const int kTaps = 16;
    float some = 1.0, reach = uRoundReach > 0.0 ? uRoundReach : kRoundNear;
    ivec2 top  = uScreen - 1;
    for (int i = 0; i < kTaps; ++i) {
        if (i == kTaps / 4 && some < 1.5) return 0.0;  // (a leaf, a branch: nothing of the same surface near)
        float a = 2.39996323 * (float(i) + 16.0 * noise), r = reach * sqrt((float(i) + 0.5) / float(kTaps));
        ivec2 q = px + ivec2(r * vec2(cos(a), sin(a)));
        if (uRoundReach > 0.0) q = top - abs(top - abs(q));  // (turned back at the picture's edge, where half would be lost)
        bool  on = onSurface(q, p, n, ahead);
        if (!on && uRoundReach > kRoundNear) {
            q  = px + ivec2(vec2(q - px) * (kRoundNear / uRoundReach));
            on = onSurface(q, p, n, ahead);
        }
        if (!on) continue;
        light += texelFetch(uNow, q, 0).rgb, spec += texelFetch(uNowSpec, q, 0).rgb, some += 1.0;
    }
    light /= some, spec /= some;
    return (some - 1.0) / float(kTaps);
}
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
    vec3  turn = vec3(0.0);
    float noise = 0.0, alone = 0.0;
    if (uHistoryValid == 1) {
        // (where the surface was: what moved by itself is followed)
        vec4 was = uPrevViewProj * vec4(p - texelFetch(uMoved, px, 0).xyz, 1.0);
        vec2 old = was.xy / max(was.w, 1e-4) * 0.5 + 0.5;
        noise = fract(52.9829189 * fract(dot(vec2(px), vec2(0.06711056, 0.00583715))) + float(uFrame % 64u) * 0.618034);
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
                    // (frames kept, 32 x the fast update amount in fifteenths, and kAlone)
                    float v = texelFetch(uFrames, q, 0).r;
                    if (v >= kAlone) v -= kAlone, alone += k;
                    float fa = floor(v / 32.0);
                    hadS += texelFetch(uHistorySpec, q, 0).rgb * k;
                    had += h.rgb * k, aoHad += h.a * k, frames += (v - 32.0 * fa) * k, fastHad += fa / 15.0 * k, ws += k;
                }
        }
        if (uTurnOn == 1 && was.w > 0.05) {
            // (from the blocks round where the pixel was, those about as far off first)
            vec2  g  = old * vec2(uScreen) / uTurnTile - 0.5;
            ivec2 b  = ivec2(floor(g)), top = textureSize(uTurn, 0) - 1;
            vec2  f  = g - vec2(b);
            float ts = 1e-6;
            for (int i = 0; i < 4; ++i) {
                ivec2 o = ivec2(i & 1, i >> 1), q = clamp(b + o, ivec2(0), top);
                float at = texelFetch(uTurnPlace, q, 0).w;
                if (at <= 0.0) continue;
                float k = (o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y) * (exp2(-25.0 * abs(at - was.w) / was.w) + 1e-3);
                turn += texelFetch(uTurn, q, 0).rgb * k, ts += k;
            }
            turn /= ts;
        }
        lost = ws <= 1e-3;
        vec3  told = now, toldS = nowS;
        float share = lost && uRound > 0.0 ? roundNow(px, p, n, ahead, noise, told, toldS) : 0.0;
        // (Where none of this surface is round about, a leaf or a branch, the last frame had none either.)
        if (lost && uBorrow == 1 && was.w > 0.05 && (share > 0.0 || uRound <= 0.0 || uAlone == 0)) {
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
                // view outside had the room's light on it. The more it differs from this frame's own there (off by
                // a third at most, but for that) the less of it is kept.
                vec3  a   = had / sum * uHistoryScale, d = abs(a - told);
                float off = max(max(d.r, d.g), d.b) / max(max(max(max(a.r, a.g), a.b), max(max(told.r, told.g), told.b)), 1e-5);
                had /= sum, hadS /= sum, ws = 1.0, borrowed = true;
                frames = min(frames / sum, uYoung) * (1.0 - smoothstep(0.3, 0.6, off));
            }
        }
        if (lost && uRound > 0.0 && share <= 0.0 && !borrowed) alone = float(uAlone);
        if (share > 0.0) {
            if (!borrowed) had = hadS = vec3(0.0), frames = 0.0, turn = vec3(0.0);
            float more = uRound * share, by = more / ((frames + more) * max(uHistoryScale, 1e-12));
            had = had * (frames / (frames + more)) + told * by, hadS = hadS * (frames / (frames + more)) + toldS * by;
            frames = min(frames + more, uYoung), ws = 1.0, borrowed = true;
            now = mix(now, told, share), nowS = mix(nowS, toldS, share);
        }
    }
    vec3  result = now;
    float kept   = 0.0, ao = aoNow, changed = 0.0;
    if (ws > 1e-3) {
        had /= ws;
        if (uTurnOn == 1) {
            float before = spLum(had);
            had *= 1.0 + turn, hadS *= 1.0 + turn;
            // (half the light come or gone in a frame: another light, not the same one changed)
            fast = max(fast, smoothstep(0.3, 1.0, abs(log2(max(spLum(had), 1e-7) / max(before, 1e-7)))));
        }
        kept = min(floor(frames / ws + 0.5), float(uMaxFrames));
        fast = max(fast, min(fastHad / ws, uMaxFast));
        kept = min(kept, (1.0 - fast) * float(uMaxFrames));
        // Light from a lamp switched on or off (a shot's flash, for one frame): what the history holds
        // is another light, not the same one moved, so it is cut by the same share but with no frame
        // kept at the most. (Lumen keeps a frame where the light moves, MaxFastUpdateModeAmount: a
        // flash's bounce stayed half the next frame and a tenth four frames on.)
        float gone = uCutSwitched == 1 ? clamp((clamp(nowSM.a / uFastFraction, 0.0, 1.0) - 0.2) / 0.8, 0.0, 1.0) : 0.0;
        kept = min(kept, (1.0 - gone) * float(uMaxFrames));
        kept = min(kept, changedKept(p, float(uMaxFrames)));
        // (What came into view a moment ago, not what is short of history because its light changes.)
        // (Not where nothing of its surface was round about as it came: a leaf, a branch.)
        bool young = !lost && uRound > 0.0 && alone < 0.5 * ws && kept < float(uMaxFrames) - 0.5;
        if (young && fast <= 0.0 && gone <= 0.0 && changedKept(p, float(uMaxFrames)) >= float(uMaxFrames)) {
            vec3  about = now, aboutS = nowS;
            float part = roundNow(px, p, n, ahead, noise, about, aboutS) * (1.0 - kept / float(uMaxFrames));
            now = mix(now, about, part), nowS = mix(nowS, aboutS, part);
        }
        // (from probes that stand in the world the light has been gathered over the frames there)
        float part = uStill == 1 ? (nowM.a < 0.0 ? 0.0 : 1.0) : 1.0 / (1.0 + kept);
        result = mix(had * uHistoryScale, now, part);
        changed = abs(spLum(result) - spLum(had * uHistoryScale)) / max(spLum(had * uHistoryScale), 0.02);
        nowS   = mix(hadS / ws * uHistoryScale, nowS, part);
        // (the AO's history held within one deviation of the new AO round the pixel, as Lumen's
        // ShortRangeAO.Temporal.NeighborhoodClampScale 1)
        // (nine texels in four reads: each gathers the four round a corner of this one, w its lowest)
        vec2 texel = 1.0 / vec2(uScreen), low = vec2(px) * texel, high = low + texel;
        vec4 g0 = textureGather(uAo, low), g1 = textureGather(uAo, vec2(high.x, low.y)), g2 = textureGather(uAo, vec2(low.x, high.y));
        vec3 far = vec3(g1.yz, textureGather(uAo, high).y);
        float m1 = (dot(g0, vec4(1.0)) + dot(vec4(far, g2.x), vec4(1.0)) + g2.y) / 9.0;
        float m2 = (dot(g0, g0) + dot(vec4(far, g2.x), vec4(far, g2.x)) + g2.y * g2.y) / 9.0;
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
    imageStore(uOutSpec, px, vec4(nowS, uStill == 1 ? nowSM.a : 0.0));  // (a: 1 where a ray told it, kWorldMirror)
    imageStore(uOutGeo, px, vec4(n, ahead));
    float then = floor(min(kept + 1.0, float(uMaxFrames)) + 0.5);
    bool  stays = then < float(uMaxFrames) && alone > 0.0 && alone >= 0.5 * ws;
    imageStore(uOutFrames, px, vec4(then + 32.0 * ceil(fastNow * 15.0) + (stays ? kAlone : 0.0)));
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
        m = texelFetch(uVoxMask, voxTexel(k, c), 0).r;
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
                shown += d[a] * d[a] * texelFetch(uVoxAlbedo, voxSideTexel(k, c, side), 0).rgb;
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

// Config().Reference: rays of each pixel's own by the cosine, the mean of all since the eye moved.
const char* kReference = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba32f, binding = 0) uniform image2D uSum;
layout(rgba16f, binding = 1) uniform writeonly image2D uOut;
uniform sampler2D   uDepth, uNormal;
uniform samplerCube uSky;
uniform mat4  uInvViewProj;
uniform vec2  uProj;
uniform ivec2 uScreen;
uniform int   uHasSky, uFresh;
uniform float uSkyLod, uSkyScale, uMaxDistance, uPixelScale, uMost;
void main() {
    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(px, uScreen))) return;
    vec2  uv    = (vec2(px) + 0.5) / vec2(uScreen);
    float depth = textureLod(uDepth, uv, 0.0).r;
    vec3  n     = textureLod(uNormal, uv, 0.0).xyz;
    if (depth >= 0.99999 || dot(n, n) < 1e-4 || any(isnan(n))) { imageStore(uOut, px, vec4(0.0, 0.0, 0.0, 1.0)); return; }
    n = normalize(n);
    vec4  w     = uInvViewProj * vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    float ahead = uProj.y / (depth * 2.0 - 1.0 + uProj.x);
    vec3  o     = w.xyz / w.w + n * max(2.0 * ahead * uPixelScale, 0.005);
    vec3  side  = normalize(abs(n.z) < 0.9 ? cross(n, vec3(0.0, 0.0, 1.0)) : cross(n, vec3(1.0, 0.0, 0.0))), up = cross(n, side), sum = vec3(0.0);
    uint  seed  = pcg(uint(px.x) + pcg(uint(px.y) + pcg(uFrame)));
    for (int i = 0; i < 2; ++i) {
        seed = pcg(seed);
        float a = float(seed >> 8u) / 16777216.0 * 6.2831853;
        seed = pcg(seed);
        float r2 = float(seed >> 8u) / 16777216.0, r = sqrt(r2);
        vec3  d  = normalize(side * (r * cos(a)) + up * (r * sin(a)) + n * sqrt(max(1.0 - r2, 1e-6)));
        int   lv;
        ivec3 cell;
        float th;
        voxBack = false;
#ifdef SE_WORLD
        vec3  light;
        int   met = voxelsTell(o, d, 0.0, uMaxDistance, n, 0.0, 0.1, light, th, lv, cell);
        if (met == 2) sum += light;
        else if (met == 0 && uHasSky == 1) sum += textureLod(uSky, d, uSkyLod).rgb * uSkyScale;
#else
        if (voxMarchNear(o, d, 1.0e6, 0.0, uMaxDistance, lv, cell, th)) sum += voxRadiance(lv, cell, d);
        else if (!voxBack && uHasSky == 1) sum += textureLod(uSky, d, uSkyLod).rgb * uSkyScale;
#endif
    }
    vec4 had = uFresh == 1 ? vec4(0.0) : imageLoad(uSum, px);
    if (any(isnan(had))) had = vec4(0.0);
    float frames = min(had.a + 1.0, uMost);  // (the voxels take seconds to settle: what they held before goes)
    had = vec4(mix(had.rgb, 0.5 * sum, 1.0 / frames), frames);
    imageStore(uSum, px, had);
    imageStore(uOut, px, vec4(had.rgb, 1.0));
}
)";

std::string CommonGlsl() { return std::string(kCommon) + ShaderPreprocessor::ProcessFile("assets/shaders/include/blue_noise.glsl") + kCommonTail; }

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
    const std::string common = CommonGlsl();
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
    temporal_  = Make(common + gi::VoxelLighting::ChangedGlsl() + kTemporal, "temporal");
    shortAo_   = Make(common + kShortAo, "short range AO");
    {
        const std::string rays = common + gi::SplitCascades::RaysGlsl() + kTrace, voxels = std::string(gi::VoxelLighting::TraceGlsl()) + gi::VoxelLighting::NearGlsl();
        traceSplit_       = Make("#define SE_VOXELS\n#define SE_SPLIT\n" + voxels + rays, "split trace");
        traceSplitScreen_ = Make("#define SE_SPLIT\n" + rays, "split screen trace");
        reference_        = Make(voxels + common + kReference, "reference");
        if (!Cascades().Init(common) || !traceSplit_ || !traceSplitScreen_) return false;
    }
    surface_   = Make(std::string(gi::VoxelLighting::TraceGlsl()) + kSurface, "voxel view");
    cacheView_ = Make(std::string(gi::RadianceCache::SampleGlsl()) + kCacheView, "cache view");
    gatherView_ = Make(common + kGatherView, "gather view");
    ready_     = place_ && generate_ && trace_ && traceScreen_ && composite_ && filter_ && project_ && integrate_ && temporal_ && shortAo_ && movingShare_ && mark_ && spawn_;
    return ready_;
}

void ScreenProbeGather::Destroy() {
    if (statsBuffer_) glDeleteBuffers(1, &statsBuffer_), statsBuffer_ = 0;
    if (adaptiveBuffer_) glDeleteBuffers(1, &adaptiveBuffer_), adaptiveBuffer_ = 0;
    for (uint32_t* t : {&probePos_[0], &probePos_[1], &probeNormal_, &rayInfo_, &rays_[0], &rays_[1], &rays_[2], &rays_[3], &sh_, &now_, &history_[0], &history_[1], &geo_[0], &geo_[1], &near_[0], &near_[1], &aoNow_, &frames_[0], &frames_[1], &moving_, &probeMoving_, &specNow_, &spec_[0], &spec_[1], &probeScreen_, &tileHeader_, &tileList_, &placeMask_, &source_, &debug_, &view_, &viewOut_, &traced_, &truth_})
        if (*t) glDeleteTextures(1, t), *t = 0;
    width_ = height_ = 0;
    historyValid_ = probeHistory_ = false;
}

void ScreenProbeGather::Shutdown() {
    Destroy();
    traceSplit_.reset(), traceSplitScreen_.reset(), reference_.reset(), mark_.reset(), spawn_.reset(), movingShare_.reset(), place_.reset(), generate_.reset(), trace_.reset(), traceScreen_.reset(), composite_.reset(), filter_.reset(), project_.reset(), integrate_.reset(), temporal_.reset(), shortAo_.reset(), surface_.reset(), cacheView_.reset(), gatherView_.reset();
    cache_.reset(), cascades_.reset(), world_.reset(), worldRays_.reset(), worldPixels_.reset(), worldNear_.reset(), worldOn_.reset(), worldKnown_ = false;
    ready_ = false;
}

void ScreenProbeGather::Resize(int width, int height) {
    const int tile = Tile();
    if (width == width_ && height == height_ && config_.Split == split_ && tile == tile_ && probePos_[0]) return;
    Destroy();
    width_ = width, height_ = height, split_ = config_.Split, tile_ = tile;
    probesX_ = (width + tile - 1) / tile, probesY_ = (height + tile - 1) / tile;
    if (split_) {  // (whole blocks of the last cascade; past the screen no probe stands)
        constexpr int whole = gi::SplitCascades::kTile;
        probesX_ = (probesX_ + whole - 1) / whole * whole, probesY_ = (probesY_ + whole - 1) / whole * whole;
    }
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
    for (uint32_t& t : near_) t = Make2D(GL_RGBA16F, width, height);
    for (uint32_t& s : spec_) s = Make2D(GL_RGBA16F, width, height);
    historyValid_ = false;
}

static uint32_t hitFrame = 0;
void ScreenProbeGather::BindHits(ComputeShader& s, const gi::VoxelLighting& voxels) {
    static const int exact = [] { const char* v = std::getenv("XH"); return v ? std::atoi(v) : 1; }();
    static const float fall = std::getenv("XE") ? static_cast<float>(std::atof(std::getenv("XE"))) : 1.0f;
    const auto dims = [&](int ago) { return std::pow(fall, static_cast<float>(std::max(static_cast<int>(hitFrame) - ago - 360, 0))); };
    static const float gives = std::getenv("XW") ? static_cast<float>(std::atof(std::getenv("XW"))) * 0.02f : 0.0f;
    s.SetFloat("uGives", gives);
    s.SetInt("uHitExact", exact), s.SetFloat("uHitPre", voxels.GlowScale() * dims(0)), s.SetFloat("uHitPreWas", voxels.GlowScale() * dims(1)), s.SetVec3("uHitSunDir", voxels.SunDir()), s.SetVec3("uHitSunLight", voxels.SunLight());
}

// The light from probes that stand in the world: rays from the surfaces in sight, through the screen as far as it
// shows and then the voxels, into the probes; and out of them each pixel's light.
bool ScreenProbeGather::GatherWorld(const Inputs& in, const gi::VoxelLighting& voxels) {
    if (!worldRays_) {
        const std::string common = CommonGlsl();
        const std::string march = std::string(gi::VoxelLighting::TraceGlsl()) + gi::VoxelLighting::NearGlsl() + gi::VoxelLighting::ShapesGlsl();
        World().Blocked(march + kWorldBlocked, [this](ComputeShader& shader) { worldVoxels_->Bind(shader, 6), worldVoxels_->BindNear(shader, 14), worldVoxels_->BindShapes(shader); });
        worldRays_ = Make(march + common + gi::WorldCascades::Glsl() + kWorldMeets + kWorldThen + kWorldShown + kWorldRays, "world rays");
        worldMirror_ = Make(march + common + gi::WorldCascades::Glsl() + kWorldMeets + kWorldShown + kWorldMirror, "world mirrors");
        worldStarts_ = Make(common + gi::WorldCascades::Glsl() + kWorldStarts, "world starts");
        worldOn_ = Make(march + common + gi::WorldCascades::Glsl() + kWorldMeets + kWorldThen + kWorldOn, "world rays on from there");
        worldPixels_ = Make(common + gi::WorldCascades::Glsl() + kWorldPixels, "world light");
        worldNear_ = Make(common + gi::WorldCascades::Glsl() + kWorldNear, "world: near a pixel");
    }
    if (!worldRays_ || !worldStarts_ || !worldPixels_ || !worldOn_ || !worldMirror_ || !worldNear_) return false;
    worldVoxels_ = &voxels, worldScale_ = in.HistoryScale;
    const glm::mat4 viewProj = in.Projection * in.View, inv = glm::inverse(viewProj);
    const glm::vec2 proj(in.Projection[2][2], in.Projection[3][2]);
    const glm::vec3 eye = glm::vec3(glm::inverse(in.View)[3]);
    const float     pixelScale = 2.0f / (std::max(in.Projection[1][1], 1e-6f) * static_cast<float>(height_));  // m a pixel, 1 m ahead
    const GLbitfield wrote = GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT;
    if (!historyValid_) world_->Reset();
    world_->Marks = Marks, world_->Count = config_.Stats;
    if (!world_->Begin({.Eye = eye, .PixelScale = pixelScale, .Width = width_, .Height = height_, .HistoryScale = in.HistoryScale, .Turning = voxels.Turning()})) return false;

    hitFrame = frame_;
    if (std::getenv("XE") && (in.Depth != 0) && frame_ % 4 == 0) std::printf("## dims %u\n", frame_), std::fflush(stdout);
    auto hits = [&](ComputeShader& s) { BindHits(s, voxels); };
    ComputeShader& starts = *worldStarts_;
    world_->Bind(starts, 5);
    glBindImageTexture(0, world_->Origins(0), 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F), glBindImageTexture(1, world_->Facing(0), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(2, world_->Then(0), 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16F);
    Bind2D(0, in.Depth), Bind2D(1, in.Normal);
    if (std::getenv("XR") && (std::atoi(std::getenv("XR")) & 2)) starts.SetInt("uWorldRepeats", 0);
    starts.SetInt("uDepth", 0), starts.SetInt("uNormal", 1), starts.SetMat4("uInvViewProj", inv), starts.SetMat4("uViewProj", viewProj), starts.SetVec2("uProj", proj);
    glUniform2i(glGetUniformLocation(starts.GetID(), "uScreen"), width_, height_);
    starts.Dispatch(static_cast<uint32_t>(world_->RayWidth(0) + 7) / 8, static_cast<uint32_t>(world_->RayHeight(0) + 7) / 8, 1);
    glMemoryBarrier(wrote);
    std::vector<gi::WorldCascades::Glow> glows;
    for (const auto& g : voxels.Glows(glm::vec3(glm::inverse(in.View)[3]), gi::WorldCascades::kMaxGlows)) glows.push_back({g.Box, g.Light});
    world_->SetGlows(glows);
    world_->Aim(0);
    ComputeShader& rays = *worldRays_;
    world_->Bind(rays, 5, true, 17), hits(rays);
    glBindImageTexture(8, world_->Then(0), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    voxels.Bind(rays, 6), voxels.BindNear(rays, 14), voxels.BindShapes(rays);
    glBindImageTexture(0, world_->Origins(0), 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA32F), glBindImageTexture(1, world_->Facing(0), 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA16F);
    glBindImageTexture(2, world_->Light(0), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F), glBindImageTexture(3, world_->Origins(1), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    glBindImageTexture(4, world_->Way(0), 0, GL_FALSE, 0, GL_READ_ONLY, GL_RG32UI);
    glBindImageTexture(5, world_->Facing(1), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(6, world_->Landed(), 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA32F), glBindImageTexture(7, world_->LandedFacing(), 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA16F);
    rays.SetInt("uOnward", config_.WorldBounce ? 1 : 0);
    if (std::getenv("XR") && (std::atoi(std::getenv("XR")) & 8)) rays.SetInt("uWorldRepeats", 0);
    Bind2D(0, in.Depth), Bind2D(1, in.Normal), Bind2D(2, in.Moved), Bind2D(3, in.History ? in.History : in.Normal), Bind2D(13, geo_[cur_]);  // (geo_: the last frame's still)
    rays.SetInt("uDepth", 0), rays.SetInt("uNormal", 1), rays.SetInt("uMoved", 2), rays.SetInt("uHistory", 3), rays.SetInt("uHistoryGeo", 13);
    glActiveTexture(GL_TEXTURE4), glBindTexture(GL_TEXTURE_CUBE_MAP, in.Sky), glActiveTexture(GL_TEXTURE0);
    rays.SetInt("uSky", 4), rays.SetInt("uHasSky", in.Sky ? 1 : 0), rays.SetFloat("uSkyLod", in.SkyLod), rays.SetFloat("uSkyScale", in.SkyScale);
    rays.SetFloat("uHistoryScale", in.HistoryScale), rays.SetFloat("uHistoryDepth", config_.HistoryDepth);
    rays.SetFloat("uFraction", config_.ScreenFraction), rays.SetFloat("uThickness", config_.Thickness), rays.SetFloat("uMaxDistance", config_.MaxDistance);
    rays.SetFloat("uPixelScale", pixelScale), rays.SetFloat("uFirst", world_->Config().First);
    rays.SetVec3("uEyeAt", eye), rays.SetFloat("uBack", 0.15f);
    rays.SetInt("uSteps", in.History && historyValid_ && config_.ScreenFraction > 0.0f ? std::max(1, config_.ScreenSteps) : 0);
    rays.SetInt("uStatsOn", config_.Stats ? 1 : 0);
    rays.SetMat4("uInvViewProj", inv), rays.SetMat4("uViewProj", viewProj), rays.SetMat4("uPrevViewProj", in.PrevViewProj), rays.SetVec2("uProj", proj);
    glUniform2i(glGetUniformLocation(rays.GetID(), "uScreen"), width_, height_);
    glUniform1ui(glGetUniformLocation(rays.GetID(), "uFrame"), frame_);
    rays.Dispatch(static_cast<uint32_t>(world_->RayWidth(0) + 7) / 8, static_cast<uint32_t>(world_->RayHeight(0) + 7) / 8, 1);
    glMemoryBarrier(wrote);
    if (Marks) Marks->Mark("world: rays");
    if (config_.WorldBounce) {
        world_->Aim(1);
        ComputeShader& on = *worldOn_;
        world_->Bind(on, 5, true, 17), hits(on);
        glBindImageTexture(8, world_->Then(1), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        voxels.Bind(on, 6), voxels.BindNear(on, 14), voxels.BindShapes(on);
        glBindImageTexture(0, world_->Origins(1), 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA32F), glBindImageTexture(1, world_->Facing(1), 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA16F);
        glBindImageTexture(2, world_->Light(1), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F), glBindImageTexture(4, world_->Way(1), 0, GL_FALSE, 0, GL_READ_ONLY, GL_RG32UI);
        glBindImageTexture(6, world_->Landed(), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F), glBindImageTexture(7, world_->LandedFacing(), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        glActiveTexture(GL_TEXTURE4), glBindTexture(GL_TEXTURE_CUBE_MAP, in.Sky), glActiveTexture(GL_TEXTURE0);
        if (std::getenv("XR") && (std::atoi(std::getenv("XR")) & 16)) on.SetInt("uWorldRepeats", 0);
        on.SetInt("uSky", 4), on.SetInt("uHasSky", in.Sky ? 1 : 0), on.SetFloat("uSkyLod", in.SkyLod), on.SetFloat("uSkyScale", in.SkyScale);
        on.SetFloat("uMaxDistance", config_.MaxDistance), on.SetFloat("uFirst", world_->Config().First);
        glUniform1ui(glGetUniformLocation(on.GetID(), "uFrame"), frame_);
        on.Dispatch(static_cast<uint32_t>(world_->RayWidth(1) + 7) / 8, static_cast<uint32_t>(world_->RayHeight(1) + 7) / 8, 1);
        glMemoryBarrier(wrote);
        if (Marks) Marks->Mark("world: rays on from there");
    }
    world_->Finish(), worldKnown_ = true;

    const int wide = std::getenv("XN") ? std::atoi(std::getenv("XN")) : 3;
    ComputeShader& beside = *worldNear_;
    world_->Bind(beside, 5);
    const int was = nearCur_;
    nearCur_ ^= 1;
    glBindImageTexture(0, near_[nearCur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    Bind2D(0, in.Depth), Bind2D(1, in.Normal), Bind2D(2, in.Moved), Bind2D(3, world_->Near()), Bind2D(4, near_[was]), Bind2D(6, geo_[cur_]);
    beside.SetInt("uDepth", 0), beside.SetInt("uNormal", 1), beside.SetInt("uMoved", 2), beside.SetInt("uSaid", 3), beside.SetInt("uHad", 4), beside.SetInt("uHadGeo", 6);
    beside.SetMat4("uInvViewProj", inv), beside.SetMat4("uPrevViewProj", in.PrevViewProj);
    beside.SetInt("uHas", historyValid_ ? 1 : 0), beside.SetFloat("uFrames", std::getenv("XM") ? static_cast<float>(std::atof(std::getenv("XM"))) : 32.0f);
    glUniform2i(glGetUniformLocation(beside.GetID(), "uScreen"), width_, height_);
    beside.Dispatch(static_cast<uint32_t>(width_ + 7) / 8, static_cast<uint32_t>(height_ + 7) / 8, 1);
    glMemoryBarrier(wrote);
    if (Marks) Marks->Mark("world: near the pixels");
    const ComputeShader& pixels = *worldPixels_;
    world_->Bind(pixels, 5);
    Bind2D(2, near_[nearCur_]);
    pixels.SetInt("uNear", 2), pixels.SetInt("uNearWide", wide), pixels.SetVec2("uProj", proj);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, statsBuffer_);
    glBindImageTexture(0, now_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F), glBindImageTexture(1, specNow_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    Bind2D(0, in.Depth), Bind2D(1, in.Normal);
    pixels.SetInt("uDepth", 0), pixels.SetInt("uNormal", 1), pixels.SetMat4("uInvViewProj", inv), pixels.SetVec3("uEye", eye);
    glUniform2i(glGetUniformLocation(pixels.GetID(), "uScreen"), width_, height_);
    pixels.Dispatch(static_cast<uint32_t>(width_ + 7) / 8, static_cast<uint32_t>(height_ + 7) / 8, 1);
    glMemoryBarrier(wrote);
    if (Marks) Marks->Mark("world: light on the pixels");
    if (config_.WorldMirror) {
        ComputeShader& mirror = *worldMirror_;
        world_->Bind(mirror, 5), hits(mirror);
        voxels.Bind(mirror, 6), voxels.BindNear(mirror, 14), voxels.BindShapes(mirror);
        glBindImageTexture(1, specNow_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16F);
        Bind2D(0, in.Depth), Bind2D(1, in.Normal), Bind2D(2, in.Moved), Bind2D(3, in.History ? in.History : in.Normal), Bind2D(13, geo_[cur_]);
        mirror.SetInt("uDepth", 0), mirror.SetInt("uNormal", 1), mirror.SetInt("uMoved", 2), mirror.SetInt("uHistory", 3), mirror.SetInt("uHistoryGeo", 13);
        glActiveTexture(GL_TEXTURE4), glBindTexture(GL_TEXTURE_CUBE_MAP, in.Sky), glActiveTexture(GL_TEXTURE0);
        mirror.SetInt("uSky", 4), mirror.SetInt("uHasSky", in.Sky ? 1 : 0), mirror.SetFloat("uSkyMips", in.SkyMips), mirror.SetFloat("uSkyScale", in.SkyScale);
        mirror.SetFloat("uHistoryScale", in.HistoryScale), mirror.SetFloat("uHistoryDepth", in.History && historyValid_ ? config_.HistoryDepth : 0.0f);
        mirror.SetFloat("uMaxDistance", config_.MaxDistance), mirror.SetFloat("uPixelScale", pixelScale), mirror.SetFloat("uFirst", world_->Config().First);
        mirror.SetVec3("uEyeAt", eye), mirror.SetVec2("uProj", proj);
        mirror.SetMat4("uInvViewProj", inv), mirror.SetMat4("uViewProj", viewProj), mirror.SetMat4("uPrevViewProj", in.PrevViewProj);
        glUniform2i(glGetUniformLocation(mirror.GetID(), "uScreen"), width_, height_);
        glUniform1ui(glGetUniformLocation(mirror.GetID(), "uFrame"), frame_);
        mirror.Dispatch(static_cast<uint32_t>(width_ + 7) / 8, static_cast<uint32_t>(height_ + 7) / 8, 1);
        glMemoryBarrier(wrote);
        if (Marks) Marks->Mark("world: mirrors");
    }
    probeHistory_ = false;
    return true;
}

// The light from probes on the screen.
void ScreenProbeGather::GatherProbes(const Inputs& in, const gi::VoxelLighting* voxels, uint32_t jitterFrame) {
    const int        width = width_, height = height_, tile = Tile();
    const bool       split = config_.Split;
    const glm::mat4  viewProj = in.Projection * in.View, inv = glm::inverse(viewProj);
    const glm::vec2  proj(in.Projection[2][2], in.Projection[3][2]);
    const glm::ivec2 screen(width, height);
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

    if (!split) {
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
    }

    const bool     through = config_.Voxels && voxels && voxels->Ready();
    ComputeShader& trace   = split ? (through ? *traceSplit_ : *traceSplitScreen_) : (through ? *trace_ : *traceScreen_);
    const bool     cacheOn = through && !split && config_.RadianceCache;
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
        cache_->Update(probePos, probeNormal_, probesX_, totalY_, eye, *voxels, in.Sky, in.SkyLod, in.SkyScale);
        cache_->Config().TraceBudget = budget;
        if (Marks) Marks->Mark("probes: radiance cache");
    }
    const float pixelScale = 2.0f / (std::max(in.Projection[1][1], 1e-6f) * static_cast<float>(height));  // m a pixel, 1 m ahead
    gi::SplitCascades::Frame cascades;
    if (split) {
        const auto turned = [](uint32_t i) {  // (tileJitter's, in the shaders)
            uint32_t r = 0;
            for (int b = 0; b < 16; ++b) r |= ((i >> b) & 1u) << (15 - b);
            return static_cast<float>(r) / 65536.0f;
        };
        const uint32_t i     = jitterFrame % 8u;
        cascades.ProbePos    = probePos, cascades.ProbeNormal = probeNormal_, cascades.ProbeScreen = probeScreen_;
        cascades.Rays        = rays_[0], cascades.Moving = moving_;
        cascades.Across      = probesX_, cascades.Down = probesY_, cascades.Rows = config_.AdaptiveProbes ? totalY_ : probesY_;
        cascades.Tile        = tile, cascades.Spacing = static_cast<float>(tile) * pixelScale, cascades.Turn = jitterFrame;
        cascades.Jitter      = glm::ivec2(static_cast<int>(static_cast<float>(i) / 8.0f * static_cast<float>(tile)), static_cast<int>(turned(i) * static_cast<float>(tile)));
        cascades.Source      = source_, cascades.Moved = in.Moved, cascades.Screen = screen, cascades.PrevViewProj = in.PrevViewProj;
        cascades.HistoryScale = in.HistoryScale, cascades.HistoryValid = historyValid_;
        cascades.FastFraction = config_.FastFraction, cascades.MaxFast = config_.FastUpdate ? config_.MaxFast : 0.0f, cascades.CutSwitched = config_.FastUpdate && config_.CutSwitched;
        cascades.Voxels  = through ? voxels : nullptr;
        cascades_->Marks = Marks;
        cascades_->Choose(cascades);
    }
    vkgl::BeginOverlap();
    if (in.Beside) in.Beside();
    trace.Bind();
    if (through) {
        voxels->Bind(trace, 6);
        voxels->BindNear(trace, 14);
        trace.SetInt("uNear", config_.NearPlanes ? 1 : 0);
        static const float clumpAsked = [] { const char* v = std::getenv("SE_GI_CLUMP"); return v && v[0] ? static_cast<float>(std::atof(v)) : -1.0f; }();
        trace.SetFloat("uVoxClump", clumpAsked >= 0.0f ? clumpAsked : config_.ClumpFrom);
        if (!split) trace.SetInt("uRcOn", cacheOn ? 1 : 0);
        if (cache_ && !split) cache_->Bind(trace, 8);
    }
    if (split) cascades_->Bind(trace, cascades);
    glBindImageTexture(0, rays_[0], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(1, moving_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R8);
    glBindImageTexture(2, source_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R8);
    if (split && through) glBindImageTexture(3, cascades_->ReadTexture(), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RG32UI);
    trace.SetInt("uFollow", split && through && cascades_->Config().Follow ? 1 : 0);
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
    Bind2D(0, probePos), Bind2D(1, probeNormal_), Bind2D(2, in.Depth), Bind2D(3, in.History ? in.History : in.Normal);
    if (!split) Bind2D(5, rayInfo_), trace.SetInt("uRayInfo", 5);
    trace.SetInt("uProbePos", 0), trace.SetInt("uProbeNormal", 1), trace.SetInt("uDepth", 2), trace.SetInt("uHistory", 3);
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
    trace.SetFloat("uPixelScale", pixelScale);
    // Before the first valid gather the previous HDR frame may contain baked light.
    trace.SetInt("uSteps", in.History && historyValid_ && config_.ScreenFraction > 0.0f ? std::max(1, config_.ScreenSteps) : 0);
    trace.SetMat4("uViewProj", viewProj);
    trace.SetMat4("uPrevViewProj", in.PrevViewProj);
    trace.SetVec2("uProj", proj);
    glUniform2i(glGetUniformLocation(trace.GetID(), "uScreen"), width, height);
    glUniform1ui(glGetUniformLocation(trace.GetID(), "uFrame"), jitterFrame);
    if (split) cascades_->DispatchRays();
    else trace.Dispatch(probesX_, totalY_, 1);
    vkgl::EndOverlap();
    if (Marks) Marks->Mark("probes: trace");
    glMemoryBarrier(wrote);

    const bool keep = config_.KeepTraced || config_.DebugView == 13 || config_.DebugView == 16 || config_.DebugView == kViewGrid;
    const auto keepTraced = [&](uint32_t rays) {
        if (!keep) return;
        if (!traced_) traced_ = Make2D(GL_RGBA16F, probesX_ * 8, totalY_ * 8);
        glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
        glCopyImageSubData(rays, GL_TEXTURE_2D, 0, 0, 0, 0, traced_, GL_TEXTURE_2D, 0, 0, 0, 0, probesX_ * 8, totalY_ * 8, 1);
    };
    if (split) {
        keepTraced(rays_[0]);
        cascades_->Execute(cascades, rays_[1], sh_);
        finalRays_ = 1, probeHistory_ = false;
    } else {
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
        keepTraced(rays_[a]);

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
    }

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
}

bool ScreenProbeGather::Execute(int width, int height, const Inputs& in, const gi::VoxelLighting* voxels) {
    if (width <= 0 || height <= 0 || !in.Depth || !in.Normal || !in.Moved) return false;
    if (!ready_ && !Init()) return false;
    Resize(width, height);
    skyWas_ = in.Sky, skyLodWas_ = in.SkyLod, skyScaleWas_ = in.SkyScale;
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
    const int       tile     = Tile();
    const glm::mat4 viewProj = in.Projection * in.View, inv = glm::inverse(viewProj);
    const glm::vec2 proj(in.Projection[2][2], in.Projection[3][2]);
    const GLbitfield wrote = GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT;

    const bool world = config_.World && config_.Voxels && voxels && voxels->Ready();
    if (!(world && GatherWorld(in, *voxels))) GatherProbes(in, voxels, jitterFrame);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, statsBuffer_);

    shortAo_->Bind();
    glBindImageTexture(0, aoNow_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R16F);
    Bind2D(0, in.Depth), Bind2D(1, in.Normal);
    shortAo_->SetInt("uDepth", 0), shortAo_->SetInt("uNormal", 1);
    shortAo_->SetMat4("uView", in.View);
    shortAo_->SetMat4("uInvProj", glm::inverse(in.Projection));
    shortAo_->SetFloat("uReach", 2.0f * static_cast<float>(std::max(4, config_.TileSize)));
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
    // (SE_GI_ROUND=0: what comes into view begins from its own one frame's light, as before, for checks.)
    static const float roundAsked = [] { const char* v = std::getenv("SE_GI_ROUND"); return v && v[0] ? static_cast<float>(std::atof(v)) : -1.0f; }();
    temporal_->SetFloat("uRound", roundAsked >= 0.0f ? roundAsked : config_.RoundFrames);
    // (SE_GI_ROUND_REACH=0: from 72 px round alone, and at the picture's edge from the half that is in it, for checks.)
    static const float reachAsked = [] { const char* v = std::getenv("SE_GI_ROUND_REACH"); return v && v[0] ? static_cast<float>(std::atof(v)) : -1.0f; }();
    temporal_->SetFloat("uRoundReach", reachAsked >= 0.0f ? reachAsked : config_.RoundReach);
    temporal_->SetFloat("uYoung", 0.6f * static_cast<float>(std::max(1, config_.MaxFrames)));
    temporal_->SetVec2("uProj", proj);
    temporal_->SetFloat("uHistoryScale", in.HistoryScale);
    temporal_->SetInt("uMaxFrames", std::max(1, config_.MaxFrames));
    temporal_->SetInt("uHistoryValid", historyValid_ ? 1 : 0);
    // (SE_GI_ALONE=0: a leaf come into view looks for its surface's light round about, as before, for checks.)
    static const bool alone = [] { const char* v = std::getenv("SE_GI_ALONE"); return !(v && v[0] == '0'); }();
    temporal_->SetInt("uAlone", alone ? 1 : 0);
    temporal_->SetInt("uStatsOn", config_.Stats ? 1 : 0);
    temporal_->SetFloat("uHistoryDistance", config_.HistoryDistance);
    temporal_->SetFloat("uFastFraction", config_.FastFraction);
    temporal_->SetFloat("uMaxFast", config_.FastUpdate ? config_.MaxFast : 0.0f);
    temporal_->SetInt("uCutSwitched", config_.FastUpdate && config_.CutSwitched ? 1 : 0);
    const uint32_t turn = config_.Split && !world ? cascades_->TurnTexture() : 0;
    temporal_->SetInt("uStill", world ? 1 : 0);
    if (voxels) voxels->BindChanged(*temporal_, true);
    else temporal_->SetInt("uChangedCount", 0);
    temporal_->SetInt("uTurnOn", turn ? 1 : 0);
    temporal_->SetFloat("uTurnTile", 2.0f * static_cast<float>(tile));
    Bind2D(10, turn ? turn : in.Depth), Bind2D(11, turn ? cascades_->LastPlaces() : in.Depth);
    temporal_->SetInt("uTurn", 10), temporal_->SetInt("uTurnPlace", 11);
    temporal_->SetVec3("uEye", glm::vec3(glm::inverse(in.View)[3]));
    glUniform1ui(glGetUniformLocation(temporal_->GetID(), "uFrame"), frame_);
    glUniform2i(glGetUniformLocation(temporal_->GetID(), "uScreen"), width, height);
    temporal_->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    if (Marks) Marks->Mark("probes: temporal");
    glMemoryBarrier(wrote | GL_BUFFER_UPDATE_BARRIER_BIT);
    if (config_.Reference && reference_ && voxels && voxels->Ready()) DrawReference(in, *voxels);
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

void ScreenProbeGather::GiveVoxels(gi::VoxelLighting& voxels) {
    if (!config_.World || !config_.WorldBounce) { voxels.SetArriving("", nullptr); return; }
    if (!worldKnown_) return;  // (nothing gathered yet)
    voxels.SetArriving(gi::WorldCascades::Glsl() + kWorldArriving, [this](ComputeShader& shader) { world_->Bind(shader, 5, !std::getenv("XV")); });
}

gi::WorldCascades& ScreenProbeGather::World() {
    if (!world_) {
        world_ = std::make_unique<gi::WorldCascades>();
        world_->Config().Second = 2;  // (it lights voxels of a quarter of a metre: cells as fine as the rays' own left a part of them without)
    }
    return *world_;
}

gi::SplitCascades& ScreenProbeGather::Cascades() {
    if (!cascades_) cascades_ = std::make_unique<gi::SplitCascades>();
    return *cascades_;
}

void ScreenProbeGather::DrawReference(const Inputs& in, const gi::VoxelLighting& voxels) {
    if (!truth_) truth_ = Make2D(GL_RGBA32F, width_, height_), truthView_ = glm::mat4(0.0f);
    if (config_.World && worldKnown_) {  // (by the grid's own rays: what its probes should add up to)
        if (!referenceWorld_) {
            const std::string common = CommonGlsl();
            referenceWorld_ = Make("#define SE_WORLD\n" + std::string(gi::VoxelLighting::TraceGlsl()) + gi::VoxelLighting::NearGlsl() + gi::VoxelLighting::ShapesGlsl() + common + gi::WorldCascades::Glsl() + kWorldMeets + kReference, "reference by the grid's rays");
        }
        reference_ = referenceWorld_;
        if (!reference_) return;
        world_->Bind(*reference_, 5), BindHits(*reference_, voxels), voxels.BindShapes(*reference_);
        reference_->SetFloat("uFirst", world_->Config().First);
    }
    reference_->Bind();
    reference_->SetFloat("uMost", config_.World ? 4096.0f : 240.0f);
    voxels.Bind(*reference_, 6);
    voxels.BindNear(*reference_, 14);
    glBindImageTexture(0, truth_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F);
    glBindImageTexture(1, history_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    Bind2D(0, in.Depth), Bind2D(1, in.Normal);
    reference_->SetInt("uDepth", 0), reference_->SetInt("uNormal", 1);
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_CUBE_MAP, in.Sky);
    reference_->SetInt("uSky", 4), reference_->SetInt("uHasSky", in.Sky ? 1 : 0);
    reference_->SetFloat("uSkyLod", in.SkyLod), reference_->SetFloat("uSkyScale", in.SkyScale);
    reference_->SetFloat("uMaxDistance", config_.MaxDistance);
    reference_->SetFloat("uPixelScale", 2.0f / (std::max(in.Projection[1][1], 1e-6f) * static_cast<float>(height_)));
    reference_->SetMat4("uInvViewProj", glm::inverse(in.Projection * in.View));
    reference_->SetVec2("uProj", glm::vec2(in.Projection[2][2], in.Projection[3][2]));
    reference_->SetInt("uFresh", truthView_ == in.View ? 0 : 1);
    truthView_ = in.View;
    glUniform1ui(glGetUniformLocation(reference_->GetID(), "uFrame"), frame_);
    glUniform2i(glGetUniformLocation(reference_->GetID(), "uScreen"), width_, height_);
    reference_->Dispatch((width_ + 7) / 8, (height_ + 7) / 8, 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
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
    if (gi::StageViews::Has(view)) {
        const gi::StageViews::Inputs stage{in.Depth, in.Normal, picture, viewOut_, glm::inverse(in.Projection * in.View), width_, height_};
        return stages_.Draw(view, stage, CommonGlsl(), voxels, config_.Split ? cascades_.get() : nullptr) ? viewOut_ : 0;
    }
    if (gi::ReferenceViews::Has(view)) {
        gi::ReferenceViews::Inputs reference;
        reference.Depth = in.Depth, reference.Normal = in.Normal, reference.Out = viewOut_, reference.Width = width_, reference.Height = height_;
        reference.Sky = skyWas_, reference.SkyLod = skyLodWas_, reference.SkyScale = skyScaleWas_;
        reference.MaxDistance = config_.MaxDistance, reference.MaxRay = config_.MaxRayIntensity;
        reference.PixelScale  = 2.0f / (std::max(in.Projection[1][1], 1e-6f) * static_cast<float>(height_));
        reference.InvViewProj = glm::inverse(in.Projection * in.View);
        return references_.Draw(view, reference, CommonGlsl(), voxels, config_.Split ? cascades_.get() : nullptr) ? viewOut_ : 0;
    }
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
    gatherView_->SetInt("uTile", Tile());
    gatherView_->SetVec2("uProj", glm::vec2(in.Projection[2][2], in.Projection[3][2]));
    glUniform2i(glGetUniformLocation(gatherView_->GetID(), "uScreen"), width_, height_);
    glUniform2i(glGetUniformLocation(gatherView_->GetID(), "uProbes"), probesX_, probesY_);
    gatherView_->Dispatch((width_ + 7) / 8, (height_ + 7) / 8, 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT);
    glActiveTexture(GL_TEXTURE0);
    return viewOut_;
}

}  // namespace se
