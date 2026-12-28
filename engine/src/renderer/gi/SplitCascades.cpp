#include "engine/renderer/gi/SplitCascades.h"

#include <glad/glad.h>

#include <algorithm>

#include "engine/Log.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/GpuMarks.h"
#include "engine/renderer/gi/VoxelLighting.h"

namespace se::gi {

namespace {

// A ray's direction is one of the last cascade's 64 x 64: its probe's own 8 x 8 cell and, in that, one of
// 8 x 8 by where the probe stands in its tile of 8 x 8 probes, its bits turned round: the lowest bit of
// the place picks the half of the cell, so that each two probes side by side have both, each four all
// quarters. Which goes first changes with the tile, the cell and the frame (the same for all in a tile, or
// they would not cover them): over 4 frames a probe's own ray has been in each quarter of its cell, over
// 16 in each sixteenth.
const char* kRaysGlsl = R"(
uniform int   uSplitEvery, uSplitFar, uSplitDown;
uniform float uSplitFirst, uSplitSpacing, uSplitPlane, uSplitNear;
ivec2 splitTurned(ivec2 v) { return ((v & 1) << 2) | (v & 2) | ((v >> 2) & 1); }
ivec2 splitKey(ivec2 tile, ivec2 cell) {
    uint  h = pcg(uint(cell.y * 8 + cell.x) + pcg(uint(tile.x) + pcg(uint(tile.y))));
    uint  f = uFrame / uint(uSplitEvery) + (h >> 8u);
    ivec2 s = ivec2(int((f & 1u) << 2u | ((f >> 2u) & 1u) << 1u | ((f >> 4u) & 1u)), int(((f >> 1u) & 1u) << 2u | ((f >> 3u) & 1u) << 1u | ((f >> 5u) & 1u)));
    return s ^ ivec2(int(h & 7u), int((h >> 3u) & 7u));
}
ivec2 splitFine(ivec2 probe, ivec2 cell) { return cell * 8 + (splitTurned(probe & 7) ^ splitKey(probe >> 3, cell)); }
// The probe of block b of cascade c whose ray went along the cascade's direction w (in its cell w >> c).
ivec2 splitProbe(ivec2 b, int c, ivec2 w) {
    ivec2 low = (w & ((1 << c) - 1)) ^ (splitKey(b >> (3 - c), w >> c) >> (3 - c));
    return (b << c) + splitTurned(low << (3 - c));
}
bool splitRests(ivec2 probe, ivec2 cell) {
    if (uSplitEvery < 2) return false;
    int v = probe.x ^ probe.y;  // (each bit counts: the four rays joined at a time are 1, 2 or 4 probes apart)
    return ((v ^ (v >> 1) ^ (v >> 2) ^ cell.x ^ cell.y ^ int(uFrame)) & 1) == 1;
}
// Every other ray stops where the last cascade begins (uSplitFar 2): that cascade is as wide as a tile and has a
// thousand rays there a frame, and they are the longest. Of the four it joins at a time one goes on each frame.
const float kSplitStopped = 65000.0;  // in place of a distance: it met nothing up to there
bool splitStops(ivec2 probe, ivec2 cell) {
    return uSplitFar > 1 && probe.y < uSplitDown && ((probe.x >> 2 ^ cell.x ^ cell.y >> 1 ^ int(uFrame) / uSplitEvery) & 1) == 1;
}
bool splitStopped(float dist) { return dist > 62000.0; }
vec3  splitDir(ivec2 probe, ivec2 cell) { return octDir((vec2(splitFine(probe, cell)) + rayJitter(probe)) / 64.0); }
float splitEnds(int c, float ahead) { return uSplitFirst * uSplitSpacing * ahead * float(1 << (2 * c)); }
int   splitCascade(float t, float ahead) {
    for (int c = 0; c < 3; ++c) if (t <= splitEnds(c, ahead)) return c;
    return 3;
}
)";

const char* kSharedGlsl = R"(
uniform sampler2D  uProbePos, uProbeNormal, uRaysIn;
uniform usampler2D uStands;
uniform ivec2      uGrid;
// How much of what is seen from b counts at a (n: the surface's normal there), for light from `reach` on:
// b on a's plane, or near a beside that reach whatever surface it is on (seen from the two, what is that far
// away is nearly in the same direction).
float splitSame(vec3 a, vec3 n, vec3 b, float reach) {
    vec3  d = b - a;
    float x = min(abs(dot(d, n)) / max(uSplitPlane * reach, 1e-4), length(d) / max(uSplitNear * reach, 1e-4));
    float w = max(1.0 - x * x, 0.0);
    return w * w;
}
// Where a cascade's blocks are in the texture of what they stand for: 1, then 2 and 3 under it.
ivec2 standAt(int c, ivec2 b) { return ivec2(b.x, b.y + (c == 1 ? 0 : (c == 2 ? uGrid.y / 2 : uGrid.y / 2 + uGrid.y / 4))); }
const uint kNone = 0xFFFFFFFFu;
)";

// The probe each block stands for: of up to eight of its probes, the one whose plane the most of the others lie on.
const char* kStand = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(r32ui, binding = 0) uniform writeonly uimage2D uOut;
uniform int uCascade;
void main() {
    int   c = uCascade, side = 1 << c;
    ivec2 b = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(b << c, uGrid))) return;
    int   all1 = side * side;
    float best = 0.0;
    uint  pick = kNone;
    for (int i = 0; i < min(all1, 8); ++i) {
        ivec2 o = c == 1 ? ivec2(i & 1, i >> 1) : (c == 2 ? ivec2(i & 3, ((i * 3 + 1) & 3) ^ ((i >> 2) << 1)) : ivec2(i, (i * 3 + 1) & 7));
        ivec2 q = (b << c) + o;
        vec4  p = texelFetch(uProbePos, q, 0);
        if (p.w <= 0.0) continue;
        vec3  n     = texelFetch(uProbeNormal, q, 0).xyz;
        float reach = splitEnds(c - 1, p.w), sum = 0.0;
        for (int j = 0; j < all1; j += c == 3 ? 3 : 1) {
            vec4 other = texelFetch(uProbePos, (b << c) + ivec2(j & (side - 1), j >> c), 0);
            if (other.w > 0.0) sum += splitSame(p.xyz, n, other.xyz, reach);
        }
        if (sum > best) best = sum, pick = uint(q.x) | (uint(q.y) << 16u);
    }
    imageStore(uOut, standAt(c, b), uvec4(pick));
}
)";

// A cascade's directions, four at a time: what each of the four rays met within the cascade or, where it went on, the
// next cascade's light that way. Alpha: how many of the four count (0: none).
const char* kJoin = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
uniform sampler2D uNext;  // the next cascade's fours
uniform int       uCascade, uRestShare;
ivec2 parent[4];
float share[4];
// The next cascade's light along its direction w, from the blocks round this one. Alpha 0: none on this surface.
vec4 nextLight(ivec2 w) {
    vec3  far = vec3(0.0);
    float ws  = 0.0;
    for (int i = 0; i < 4; ++i) {
        if (share[i] <= 0.0) continue;
        vec4  l = texelFetch(uNext, parent[i] + w, 0);
        float k = share[i] * l.a;
        far += l.rgb * k, ws += k;
    }
    return ws > 1e-3 ? vec4(far / ws, 1.0) : vec4(0.0);
}
void main() {
    int   c = uCascade, across = 4 << c;
    ivec2 at = ivec2(gl_GlobalInvocationID.xy), b = at / across, g = at - b * across;
    if (any(greaterThanEqual(at, uGrid * 4))) return;
    uint stand = texelFetch(uStands, standAt(c, b), 0).r;
    if (stand == kNone) { imageStore(uOut, at, vec4(0.0)); return; }
    ivec2 sq  = ivec2(int(stand & 0xFFFFu), int(stand >> 16u));
    vec4  me  = texelFetch(uProbePos, sq, 0);
    vec3  n   = texelFetch(uProbeNormal, sq, 0).xyz;
    float begins = splitEnds(c - 1, me.w), ends = c < 3 ? splitEnds(c, me.w) : 1e30;
    if (c < 3) {
        ivec2 most = (uGrid >> (c + 1)) - 1, base = (b - 1) >> 1;
        vec2  f    = vec2(b) * 0.5 - 0.25 - vec2(base);
        for (int i = 0; i < 4; ++i) {
            ivec2 o = ivec2(i & 1, i >> 1), q = clamp(base + o, ivec2(0), most);
            uint  s = texelFetch(uStands, standAt(c + 1, q), 0).r;
            parent[i] = q * across * 2;
            share[i]  = s == kNone ? 0.0
                                   : (o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y) *
                                         splitSame(me.xyz, n, texelFetch(uProbePos, ivec2(int(s & 0xFFFFu), int(s >> 16u)), 0).xyz, ends);
        }
    }
    vec3  sum = vec3(0.0), close = vec3(0.0);
    float some = 0.0, nears = 0.0, past = 0.0;
    vec4  open = vec4(0.0);     // the next cascade's light over all four, and how many have some
    vec3  told = vec3(0.0);     // ... and over those whose rays went
    bool  rests = c < 3 && uRestShare == 1 && uSplitEvery > 1;
    for (int j = 0; j < 4; ++j) {
        ivec2 w = 2 * g + ivec2(j & 1, j >> 1), q = splitProbe(b, c, w);
        vec4  next = rests ? nextLight(w) : vec4(0.0);
        open += next;
        vec4  r = texelFetch(uRaysIn, q * 8 + (w >> c), 0);
        if (r.a <= 0.0) continue;
        float same = q == sq ? 1.0 : splitSame(me.xyz, n, texelFetch(uProbePos, q, 0).xyz, begins);
        if (same < 0.05 || (c == 3 && splitStopped(r.a))) continue;
        // (what the cascade before this one has met by itself)
        if (c > 1 && r.a <= begins) { close += r.rgb, nears += 1.0; continue; }
        vec3 light = r.rgb;
        if (r.a > ends) {
            if (!rests && c < 3) next = nextLight(w);
            // (With no block of the next cascade on this surface, as in a corner, the rays answer for what is
            // far: those that went on for the ones that stopped too, or what is near would count double.)
            if (next.a > 0.0) light = next.rgb, past += same;
            else if (splitStopped(r.a)) continue;
            else if (r.a > splitEnds(2, texelFetch(uProbePos, q, 0).w)) same *= float(uSplitFar);
        }
        sum += light * same, some += same, told += next.rgb * same;
    }
    // Half of the four rest, others in each block: what is bright in one of them alone was all or nothing of a block's
    // light. The next cascade knows it for those too: it takes the place of the half's own mean of it, by the share
    // of the rays that went on.
    if (open.a > 3.5 && some > 0.0) sum += (open.rgb * 0.25 - told / some) * past;
    imageStore(uOut, at, some > 0.0 ? vec4(sum / some, some) : vec4(close / max(nears, 1.0), nears > 0.0 ? 0.004 : 0.0));
}
)";

// The rays of this frame, one after another in a list for the trace to take 64 at a time: a probe's directions into its
// surface have none, and half of the rest wait (splitRests), so that traced a probe at a time three lanes in four
// stood idle until the longest ray was done.
const char* kChoose = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uRays;
layout(r8, binding = 1) uniform writeonly image2D uMovingOut;
layout(r8, binding = 2) uniform writeonly image2D uSourceOut;
layout(rg32ui, binding = 3) uniform writeonly uimage2D uReadOut;
layout(std430, binding = 5) buffer SplitRays { uvec4 args, count; uint list[]; };
shared uint sCount, sFirst;
void main() {
    ivec2 probe = ivec2(gl_WorkGroupID.xy), cell = ivec2(gl_LocalInvocationID.xy), at = probe * 8 + cell;
    vec4  me    = texelFetch(uProbePos, probe, 0);
    if (gl_LocalInvocationIndex == 0u) sCount = 0u, sFirst = 0u;
    memoryBarrierShared();
    barrier();
    bool goes = me.w > 0.0 && !splitRests(probe, cell) && dot(splitDir(probe, cell), texelFetch(uProbeNormal, probe, 0).xyz) > 0.0;
    uint mine = goes ? atomicAdd(sCount, 1u) : 0u;
    memoryBarrierShared();
    barrier();
    if (gl_LocalInvocationIndex == 0u && sCount > 0u) {
        sFirst = atomicAdd(count.x, sCount);
        atomicMax(args.x, (sFirst + sCount + 63u) / 64u);
    }
    memoryBarrierShared();
    barrier();
    if (goes) {
        if (sFirst + mine < uint(list.length())) list[sFirst + mine] = uint(probe.x) | uint(probe.y) << 10u | uint(cell.y * 8 + cell.x) << 20u;
        return;
    }
    imageStore(uRays, at, vec4(0.0));
    imageStore(uMovingOut, at, vec4(0.0));
    imageStore(uSourceOut, at, vec4(0.0));
    imageStore(uReadOut, at, uvec4(0u));
}
)";

// How much the light changed since the last frame, where a door or a lamp moves: the voxels the last frame's rays
// read are read again, and what they hold now over what they held then is by how much the history is off. The
// rays are the same in both, and so is their noise: it leaves the share, where throwing the history away put all of
// it back in the picture for as long as anything moved. First what each block of the last frame got, by how squarely
// it came, now and then.
const char* kReread = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uOutNow;
layout(rgba16f, binding = 1) uniform writeonly image2D uOutThen;
uniform usampler2D uRead;
uniform int   uVoxNew;  // bit k: level k's voxels are of other places than last frame
uniform float uHistoryScale;
shared vec3 sNow[64], sThen[64];
void main() {
    ivec2 b = ivec2(gl_WorkGroupID.xy), cell = ivec2(gl_LocalInvocationID.xy);
    uint  index = gl_LocalInvocationIndex;
    vec3  now = vec3(0.0), then = vec3(0.0);
    for (int i = 0; i < 4; ++i) {
        uvec2 r = texelFetch(uRead, (b * 2 + ivec2(i & 1, i >> 1)) * 8 + cell, 0).rg;
        if (r.x == 0u) continue;
        vec3 had = voxUnpack(r.y), has = had;
        int  side = int(r.x >> 21u & 7u), k = int(r.x >> 24u & 3u);
        if (side < 6 && (uVoxNew >> k & 1) == 0) {
            ivec3 c   = ivec3(int(r.x & 127u), int(r.x >> 7u & 127u), int(r.x >> 14u & 127u));
            uint  raw = texelFetch(uVoxLight, voxSideTexel(k, c, side), 0).r;
            // (as it was: not lit again since, and still of the last exposure)
            if (raw != r.y) has = voxUnpack(raw) / uHistoryScale;
        }
        float square = float(r.x >> 27u) / 31.0;
        now += has * square, then += had * square;
    }
    sNow[index] = now, sThen[index] = then;
    memoryBarrierShared();
    barrier();
    if (index != 0u) return;
    now = then = vec3(0.0);
    for (int j = 0; j < 64; ++j) now += sNow[j], then += sThen[j];
    imageStore(uOutNow, b, vec4(now, 0.0));
    imageStore(uOutThen, b, vec4(then, 0.0));
}
)";

// Then the share, over the blocks round about: the edge of a patch of sun goes from voxel to voxel, few rays meet
// it, and a block whose rays did had all of the change where its neighbours had none. Kept as the share over one.
const char* kTurn = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
uniform sampler2D uNow, uThen, uPlace;
uniform int uReach;
void main() {
    ivec2 b = ivec2(gl_GlobalInvocationID.xy), top = uGrid / 2 - 1;
    if (any(greaterThan(b, top))) return;
    vec4 me  = texelFetch(uPlace, b, 0);
    vec3 now = vec3(0.0), then = vec3(0.0);
    for (int y = -uReach; y <= uReach; ++y)
        for (int x = -uReach; x <= uReach; ++x) {
            ivec2 q = b + ivec2(x, y);
            if (any(lessThan(q, ivec2(0))) || any(greaterThan(q, top))) continue;
            vec4 at = texelFetch(uPlace, q, 0);
            if (at.w <= 0.0) continue;
            // (as far round in depth as on the screen)
            float w = 1.0 - length(vec2(x, y)) / (float(uReach) + 1.0);
            if (me.w > 0.0) w *= max(1.0 - length(at.xyz - me.xyz) / (3.0 * float(uReach) * uSplitSpacing * me.w), 0.0);
            if (w <= 0.0) continue;
            now += texelFetch(uNow, q, 0).rgb * w, then += texelFetch(uThen, q, 0).rgb * w;
        }
    // (a colour the light hardly has goes with the whole of it)
    float n = spLum(now), t = spLum(then), e = 0.05 * max(n, t) + 1e-7;
    vec3  turn = clamp((now + e * n / max(t, 1e-7)) / (then + e), vec3(0.125), vec3(8.0)) - 1.0;
    imageStore(uOut, b, vec4(t > 1e-7 ? turn : vec3(0.0), 0.0));
}
)";

// The first cascade's light, kept from frame to frame: each block looks for itself among the last frame's, and each
// direction is mixed with what it had, Kept frames of it at the most. Light from past the probes' own surroundings
// is so nearly the same from place to place that nothing is dragged along; a small bright thing far off, which a
// handful of rays a frame meets, stops trembling here, before it is spread over the pixels. Where the light is
// changing (what the block's rays round about say) as much less is kept as the pixels' own history keeps; where
// the voxels tell by how much it changed (kTurn), the history is changed with it.
const char* kSettle = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
layout(rgba32f, binding = 1) uniform writeonly image2D uOutPlace;
uniform sampler2D uNow, uHad, uHadPlace, uMovingIn, uMoved, uProbeScreen, uSourceIn, uTurn;
uniform mat4  uPrevViewProj;
uniform vec2  uScreen;
uniform int   uTilePixels, uHasHistory, uKept, uCutSwitched, uTurnOn;
uniform float uHistoryScale, uFastFraction, uMaxFast;
shared uint sTraced, sMoving, sSwitched, sScreen;
void main() {
    ivec2 b = ivec2(gl_WorkGroupID.xy), cell = ivec2(gl_LocalInvocationID.xy), at = b * 8 + cell;
    if (gl_LocalInvocationIndex == 0u) sTraced = 0u, sMoving = 0u, sSwitched = 0u, sScreen = 0u;
    memoryBarrierShared();
    barrier();
    for (int i = 0; i < 16; ++i) {
        ivec2 q = clamp(b * 2 + ivec2(i & 3, i >> 2) - 1, ivec2(0), uGrid - 1) * 8 + cell;
        float went = texelFetch(uRaysIn, q, 0).a;
        if (went <= 0.0 || splitStopped(went)) continue;
        float m = texelFetch(uMovingIn, q, 0).r;
        atomicAdd(sTraced, 1u);
        if (m > 0.25) atomicAdd(sMoving, 1u);
        if (m > 0.75) atomicAdd(sSwitched, 1u);
        if (abs(texelFetch(uSourceIn, q, 0).r - 0.25) < 0.1) atomicAdd(sScreen, 1u);
    }
    memoryBarrierShared();
    barrier();
    uint s   = texelFetch(uStands, standAt(1, b), 0).r;
    vec4 now = texelFetch(uNow, at, 0);
    if (s == kNone) {
        imageStore(uOut, at, vec4(0.0));
        if (gl_LocalInvocationIndex == 0u) imageStore(uOutPlace, b, vec4(0.0));
        return;
    }
    ivec2 q  = ivec2(int(s & 0xFFFFu), int(s >> 16u));
    vec4  me = texelFetch(uProbePos, q, 0);
    if (gl_LocalInvocationIndex == 0u) imageStore(uOutPlace, b, me);
    vec3  had  = vec3(0.0);
    float kept = 0.0, ws = 0.0, between = 0.0, before = 0.0;
    if (uHasHistory == 1) {
        vec3 n   = texelFetch(uProbeNormal, q, 0).xyz, then = me.xyz - texelFetch(uMoved, ivec2(texelFetch(uProbeScreen, q, 0).xy), 0).xyz;
        vec4 was = uPrevViewProj * vec4(then, 1.0);
        vec2 uv  = was.xy / max(was.w, 1e-4) * 0.5 + 0.5;
        if (was.w > 0.05 && all(greaterThan(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)))) {
            // (How far the block has gone, not where its probe was: the probe is another each frame, and light read
            // between blocks frame after frame would run into its neighbours. With the eye still it reads itself;
            // where it must read between blocks, fewer frames are kept.)
            vec2  g    = vec2(b) + (uv * uScreen - texelFetch(uProbeScreen, q, 0).xy - 0.5) / float(uTilePixels * 2);
            if (all(lessThan(abs(g - round(g)), vec2(0.04)))) g = round(g);
            ivec2 base = ivec2(floor(g));
            vec2  f    = g - vec2(base);
            between    = max(min(f.x, 1.0 - f.x), min(f.y, 1.0 - f.y)) * 2.0;
            float ends = splitEnds(0, me.w);
            for (int i = 0; i < 4; ++i) {
                ivec2 o = ivec2(i & 1, i >> 1), p = clamp(base + o, ivec2(0), uGrid / 2 - 1);
                vec4  place = texelFetch(uHadPlace, p, 0), l = texelFetch(uHad, p * 8 + cell, 0);
                if (place.w <= 0.0 || l.a <= 0.0) continue;
                float k = (o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y) * splitSame(then, n, place.xyz, ends);
                before += spLum(l.rgb) * k;
                if (uTurnOn == 1) l.rgb *= 1.0 + texelFetch(uTurn, p, 0).rgb;
                had += l.rgb * k, kept += l.a * k, ws += k;
            }
        }
    }
    float most = changedKept(me.xyz, float(uKept));
    if (ws > 0.05) {
        float rays = float(max(sTraced, 1u));
        float fast = clamp((clamp(float(sMoving) / rays / uFastFraction, 0.0, 1.0) - 0.2) / 0.8, 0.0, uMaxFast);
        if (uCutSwitched == 1) fast = max(fast, clamp((clamp(float(sSwitched) / rays / uFastFraction, 0.0, 1.0) - 0.2) / 0.8, 0.0, 1.0));
        // (Half the light come or gone in a frame is another light, not the same one changed: there it begins anew.)
        if (uTurnOn == 1) fast = max(fast, smoothstep(0.3, 1.0, abs(log2(max(spLum(had), 1e-7) / max(before, 1e-7)))));
        had *= uHistoryScale / ws;
        // (Light the screen's rays read is the last picture's, which has its own history: kept here too it
        // would go round, the picture's light back into the picture, and fade slowly. Lumen keeps the
        // radiance cache's light from the voxels, not the screen's.)
        float screen = float(sScreen) / rays;
        kept = min(kept / ws, mix(float(uKept), min(float(uKept), 8.0), between) * (1.0 - fast) * (1.0 - screen));
        kept = min(kept, most);
    } else kept = 0.0;
    // (Rays that all met something before the cascade begins: what they met, not light from further, and
    // nothing to keep. Weighed as little as it is written, it would never take the kept light's place.)
    if (now.a > 0.0 && now.a < 0.01) kept = 0.0;
    // (A way with no rays this frame keeps its light four frames at the most: one into the surface, or whose
    // rays all came from probes on other surfaces, has none for good, and held the light of the first frames,
    // before the voxels had the walls.)
    if (now.a <= 0.0) kept = max(min(kept, most) - most / 4.0, 0.0);
    float fresh = now.a * float(uSplitEvery) / 4.0, all1 = kept + fresh;  // (a frame's worth where every ray of the four that are due counts)
    imageStore(uOut, at, all1 > 0.0 ? vec4((had * kept + now.rgb * fresh) / all1, all1) : vec4(0.0));
}
)";

// Each probe: its own rays where they met something near, the first cascade's light where they did not; and the
// light of all its directions as nine harmonics. A direction whose ray rests this frame has the light from far off
// alone, and what near things change of that counts twice for those traced: right in the mean, and from frame to frame
// only the near light's own share moves.
// With no block of the first cascade on its surface (a railing, a radiator's column) a probe has its own rays alone, and
// past the third cascade, where one in four goes, the light of wider blocks further off: four times a ray's was a spot.
const char* kResolve = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uOut;
layout(rgba16f, binding = 1) uniform writeonly image2D uSH;
uniform sampler2D uNext, uSecond, uThird, uMovingIn, uProbeScreen;  // (the first cascade's light, kept; the others' fours)
uniform ivec2     uShift;
uniform int       uTilePixels;
shared ivec2 sFrom[12];  // four blocks round the probe in each cascade
shared float sShare[12];
shared vec3  sPart[64][9];
shared vec3  sOf[64];  // is changing, is from a lamp switched on or off, was traced
void blockRound(uint slot, ivec2 probe, vec4 me) {
    // (one that stands alone, under the grid: as the probe of the grid nearest it would)
    int   c    = 1 + int(slot) / 4, i = int(slot) & 3, side = 1 << c;
    vec2  g    = probe.y < uGrid.y ? vec2(probe) : (texelFetch(uProbeScreen, probe, 0).xy - vec2(uShift)) / float(uTilePixels);
    vec2  in1  = (g - 0.5 * float(side - 1)) / float(side);
    ivec2 base = ivec2(floor(in1)), o = ivec2(i & 1, i >> 1), q = clamp(base + o, ivec2(0), uGrid / side - 1);
    vec2  f    = in1 - vec2(base);
    uint  s    = me.w > 0.0 ? texelFetch(uStands, standAt(c, q), 0).r : kNone;
    sFrom[slot]  = q * (4 << c);
    sShare[slot] = 0.0;
    if (s == kNone) return;
    vec3 n = texelFetch(uProbeNormal, probe, 0).xyz, stand = texelFetch(uProbePos, ivec2(int(s & 0xFFFFu), int(s >> 16u)), 0).xyz;
    sShare[slot] = (o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y) * splitSame(me.xyz, n, stand, splitEnds(c - 1, me.w));
}
void main() {
    ivec2 probe = ivec2(gl_WorkGroupID.xy), cell = ivec2(gl_LocalInvocationID.xy), at = probe * 8 + cell;
    uint  index = gl_LocalInvocationIndex;
    vec4  me    = texelFetch(uProbePos, probe, 0);
    if (index < 4u) blockRound(index, probe, me);
    memoryBarrierShared();
    barrier();
    bool alone = sShare[0] + sShare[1] + sShare[2] + sShare[3] <= 1e-3;
    if (index >= 4u && index < 12u) {
        sShare[index] = 0.0;
        if (alone) blockRound(index, probe, me);
    }
    memoryBarrierShared();
    barrier();
    vec4 light = vec4(0.0), own = vec4(0.0);
    if (me.w > 0.0) {
        vec3  far = vec3(0.0);
        float ws  = 0.0;
        for (int i = 0; i < 4; ++i) {
            if (sShare[i] <= 0.0) continue;
            vec4 l = texelFetch(uNext, sFrom[i] + cell, 0);
            if (l.a > 0.0) far += l.rgb * sShare[i], ws += sShare[i];
        }
        bool have = ws > 1e-3;
        for (int c = 2; c <= 3 && ws <= 1e-3; ++c) {
            far = vec3(0.0), ws = 0.0;
            for (int i = 4 * (c - 1); i < 4 * c; ++i) {
                if (sShare[i] <= 0.0) continue;
                for (int j = 0; j < 1 << (2 * (c - 1)); ++j) {
                    ivec2 t = sFrom[i] + (cell << (c - 1)) + ivec2(j & ((1 << (c - 1)) - 1), j >> (c - 1));
                    vec4  l = c == 2 ? texelFetch(uSecond, t, 0) : texelFetch(uThird, t, 0);
                    far += l.rgb * (l.a * sShare[i]), ws += l.a * sShare[i];
                }
            }
        }
        own = texelFetch(uRaysIn, at, 0);
        far = ws > 1e-3 ? far / ws : vec3(0.0);
        if (have) light = own.a > 0.0 && own.a <= splitEnds(0, me.w) ? vec4(far + (own.rgb - far) * float(uSplitEvery), own.a) : vec4(far, max(own.a, 1e-3));
        else if (own.a > 0.0) {
            bool past = own.a > splitEnds(2, me.w);
            if (past && ws <= 1e-3) far = splitStopped(own.a) ? vec3(0.0) : own.rgb * float(probe.y < uGrid.y ? uSplitFar : 1);
            light = vec4((past ? far : own.rgb) * float(uSplitEvery), own.a);
        }
    }
    imageStore(uOut, at, light);
    float y[9], m = texelFetch(uMovingIn, at, 0).r;
    shBasis(octDir((vec2(cell) + 0.5) / 8.0), y);
    for (int k = 0; k < 9; ++k) sPart[index][k] = light.rgb * y[k];
    sOf[index] = own.a > 0.0 && !splitStopped(own.a) ? vec3(m > 0.25 ? 1.0 : 0.0, m > 0.75 ? 1.0 : 0.0, 1.0) : vec3(0.0);
    memoryBarrierShared();
    barrier();
    if (index < 9u) {
        vec3 sum = vec3(0.0), of = vec3(0.0);
        for (int j = 0; j < 64; ++j) sum += sPart[j][index], of += sOf[j];
        // (alpha: the share of the rays whose light is changing; the second texel's: from a lamp switched on or off)
        imageStore(uSH, probe * 3 + ivec2(int(index) % 3, int(index) / 3), vec4(sum * (4.0 * kPi / 64.0), (index == 1u ? of.y : of.x) / max(of.z, 1.0)));
    }
}
)";

std::shared_ptr<ComputeShader> Make(const std::string& body, const char* name) {
    auto shader = std::make_shared<ComputeShader>();
    if (!shader->LoadFromSource("#version 430 core\n" + body)) {
        SE_LOG_ERROR("[split cascades] the {} shader did not build", name);
        return nullptr;
    }
    shader->SetLabel(std::string("split cascades: ") + name);
    return shader;
}

uint32_t Make2D(GLenum format, int w, int h) {
    uint32_t tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, format, w, h);
    for (GLenum p : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D, p, GL_NEAREST);
    for (GLenum p : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T}) glTexParameteri(GL_TEXTURE_2D, p, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    return tex;
}

void Bind2D(ComputeShader& shader, const char* name, int unit, uint32_t tex) {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, tex);
    shader.SetInt(name, unit);
}

constexpr GLbitfield kWrote = GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT;

}  // namespace

SplitCascades::SplitCascades() = default;
SplitCascades::~SplitCascades() { Shutdown(); }

const char* SplitCascades::RaysGlsl() { return kRaysGlsl; }
std::string SplitCascades::BlocksGlsl() { return std::string(kRaysGlsl) + kSharedGlsl; }

void SplitCascades::BindBlocks(ComputeShader& shader, int unit) const {
    Bind(shader, last_);
    Bind2D(shader, "uProbePos", unit, last_.ProbePos), Bind2D(shader, "uProbeNormal", unit + 1, last_.ProbeNormal);
    Bind2D(shader, "uRaysIn", unit + 2, last_.Rays), Bind2D(shader, "uStands", unit + 3, stands_);
    glUniform2i(glGetUniformLocation(shader.GetID(), "uGrid"), last_.Across, last_.Down);
    glUniform2i(glGetUniformLocation(shader.GetID(), "uShift"), last_.Jitter.x, last_.Jitter.y);
    shader.SetInt("uTilePixels", last_.Tile);
}

bool SplitCascades::Init(const std::string& common) {
    const std::string head = common + kRaysGlsl + kSharedGlsl;
    again_   = Make(VoxelLighting::TraceGlsl() + head + kReread, "read again");
    find_    = Make(head + kTurn, "turn");
    choose_  = Make(head + kChoose, "choose");
    stand_   = Make(head + kStand, "stand");
    join_    = Make(head + kJoin, "join");
    settle_  = Make(head + VoxelLighting::ChangedGlsl() + kSettle, "settle");
    resolve_ = Make(head + kResolve, "resolve");
    return again_ && find_ && choose_ && stand_ && join_ && settle_ && resolve_;
}

void SplitCascades::Destroy() {
    for (uint32_t* t : {&stands_, &fours_[1], &fours_[2], &fours_[3], &kept_[0], &kept_[1], &place_[0], &place_[1], &read_, &reread_[0], &reread_[1], &turn_})
        if (*t) glDeleteTextures(1, t), *t = 0;
    if (listBuf_) glDeleteBuffers(1, &listBuf_), listBuf_ = 0;
    across_ = down_ = rows_ = 0;
    historyValid_ = noted_ = turned_ = false;
}

void SplitCascades::Shutdown() {
    Destroy();
    again_.reset(), find_.reset(), choose_.reset(), stand_.reset(), join_.reset(), settle_.reset(), resolve_.reset();
}

void SplitCascades::Resize(int across, int down, int rows) {
    if (across == across_ && down == down_ && rows == rows_ && stands_) return;
    Destroy();
    across_ = across, down_ = down, rows_ = rows;
    stands_ = Make2D(GL_R32UI, across / 2, down);
    for (int c = 1; c <= kTop; ++c) fours_[c] = Make2D(GL_RGBA16F, across * 4, down * 4);
    for (int i = 0; i < 2; ++i) kept_[i] = Make2D(GL_RGBA16F, across * 4, down * 4), place_[i] = Make2D(GL_RGBA32F, across / 2, down / 2);
    read_ = Make2D(GL_RG32UI, across * 8, rows * 8), turn_ = Make2D(GL_RGBA16F, across / 2, down / 2);
    for (uint32_t& t : reread_) t = Make2D(GL_RGBA16F, across / 2, down / 2);
    glGenBuffers(1, &listBuf_);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, listBuf_);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(sizeof(uint32_t)) * (8 + static_cast<GLsizeiptr>(across) * rows * 64), nullptr, GL_DYNAMIC_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
}

void SplitCascades::Bind(ComputeShader& shader, const Frame& in) const {
    shader.SetInt("uSplitEvery", config_.Every > 1 ? 2 : 1);
    shader.SetInt("uSplitFar", config_.Far > 1 ? 2 : 1);
    shader.SetInt("uSplitDown", in.Down);  // (those under the grid stand alone, and are in no cascade)
    shader.SetFloat("uSplitFirst", std::max(config_.First, 0.1f));
    shader.SetFloat("uSplitSpacing", in.Spacing);
    shader.SetFloat("uSplitPlane", std::max(config_.PlaneShare, 0.01f));
    shader.SetFloat("uSplitNear", std::max(config_.NearShare, 0.001f));
    glUniform1ui(glGetUniformLocation(shader.GetID(), "uFrame"), in.Turn);
}

void SplitCascades::Begin(ComputeShader& shader, const Frame& in) const {
    shader.Bind();
    Bind(shader, in);
    Bind2D(shader, "uProbePos", 0, in.ProbePos), Bind2D(shader, "uProbeNormal", 1, in.ProbeNormal);
    glUniform2i(glGetUniformLocation(shader.GetID(), "uGrid"), in.Across, in.Down);
}

bool SplitCascades::Choose(const Frame& in) {
    if (!resolve_ || !in.Across || !in.Down || in.Across % kTile || in.Down % kTile) return false;
    Resize(in.Across, in.Down, std::max(in.Rows, in.Down));
    // (before this frame's rays take the place of the last one's)
    turned_ = config_.Follow && noted_ && historyValid_ && in.HistoryValid && in.Voxels && in.Voxels->Turning();
    if (turned_) {
        Begin(*again_, in);
        in.Voxels->Bind(*again_, 4);
        Bind2D(*again_, "uRead", 2, read_);
        again_->SetInt("uVoxNew", in.Voxels->LastRefilled());
        again_->SetFloat("uHistoryScale", in.HistoryScale);
        for (int i = 0; i < 2; ++i) glBindImageTexture(static_cast<GLuint>(i), reread_[i], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        again_->Dispatch(in.Across / 2, in.Down / 2, 1);
        glMemoryBarrier(kWrote);
        Begin(*find_, in);
        Bind2D(*find_, "uNow", 2, reread_[0]), Bind2D(*find_, "uThen", 3, reread_[1]), Bind2D(*find_, "uPlace", 4, place_[cur_]);
        find_->SetInt("uReach", std::clamp(config_.FollowReach, 0, 12));
        glBindImageTexture(0, turn_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        find_->Dispatch((in.Across / 2 + 7) / 8, (in.Down / 2 + 7) / 8, 1);
        glMemoryBarrier(kWrote);
        if (Marks) Marks->Mark("split: turn");
    }
    noted_ = in.Voxels != nullptr && in.Voxels->Config().Resolution <= 128;
    const uint32_t none[8] = {0, 1, 1, 0, 0, 0, 0, 0};
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, listBuf_);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof none, none);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    Begin(*choose_, in);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, listBuf_);
    glBindImageTexture(0, in.Rays, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(1, in.Moving, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R8);
    glBindImageTexture(2, in.Source, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R8);
    glBindImageTexture(3, read_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RG32UI);
    choose_->Dispatch(in.Across, rows_, 1);
    glMemoryBarrier(kWrote | GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
    if (Marks) Marks->Mark("split: rays chosen");
    return true;
}

void SplitCascades::DispatchRays() const {
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, listBuf_);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, listBuf_);
    glDispatchComputeIndirect(0);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
}

bool SplitCascades::Execute(const Frame& in, uint32_t lightOut, uint32_t harmonicsOut) {
    if (!resolve_ || in.Across != across_ || in.Down != down_) return false;
    last_ = in;
    Begin(*stand_, in);
    glBindImageTexture(0, stands_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32UI);
    for (int c = 1; c <= kTop; ++c) {
        stand_->SetInt("uCascade", c);
        stand_->Dispatch(((in.Across >> c) + 7) / 8, ((in.Down >> c) + 7) / 8, 1);
    }
    glMemoryBarrier(kWrote);
    if (Marks) Marks->Mark("split: stand");

    Begin(*join_, in);
    Bind2D(*join_, "uRaysIn", 2, in.Rays), Bind2D(*join_, "uStands", 3, stands_);
    for (int c = kTop; c >= 1; --c) {
        join_->SetInt("uCascade", c);
        join_->SetInt("uRestShare", config_.RestShare ? 1 : 0);
        Bind2D(*join_, "uNext", 4, c < kTop ? fours_[c + 1] : in.Rays);  // (the last has none after it)
        glBindImageTexture(0, fours_[c], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        join_->Dispatch(in.Across / 2, in.Down / 2, 1);
        glMemoryBarrier(kWrote);
    }
    if (Marks) Marks->Mark("split: join");

    const int was = cur_;
    cur_          = 1 - cur_;
    Begin(*settle_, in);
    Bind2D(*settle_, "uRaysIn", 2, in.Rays), Bind2D(*settle_, "uStands", 3, stands_), Bind2D(*settle_, "uNow", 4, fours_[1]);
    Bind2D(*settle_, "uHad", 5, kept_[was]), Bind2D(*settle_, "uHadPlace", 6, place_[was]), Bind2D(*settle_, "uMovingIn", 7, in.Moving);
    Bind2D(*settle_, "uMoved", 8, in.Moved), Bind2D(*settle_, "uProbeScreen", 9, in.ProbeScreen), Bind2D(*settle_, "uSourceIn", 10, in.Source);
    glBindImageTexture(0, kept_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(1, place_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    settle_->SetMat4("uPrevViewProj", in.PrevViewProj);
    settle_->SetVec2("uScreen", glm::vec2(in.Screen));
    settle_->SetInt("uTilePixels", in.Tile), settle_->SetInt("uKept", std::max(config_.Kept, 0));
    settle_->SetInt("uHasHistory", historyValid_ && in.HistoryValid && config_.Kept > 0 ? 1 : 0);
    settle_->SetFloat("uHistoryScale", in.HistoryScale), settle_->SetFloat("uFastFraction", in.FastFraction), settle_->SetFloat("uMaxFast", in.MaxFast);
    settle_->SetInt("uCutSwitched", in.CutSwitched ? 1 : 0);
    if (in.Voxels) in.Voxels->BindChanged(*settle_, false);
    else settle_->SetInt("uChangedCount", 0);
    Bind2D(*settle_, "uTurn", 11, turn_), settle_->SetInt("uTurnOn", turned_ ? 1 : 0);
    settle_->Dispatch(in.Across / 2, in.Down / 2, 1);
    glMemoryBarrier(kWrote);
    historyValid_ = true;
    if (Marks) Marks->Mark("split: settle");

    Begin(*resolve_, in);
    Bind2D(*resolve_, "uRaysIn", 2, in.Rays), Bind2D(*resolve_, "uStands", 3, stands_), Bind2D(*resolve_, "uNext", 4, kept_[cur_]);
    Bind2D(*resolve_, "uSecond", 7, fours_[2]), Bind2D(*resolve_, "uThird", 8, fours_[3]);
    Bind2D(*resolve_, "uMovingIn", 5, in.Moving), Bind2D(*resolve_, "uProbeScreen", 6, in.ProbeScreen);
    glUniform2i(glGetUniformLocation(resolve_->GetID(), "uShift"), in.Jitter.x, in.Jitter.y);
    resolve_->SetInt("uTilePixels", in.Tile);
    glBindImageTexture(0, lightOut, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(1, harmonicsOut, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    resolve_->Dispatch(in.Across, rows_, 1);
    glMemoryBarrier(kWrote);
    if (Marks) Marks->Mark("split: resolve");
    return true;
}

}  // namespace se::gi
