#include "engine/renderer/gi/VoxelLighting.h"

#include <glad/glad.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <string>

#include "engine/perf/FrameLog.h"
#include "engine/renderer/GpuMarks.h"

#include "engine/Log.h"
#include "engine/ShaderPreprocessor.h"
#include "engine/renderer/ClusterRenderer.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/Texture.h"
#include "engine/renderer/TextureMaterial.h"

namespace se::gi {

namespace {

// The levels, the mask and the march: a voxel's sides are bits 0..5 (-x +x -y +y -z +z) of its
// mask texel; level k is the mask's slab z in [k res, (k + 1) res). The light of side s is at
// x + s res of the light texture, in the same slab. Bits 6..11: the sides that glow. Bits 12..17: the
// sides whose voxel holds more than one surface (kMixedSource), 18..23: those whose block of two
// voxels a side does. Their light is no mean of one surface's: nothing is filtered over them. Light is packed as RGB9E5 (three 9-bit
// mantissas, a shared exponent): what a 32-bit image can hold without losing the bright lamps.
const char* kMarchGlsl = R"(
uniform int  uVoxRes;
uniform int  uVoxLevels;
uniform vec4 uVoxLevel[4];  // xyz: the level's lowest corner (m), w: its voxel's size (m)
uniform usampler3D uVoxMask;
// A level's texels go round: a voxel's is its place in the world modulo the level's width, and what stays in the
// level as it goes after the eye stays where it is (Follow). uVoxTurn: the texel of the level's lowest voxel.
uniform ivec3 uVoxTurn[4];
// (Without a sign, what is below the width less the width is past every other number: the least of the two is the place.)
ivec3 voxRound(ivec3 at) { return ivec3(min(uvec3(at), uvec3(at - uVoxRes))); }
ivec3 voxTexel(int k, ivec3 c) { return voxRound(c + uVoxTurn[k]) + ivec3(0, 0, k * uVoxRes); }
ivec3 voxSideTexel(int k, ivec3 c, int side) { return voxTexel(k, c) + ivec3(side * uVoxRes, 0, 0); }
// Each empty voxel's distance, in voxels of its level, to the nearest that is not (at most
// kDistanceCap; 0 for one that is not empty): every voxel less than that far from it on each axis is
// empty (VoxelLighting::BuildDistance). uVoxSkip 0: the march goes voxel by voxel.
uniform usampler3D uVoxDist;
uniform int        uVoxSkip;
// What moves and is as big as a door (VoxelLighting::SetMovers): boxes, met by the rays where they
// are now. Each three rows of the world to its frame, where it goes from -1 to 1, then its colour and what it glows.
uniform int  uMoverCount;
uniform vec4 uMovers[5 * 8];  // (kMaxMovers)
uniform vec4 uMoversWere[3 * 8];  // the rows of the same where they were the last frame
uniform float uMoverPre;      // the exposure of what they glow (0: the glow is off)
int  voxMoved = -1;           // which one voxMover met last
vec3 voxMoverGlow() { return voxMoved >= 0 ? uMovers[5 * voxMoved + 4].rgb * uMoverPre : vec3(0.0); }
bool voxAlone = false;        // the marches leave them out (whoever asks meets them himself, now and then)
vec4 voxMoverRow(int i, int k, bool then) { return then ? uMoversWere[3 * i + k] : uMovers[5 * i + k]; }
// Where o + d t meets the first of them from tMin on; tMax: none. then: where they were the last frame.
float voxMoverAt(vec3 o, vec3 d, float tMin, float tMax, bool then) {
    voxMoved = -1;
    for (int i = 0; i < uMoverCount; ++i) {
        mat3x4 m  = mat3x4(voxMoverRow(i, 0, then), voxMoverRow(i, 1, then), voxMoverRow(i, 2, then));
        vec3   lo = vec4(o, 1.0) * m, ld = vec4(d, 0.0) * m;
        ld        = mix(ld, vec3(1e-7), lessThan(abs(ld), vec3(1e-7)));
        vec3   a  = (vec3(-1.0) - lo) / ld, b = (vec3(1.0) - lo) / ld, n = min(a, b), f = max(a, b);
        float  t  = max(max(n.x, n.y), n.z);  // (one that starts inside leaves it: its place was on the face a moment ago)
        if (t >= tMin && t < min(min(f.x, f.y), f.z) && t < tMax) tMax = t, voxMoved = i;
    }
    return tMax;
}
float voxMover(vec3 o, vec3 d, float tMin, float tMax) {
    if (voxAlone) { voxMoved = -1; return tMax; }
    return voxMoverAt(o, d, tMin, tMax, false);
}
// The way out of mover i at a place on it.
vec3 voxMoverFacing(int i, vec3 p, bool then) {
    vec3 at = vec3(dot(voxMoverRow(i, 0, then), vec4(p, 1.0)), dot(voxMoverRow(i, 1, then), vec4(p, 1.0)), dot(voxMoverRow(i, 2, then), vec4(p, 1.0))), a = abs(at);
    int  k  = a.x >= a.y && a.x >= a.z ? 0 : a.y >= a.z ? 1 : 2;
    return normalize(voxMoverRow(i, k, then).xyz) * (at[k] < 0.0 ? -1.0 : 1.0);
}
vec3 voxMoverFaces(int i, vec3 p) { return voxMoverFacing(i, p, false); }

uint voxPack(vec3 c) {
    c = clamp(c, vec3(0.0), vec3(65408.0));
    float m = max(max(c.r, c.g), c.b);
    if (m < 1.0e-7) return 0u;
    int   e     = max(-16, int(floor(log2(m)))) + 1;
    float denom = exp2(float(e - 9));
    if (floor(m / denom + 0.5) >= 512.0) { e += 1; denom *= 2.0; }
    uvec3 q = min(uvec3(floor(c / denom + 0.5)), uvec3(511u));
    return q.r | (q.g << 9u) | (q.b << 18u) | (uint(e + 15) << 27u);
}
vec3 voxUnpack(uint v) {
    float denom = exp2(float(int(v >> 27u) - 24));
    return vec3(float(v & 511u), float((v >> 9u) & 511u), float((v >> 18u) & 511u)) * denom;
}
float voxSize(int k) { return uVoxLevel[max(k, 0)].w; }
// The finest level that holds p a voxel inside its sides (-1: none).
int voxLevelAt(vec3 p) {
    for (int k = 0; k < uVoxLevels; ++k) {
        vec3 g = (p - uVoxLevel[k].xyz) / uVoxLevel[k].w;
        if (all(greaterThanEqual(g, vec3(1.0))) && all(lessThan(g, vec3(float(uVoxRes) - 1.0)))) return k;
    }
    return -1;
}
// Where along o + d t the ray reaches each of the planes p (1e30 along an axis it does not move on).
vec3 voxPlanes(vec3 o, vec3 d, vec3 p) {
    return vec3(abs(d.x) > 1e-7 ? (p.x - o.x) / d.x : 1e30, abs(d.y) > 1e-7 ? (p.y - o.y) / d.y : 1e30, abs(d.z) > 1e-7 ? (p.z - o.z) / d.z : 1e30);
}
// The first voxel the ray o + d t meets for t from tMin to tMax, in the finest level that holds
// where it is, then in each coarser one as it leaves the last: its level, cell and distance.
// Voxel by voxel, past the empty cube round an empty voxel in one step (as Lumen goes through its
// global distance field: the same first voxel met, in fewer steps).
// Where a mover is met first: level -1, which sends what it glows and no more (voxRadiance).
// (voxMet: which of the voxel's sides the ray met, where the march knows it: voxMarchNear.)
int voxMet = -1;
bool voxMarch(vec3 o, vec3 d, float tMin, float tMax, out int level, out ivec3 cell, out float tHit) {
    voxMet = -1;
    float tAsked = tMax;
    tMax  = voxMover(o, d, tMin, tMax);
    level = -1;
    cell  = ivec3(0);
    tHit  = tMax;
    float t = tMin;
    vec3  up = vec3(greaterThan(d, vec3(0.0)));
    for (int k = 0; k < uVoxLevels; ++k) {
        float s  = uVoxLevel[k].w;
        vec3  lo = uVoxLevel[k].xyz;
        vec3  g  = (o + d * t - lo) / s;
        if (any(lessThan(g, vec3(0.0))) || any(greaterThanEqual(g, vec3(float(uVoxRes))))) continue;
        vec3  tb     = voxPlanes(o, d, lo + up * (float(uVoxRes) * s));
        float tBox   = min(min(tb.x, tb.y), tb.z);  // where the ray leaves the level
        ivec3 c      = clamp(ivec3(floor(g)), ivec3(0), ivec3(uVoxRes - 1));
        ivec3 stepI  = ivec3(sign(d));
        vec3  bound  = lo + (vec3(c) + vec3(greaterThan(d, vec3(0.0)))) * s;
        vec3  tNext  = vec3(abs(d.x) > 1e-7 ? (bound.x - o.x) / d.x : 1e30,
                            abs(d.y) > 1e-7 ? (bound.y - o.y) / d.y : 1e30,
                            abs(d.z) > 1e-7 ? (bound.z - o.z) / d.z : 1e30);
        vec3  tDelta = vec3(abs(d.x) > 1e-7 ? s / abs(d.x) : 1e30, abs(d.y) > 1e-7 ? s / abs(d.y) : 1e30, abs(d.z) > 1e-7 ? s / abs(d.z) : 1e30);
        ivec3 turn   = uVoxTurn[k], slab = ivec3(0, 0, k * uVoxRes);
        for (int i = 0; i < 3 * uVoxRes; ++i) {
            // (The mask only where the distance is 0: four bytes a voxel, and most voxels are empty.)
            ivec3 at = voxRound(c + turn) + slab;
            int   e  = uVoxSkip == 1 ? int(texelFetch(uVoxDist, at, 0).r) : 0;
            uint  held = e == 0 ? texelFetch(uVoxMask, at, 0).r : 0u;
            if (held != 0u) {
                level = k, cell = c, tHit = t;
                return true;
            }
            if (e > 1) {
                vec3  te   = voxPlanes(o, d, lo + (vec3(c) + mix(vec3(float(1 - e)), vec3(float(e)), up)) * s);
                float tOut = min(min(te.x, te.y), te.z);
                if (tOut >= tBox) {  // (out of the level: the next one goes on from there)
                    t = tBox;
                    if (t > tMax) return tMax < tAsked;
                    break;
                }
                t = tOut;
                if (t > tMax) return tMax < tAsked;
                c     = clamp(ivec3(floor((o + d * (t + 1e-3 * s) - lo) / s)), ivec3(0), ivec3(uVoxRes - 1));
                bound = lo + (vec3(c) + up) * s;
                tNext = voxPlanes(o, d, bound);
                continue;
            }
            if (tNext.x < tNext.y && tNext.x < tNext.z) { t = tNext.x; tNext.x += tDelta.x; c.x += stepI.x; }
            else if (tNext.y < tNext.z)                 { t = tNext.y; tNext.y += tDelta.y; c.y += stepI.y; }
            else                                        { t = tNext.z; tNext.z += tDelta.z; c.z += stepI.z; }
            if (t > tMax) return tMax < tAsked;
            if (any(lessThan(c, ivec3(0))) || any(greaterThanEqual(c, ivec3(uVoxRes)))) break;
        }
    }
    return tMax < tAsked;
}
)";

const char* kRadianceGlsl = R"(
uniform usampler3D uVoxLight;
vec3 voxSide(int k, ivec3 c, int side) {
    return voxUnpack(texelFetch(uVoxLight, voxSideTexel(k, c, side), 0).r);
}
// The light a voxel sends back along -d: its sides that face the ray, each by how squarely. The others
// are backs, and send nothing: of a coarse voxel with a whole wall in it they are the wall's far side,
// and a ray along the wall took the sun on it into a shut room.
vec3 voxRadiance(int k, ivec3 c, vec3 d) {
    if (k < 0) return voxMoverGlow();
    if (voxMet >= 0) return voxSide(k, c, voxMet);  // (the surface it met: in a corner not the wall's light for the floor's)
    uint  m   = texelFetch(uVoxMask, voxTexel(k, c), 0).r;
    vec3  w   = d * d, sum = vec3(0.0);
    float ws  = 0.0;
    for (int a = 0; a < 3; ++a) {
        int side = 2 * a + (d[a] > 0.0 ? 0 : 1);
        if ((m & (1u << uint(side))) != 0u) { sum += w[a] * voxSide(k, c, side); ws += w[a]; }
    }
    return ws > 1e-9 ? sum / ws : vec3(0.0);
}
// The light about p on level k: of each side that faces the ray, the four voxels round p in the side's
// own plane by how near (bilinear: as Lumen reads its surface cache between texels), the sides by how
// squarely they face it. Only voxels that hold one surface there (bits 12..17) are read beside p's own:
// between two of them there is no wall, or it would be in one. False: p's own voxel has no such side,
// and the light is a finer level's to tell.
bool voxLightAt(int k, vec3 p, vec3 d, out vec3 light) {
    light      = vec3(0.0);
    vec3  g    = (p - uVoxLevel[k].xyz) / uVoxLevel[k].w;
    ivec3 own  = ivec3(floor(g)), b = ivec3(floor(g - 0.5));
    if (any(lessThan(own, ivec3(0))) || any(greaterThanEqual(own, ivec3(uVoxRes)))) return false;
    vec3  f    = g - 0.5 - vec3(b);
    uint  m    = texelFetch(uVoxMask, voxTexel(k, own), 0).r;
    float all1 = 0.0;
    for (int a = 0; a < 3; ++a) {
        int  side = 2 * a + (d[a] > 0.0 ? 0 : 1);
        uint has = 1u << uint(side), mixed = 4096u << uint(side);
        if ((m & has) == 0u) continue;
        if ((m & mixed) != 0u) return false;
        int   u = (a + 1) % 3, v = (a + 2) % 3;
        vec3  sum = vec3(0.0);
        float ws  = 0.0;
        for (int n = 0; n < 4; ++n) {
            ivec3 c = own;
            c[u] = b[u] + (n & 1), c[v] = b[v] + (n >> 1);
            if (any(lessThan(c, ivec3(0))) || any(greaterThanEqual(c, ivec3(uVoxRes)))) continue;
            if ((texelFetch(uVoxMask, voxTexel(k, c), 0).r & (has | mixed)) != has) continue;
            float w = ((n & 1) == 1 ? f[u] : 1.0 - f[u]) * ((n >> 1) == 1 ? f[v] : 1.0 - f[v]);
            sum += w * voxSide(k, c, side), ws += w;
        }
        light += d[a] * d[a] * sum / max(ws, 1e-6), all1 += d[a] * d[a];
    }
    if (all1 < 1e-9) return false;
    light /= all1;
    return true;
}
// The light a cone of this radius picks up where it meets the voxels (found in level k, cell c, at
// p just inside it): read from the levels whose voxels are as wide as the cone there (each coarser
// level holds the mean of the finer one where they overlap: a mip chain), blended by how far between
// two it falls; as Lumen reads its surface cache at the cone's footprint. Where those hold other
// surfaces too, the coarsest that does not. p: where the ray enters the voxel it meets.
vec3 voxRadianceCone(int k, ivec3 c, vec3 p, vec3 d, float radius) {
    if (k < 0) return voxMoverGlow();
    float lf = clamp(log2(max(radius, 1e-4) / voxSize(k)), 0.0, float(uVoxLevels - 1 - k));
    int   l0 = k + int(floor(lf));
    vec3  wide, near;
    bool  far = fract(lf) > 0.0 && voxLightAt(l0 + 1, p, d, wide);
    for (int l = l0; l >= k; --l) {
        if (!voxLightAt(l, p, d, near)) continue;
        return far && l == l0 ? mix(near, wide, fract(lf)) : near;
    }
    return voxRadiance(k, c, d);
}
)";

const std::string& TraceSource() {
    static const std::string s = std::string(kMarchGlsl) + kRadianceGlsl;
    return s;
}

// voxMarch from a surface: up to tNear metres a voxel stops the ray only where the ray meets one of the
// surfaces in it from the front (each side's own plane, as kVoxelWriteGlsl keeps it). The surface
// the ray leaves is in its own voxels, and so is the wall it meets in a corner: a ray that skipped a
// voxel to leave the one went through the other. And a thing is as big as it is, not as its voxels: a
// cube of 0.4 m that glows, seen 0.5 m wide, gave 1.5 times its light, and the walls' bounces all of it
// (so all along the ray: for its first 12 voxels alone, finer voxels made the room lighter).
// Where a ray meets one side's plane in front of another side's the voxel holds an edge. At a thing's
// own edge the surface ends there (the next voxel that way has none of it): the ray goes by. In a
// corner of a room it goes on behind the other: the ray is stopped.
const char* kFrontGlsl = R"(
uniform sampler3D uVoxNormal;
uniform float uVoxClump;  // m from the ray's start: past it voxClump holds. 0: never
// Surfaces that face five ways or six in one voxel, none of them glowing: leaves, a branch, a small thing. Their mean
// planes say little of where a ray meets them, and cost the most: from afar such a voxel stops the ray as it is.
bool voxClump(uint m, float t) {
    if (uVoxClump <= 0.0 || t < uVoxClump) return false;
    return bitCount(m & 63u) >= 5 && (m & 4032u) == 0u;
}
uint voxSides(int k, ivec3 c) {
    if (any(lessThan(c, ivec3(0))) || any(greaterThanEqual(c, ivec3(uVoxRes)))) return 0u;
    return texelFetch(uVoxMask, voxTexel(k, c), 0).r;
}
// One side's plane in its voxel (read where it is wanted: the six held in an array took the
// registers of every ray that marches near, the radiance cache's and the probes' traces among them).
vec4 voxPlaneAt(ivec3 texel, int side) {
    vec4 nd = texelFetch(uVoxNormal, texel + ivec3(side * uVoxRes, 0, 0), 0);
    return vec4(normalize(nd.xyz * 2.0 - 1.0), nd.a * 2.0 - 1.0);
}
vec4 voxPlane(int k, ivec3 c, int side) { return voxPlaneAt(voxTexel(k, c), side); }
// (voxBack: a surface was met from behind on the way, which only a ray from inside a wall does, or one
// through a thing with a single side. It goes on, as if nothing were there.)
bool voxBack = false;
ivec3 voxAxis(int a) { return ivec3(a == 0 ? 1 : 0, a == 1 ? 1 : 0, a == 2 ? 1 : 0); }
// (texel, m: the voxel's own, which the march has at hand.)
bool voxFront(int k, ivec3 c, ivec3 texel, uint m, vec3 o, vec3 d) {
    m &= 63u;
    vec3 p = (o - uVoxLevel[k].xyz) / uVoxLevel[k].w - vec3(c) - 0.5;
    // (The nearest of its surfaces: past an outer corner's near face the ray would come out through the
    // back of the other, and what it met counted as seen from inside the wall.)
    float front = 1.0e30, behind = 1.0e30;
    // (Only the sides it has, and what costs reads last: this test was two thirds of the rays' time in a forest.)
    for (uint left = m; left != 0u; left &= left - 1u) {
        int   side = findLSB(left), a = side >> 1;
        uint  has  = 1u << uint(side);
        vec4  plane = voxPlaneAt(texel, side);
        float down = -dot(plane.xyz, d), above = dot(p, plane.xyz) - plane.w;
        // The origin is already biased along its own normal. A second bias would
        // discard the perpendicular wall at a corner, especially at grazing angles.
        if (abs(down) < 1e-6 || above * sign(down) <= 1e-6) continue;
        bool  back = down < 0.0;
        float at   = above / down;
        if (at >= (back ? behind : front)) continue;
        vec3 q = p + d * at;
        // (a quarter of a voxel over: round a bend each voxel has its own mean plane, and they do not meet)
        if (any(greaterThan(abs(q), vec3(0.75)))) continue;
        // (... and only where the surface goes on into the voxel over there: at its own edge it ends. The hole
        // of a hatch was a quarter of a voxel narrower each way, and what passed by a corner met its back.)
        ivec3 up = voxAxis(a), over = ivec3(floor(q * 0.98 + 0.5)) * (1 - up);
        if (over != ivec3(0) && (voxSides(k, c + over) & has) == 0u && (voxSides(k, c + over + up) & has) == 0u && (voxSides(k, c + over - up) & has) == 0u)
            continue;
        bool there = true;
        for (uint rest = m & ~(3u << uint(2 * a)); rest != 0u && there; rest &= rest - 1u) {
            int  other  = findLSB(rest);
            vec4 across = voxPlaneAt(texel, other);
            if (dot(q, across.xyz) <= across.w + 0.02) continue;
            there = (voxSides(k, c + voxAxis(other >> 1) * ((other & 1) == 1 ? 1 : -1)) & has) != 0u;
        }
        if (!there) continue;
        if (back) behind = at;
        else front = at, voxMet = side;
    }
    if (behind < front) voxBack = true;
    return front < 1.0e30;
}
)";

// voxMarch under another name, stopped where `stops` says.
std::string MarchThat(const char* as, const char* stops) {
    std::string       march(kMarchGlsl);
    const std::string name = "bool voxMarch(vec3 o, vec3 d, float tMin,", hit = "held != 0u) {", skip = "uVoxSkip == 1";
    march = march.substr(march.find(name));
    march.replace(0, name.size(), as);
    march.replace(march.find(hit), hit.size(), stops);
    march.replace(march.find(skip), skip.size(), "uVoxSkipNear == 1");
    return march;
}

const std::string& NearSource() {
    static const std::string s = std::string(kFrontGlsl) + "uniform int uVoxSkipNear;\n" +
                                 MarchThat("bool voxMarchNear(vec3 o, vec3 d, float tNear, float tMin,", "held != 0u && (t >= tNear || voxClump(held, t) || voxFront(k, c, at, held, o, d))) {");
    return s;
}

// traced_shadow.glsl, its buffers moved from the scene shaders' 4 and 5, which the GI's own have.
const std::string& TreeSource() {
    static const std::string s = [] {
        std::string t = ShaderPreprocessor::ProcessFile("assets/shaders/include/traced_shadow.glsl");
        for (const auto& [was, is] : {std::pair<std::string, std::string>{"binding = 4)", "binding = 11)"}, {"binding = 5)", "binding = 12)"}})
            if (const size_t at = t.find(was); at != std::string::npos) t.replace(at, was.size(), is);
        return t;
    }();
    return s;
}

// Whether a triangle is on one of the shapes: its corners and its middle within 2.5 cm of that shape's surface (a shape
// is a bevel smaller than what is drawn of it).
const char* kKnownGlsl = R"(
const float kOnShape = 0.025;
float occApart(OccluderShape s, vec3 p) {
    vec3 q = abs(occRotate(vec4(-s.rotation.xyz, s.rotation.w), p - s.centerKind.xyz)), h = s.size.xyz;
    int  kind = int(s.centerKind.w + 0.5);
    if (kind == 1) return length(q) - h.x;
    q = kind == 2 ? vec3(length(q.xz) - h.x, q.y - h.y, -1e3) : q - h;
    return length(max(q, vec3(0.0))) + min(max(q.x, max(q.y, q.z)), 0.0);
}
bool onShape(vec3 a, vec3 b, vec3 c) {
    if (uOccluderCount <= 0) return false;
    vec3 lo = min(a, min(b, c)), hi = max(a, max(b, c)), mid = (a + b + c) / 3.0;
    int  stack[32], sp = 0, i = 0;
    for (int guard = 0; guard < 4096; ++guard) {
        OccluderNode n = uOccNodes[i];
        if (all(greaterThanEqual(lo, n.lo - kOnShape)) && all(lessThanEqual(hi, n.hi + kOnShape))) {
            if (n.count <= 0 && sp < 32) { stack[sp++] = n.next, i = i + 1; continue; }
            for (int k = 0; k < n.count; ++k) {
                OccluderShape s = uOccShapes[n.next + k];
                if (max(max(abs(occApart(s, a)), abs(occApart(s, b))), max(abs(occApart(s, c)), abs(occApart(s, mid)))) < kOnShape) return true;
            }
        }
        if (sp == 0) return false;
        i = stack[--sp];
    }
    return false;
}
)";

const char* kHeldGlsl = R"(
// The light the voxels hold for the surface at p that faces n: at it, or half a voxel in or out. False: none of them has it.
bool voxHeldAt(vec3 p, vec3 n, out vec3 light) {
    vec3 a    = abs(n);
    int  axis = a.x >= a.y && a.x >= a.z ? 0 : (a.y >= a.z ? 1 : 2), side = 2 * axis + (n[axis] > 0.0 ? 1 : 0), k = voxLevelAt(p);
    light = vec3(0.0);
    if (k < 0) return false;
    for (int i = 0; i < 3; ++i) {
        float off = i == 0 ? 0.0 : (i == 1 ? -0.5 : 0.5);
        ivec3 c   = ivec3(floor((p + n * (off * uVoxLevel[k].w) - uVoxLevel[k].xyz) / uVoxLevel[k].w));
        if ((voxSides(k, c) & (1u << uint(side))) == 0u) continue;
        light = voxSide(k, c, side);
        return true;
    }
    return false;
}
)";

const std::string& ShapesSource() {
    static const std::string s = TreeSource() + kKnownGlsl + MarchThat("bool voxMarchElse(vec3 o, vec3 d, float tMin,", "held >= 1u << 30u && voxFront(k, c, at, held, o, d)) {") +
                                 kHeldGlsl;
    return s;
}

// Where in a voxel one of its sides is (in voxels of the level, from its lowest corner): on the side's
// plane, the middle of the voxel but for the other surfaces that cross it there. A wall that stands on
// it (the voxel in front has that wall too): before the wall. An edge where it ends: on this side of
// it. False: between two that leave it no room, as the floor under a wall thinner than a voxel.
// Where a block that holds more than one surface sends its rays from: always one of its voxels (one of
// a single surface if it can), so that its light is that of a place, which a voxel sees or does not.
const char* kAnchorGlsl = R"(
bool voxAnchor(int k, ivec3 c, int side, out vec3 at, out vec3 n) {
    uint  m  = voxSides(k, c);
    vec4  on = voxPlane(k, c, side);
    ivec3 ahead = c;
    ahead[side / 2] += (side & 1) == 1 ? 1 : -1;
    uint  front = voxSides(k, ahead);
    vec3  q     = on.xyz * on.w;
    n = on.xyz;
    for (int turn = 0; turn < 3; ++turn) {
        bool clear = true;
        for (int o = 0; o < 6; ++o) {
            if ((m & (1u << uint(o))) == 0u || o / 2 == side / 2) continue;
            vec4  across = voxPlane(k, c, o);
            vec3  along  = across.xyz - n * dot(across.xyz, n);
            float size   = dot(along, along);
            if (size < 0.36) continue;  // (the same surface, aslant)
            float way = (front & (1u << uint(o))) != 0u ? 1.0 : -1.0;
            float off = way * (dot(q, across.xyz) - across.w) - 0.05;
            if (off >= -1e-4) continue;
            clear = false;
            q    -= along * (way * off / size);
        }
        at = vec3(c) + 0.5 + q;
        if (clear) return true;
    }
    return false;
}
ivec3 voxOfBlock(int k, ivec3 base, int side) {
    ivec3 found = ivec3(-1);
    for (int j = 0; j < 8; ++j) {
        ivec3 c = base + ivec3(j & 1, (j >> 1) & 1, j >> 2);
        uint  m = voxSides(k, c);
        if ((m & (1u << uint(side))) == 0u) continue;
        if ((m & (4096u << uint(side))) == 0u) return c;
        if (found.x < 0) found = c;
    }
    return found;
}
)";

// The light that comes back from all round (Lumen's radiosity: LumenRadiosity.usf): each side of each
// block of two voxels a side is a probe. It sends 16 rays over the half sphere its surface
// faces, from one of the block's voxels at random, reads the voxels' light where they meet (the last
// time's bounces in it: each time round the light goes one bounce further) or the sky, and keeps the
// mean over the last BounceFrames times. A block's texel is its place in the world modulo the level's
// width: when the level goes after the eye, what stays in it keeps its light.
// Two passes: which sides are to be traced, into a list (kBounceSelect), then one thread a side of the
// list and ray (kBounceSource): in the blocks' own groups of 64 a few threads had rays and the rest
// waited, and with a side's 16 rays one after the other on a thread the frame waited for the longest
// sixteen (3.5 ms whatever the number of sides; a ray a thread: see BounceShare).
// The share of a level's blocks that has its turn: at least uShareLeast of them, fewer when the last turn's count says that they
// would be over uBudget. Powers of two, and no way back before half the budget is free, so that turns stay even.
const char* kShareGlsl = R"(
layout(std430, binding = 7) buffer VoxT { uvec4 tally[]; };  // what a list held, and the share it was of
uniform int uTally, uTallyWas, uBudget, uHurryBudget, uHurryFirst;
// Of what a change reaches (tally z, w): all of it, or one in as many as the budget asks for.
int hurryShare(int least) {
    uvec4 was   = tally[uTallyWas];
    uint  all1  = was.z * max(was.w, 1u);
    int   share = all1 == 0u ? max(least, uHurryFirst) : least;  // (how much a new change reaches is not known yet)
    while (share < 64 && all1 > uint(uHurryBudget) * uint(share)) share *= 2;
    if (gl_GlobalInvocationID == uvec3(0)) tally[uTally].w = uint(share);
    return share;
}
int shareOf(int least) {
    uvec4 was   = tally[uTallyWas];
    uint  all1  = was.x * max(was.y, 1u);
    int   share = least;
    while (share < 64 && all1 > uint(uBudget) * uint(share)) share *= 2;
    if (int(was.y) == 2 * share && all1 * 2u > uint(uBudget) * uint(share)) share *= 2;
    if (gl_GlobalInvocationID == uvec3(0)) tally[uTally].y = uint(share);
    return share;
}
)";
const char* kBounceHead = R"(
layout(rgba16f, binding = 0) uniform image3D uBounceOut;
layout(std430, binding = 5) buffer BounceJobs { uvec4 args; uvec4 count; uint jobs[]; };  // groups; sides (x)
uniform samplerCube uSky;
uniform int   uLevel, uMaxFrames, uHasSky, uPass, uShare, uMips, uFresh, uBuried, uDiag;
uniform uint  uTurn;
uniform ivec3 uFirst, uWasFirst;  // the level's lowest voxel in the world's count of them, now and before
uniform float uSkyLod, uSkyScale, uMaxRay, uMaxDistance, uScale;

uint seed;
float rnd() {
    seed = seed * 747796405u + 2891336453u;
    uint w = ((seed >> ((seed >> 28u) + 4u)) ^ seed) * 277803737u;
    return float((w >> 22u) ^ w) / 4294967296.0;
}
bool solid(ivec3 c) {
    return all(greaterThanEqual(c, ivec3(0))) && all(lessThan(c, ivec3(uVoxRes))) && texelFetch(uVoxMask, voxTexel(uLevel, c), 0).r != 0u;
}
)";
const char* kBounceSelect = R"(
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
struct Lamp { vec4 posRange; vec4 color; vec4 dirCone; vec4 extra; };
layout(std430, binding = 6) readonly buffer VoxH { Lamp hurried[]; };  // the lamps that have just changed
uniform int uHurried, uHurryEvery, uAskBuried;
uniform ivec3 uPartFirst, uPartPast;  // (uPass 2)
void main() {
    int   h = uVoxRes / 2;
    ivec3 b = ivec3(gl_GlobalInvocationID);
    if (any(greaterThanEqual(b, ivec3(h)))) return;
    ivec3 B  = (uFirst >> 1) + b;
    ivec3 at = ((B % h) + h) % h;
    if (uPass == 1) {  // the level has moved: the blocks that were not in it begin anew
        ivec3 was = B - (uWasFirst >> 1);
        if (any(lessThan(was, ivec3(0))) || any(greaterThanEqual(was, ivec3(h))))
            for (int side = 0; side < 6; ++side) imageStore(uBounceOut, ivec3(at.x + side * h, at.y, at.z + uLevel * h), vec4(0.0));
        return;
    }
    if (uPass == 2) {  // filled again there: what was inside a wall may be out of it now
        if (any(lessThan(b, uPartFirst)) || any(greaterThanEqual(b, uPartPast))) return;
        for (int side = 0; side < 6; ++side) {
            ivec3 of = ivec3(at.x + side * h, at.y, at.z + uLevel * h);
            if (imageLoad(uBounceOut, of).r < 0.0) imageStore(uBounceOut, of, vec4(0.0));
        }
        return;
    }
    // A share of the blocks in turn, spread evenly along any wall or floor; those with no light yet at
    // once (uFresh: the level has been filled since its last turn, there may be some).
    // Those near a lamp that has just changed every time, within a budget.
    bool turn = (at.x + 3 * at.y + 5 * at.z + int(uTurn)) % shareOf(uShare) == 0;
    bool mine = turn;
    vec3 mid  = uVoxLevel[uLevel].xyz + (vec3(2 * b) + 1.0) * uVoxLevel[uLevel].w;
    if (uHurried > 0 && (at.x + 3 * at.y + 5 * at.z + int(uTurn)) % hurryShare(uHurryEvery) == 0)
        for (int i = 0; i < uHurried && !turn; ++i) turn = distance(mid, hurried[i].posRange.xyz) < hurried[i].posRange.w;
    if (!turn && uFresh == 0) return;
    uint any8 = 0u;
    for (int i = 0; i < 8; ++i) any8 |= texelFetch(uVoxMask, voxTexel(uLevel, 2 * b + ivec3(i & 1, (i >> 1) & 1, i >> 2)), 0).r;
    if (any8 == 0u) return;
    // Well inside the next finer level its voxels are the finer one's mean (kDownSource): no rays.
    if (uLevel > 0 && uMips == 1) {
        vec3 lo = uVoxLevel[uLevel].xyz + vec3(2 * b) * uVoxLevel[uLevel].w, in0 = (lo - uVoxLevel[uLevel - 1].xyz) / uVoxLevel[uLevel - 1].w;
        if (all(greaterThanEqual(in0, vec3(16.0))) && all(lessThan(in0, vec3(float(uVoxRes) - 20.0)))) return;
    }
    for (int side = 0; side < 6; ++side) {
        if ((any8 & (1u << uint(side))) == 0u) continue;
        if (!turn) {  // (red below nought: inside a wall when last looked at, it has no light to wait for)
            vec4 has = imageLoad(uBounceOut, ivec3(at.x + side * h, at.y, at.z + uLevel * h));
            if (has.a != 0.0 || (has.r < 0.0 && uAskBuried == 0)) continue;
        }
        uint n = atomicAdd(count.x, 1u);
        if (n >= uint(jobs.length())) return;  // (no room: at its next turn)
        if (mine) atomicAdd(tally[uTally].x, 1u);
        else if (turn) atomicAdd(tally[uTally].z, 1u);
        jobs[n] = uint(b.x) | (uint(b.y) << 8u) | (uint(b.z) << 16u) | (uint(side) << 24u);
        atomicMax(args.x, n / 4u + 1u);
    }
}
)";
const char* kBounceSource = R"(
layout(local_size_x = 64) in;  // four sides, 16 rays each
shared vec3 sLight[64];
shared uint sBack[64];  // the ray came out through a surface's back
uniform int uShapesFirst;
// What comes along d to p: from what stands still where it is, from the rest where the voxels have it.
// (The shapes first: the march stops nowhere at what they hold, and went on through every wall behind it, voxel by voxel, to
// the end of the voxels.)
vec3 byShapes(vec3 p, vec3 d) {
    int   lv, shape;
    ivec3 cell;
    float th;
    float t     = closestStaticShape(p, d, uMaxDistance, shape);
    bool  other = voxMarchElse(p, d, 0.0, uShapesFirst == 1 ? t : uMaxDistance, lv, cell, th);
    if (other && th < t) return voxRadiance(lv, cell, d);
    if (shape < 0) return uHasSky == 1 ? textureLod(uSky, d, uSkyLod).rgb * uSkyScale : vec3(0.0);
    vec3 at = p + d * t, n = occNormal(uOccShapes[shape], at), l = vec3(0.0);
    voxBack = dot(n, d) > 0.0;
    if (!voxBack) voxHeldAt(at, n, l);
    return l;
}
void main() {
    uint n0 = gl_WorkGroupID.x * 4u + gl_LocalInvocationID.x / 16u;
    int  i  = int(gl_LocalInvocationID.x % 16u);
    sLight[gl_LocalInvocationID.x] = vec3(0.0);
    sBack[gl_LocalInvocationID.x]  = 0u;
    bool  here = n0 < min(count.x, uint(jobs.length()));
    uint  job  = here ? jobs[n0] : 0u;
    ivec3 b    = ivec3(job & 255u, (job >> 8u) & 255u, (job >> 16u) & 255u);
    int   side = int(job >> 24u), h = uVoxRes / 2;
    ivec3 at   = ((((uFirst >> 1) + b) % h) + h) % h;
    seed = uint(at.x) + 8192u * uint(at.y) + 67108864u * uint(at.z) + uint(side) * 1640531527u + uTurn * 2654435769u;
    rnd();
    float s = uVoxLevel[uLevel].w;
    // One of the voxels that have this side, those with nothing in front of it first.
    ivec3 step1 = ivec3(0);
    step1[side / 2] = (side & 1) == 1 ? 1 : -1;
    ivec3 cell   = ivec3(-1);
    float chosen = 0.0;
    for (int j = 0; j < 8; ++j) {
        ivec3 c = 2 * b + ivec3(j & 1, (j >> 1) & 1, j >> 2);
        if ((texelFetch(uVoxMask, voxTexel(uLevel, c), 0).r & (1u << uint(side))) == 0u) continue;
        float w = solid(c + step1) ? 1e-4 : 1.0;
        chosen += w;
        if (rnd() * chosen < w) cell = c;
    }
    here = here && cell.x >= 0;
    bool mixed = here && uBuried == 1 && (voxSides(uLevel, cell) & (262144u << uint(side))) != 0u, room = here;
    vec3 p, n;
    if (mixed && uDiag != 3) {
        cell = voxOfBlock(uLevel, 2 * b, side);
        room = voxAnchor(uLevel, cell, side, p, n);
        p    = uVoxLevel[uLevel].xyz + (p + n * 0.03) * s;
    } else if (here) {
        vec4 nd = texelFetch(uVoxNormal, voxSideTexel(uLevel, cell, side), 0);
        n  = normalize(nd.xyz * 2.0 - 1.0);
        p  = uVoxLevel[uLevel].xyz + (vec3(cell) + 0.5 + n * (nd.a * 2.0 - 1.0 + 0.03)) * s;
    }
    if (room) {
        vec3 u  = normalize(abs(n.y) < 0.9 ? cross(n, vec3(0.0, 1.0, 0.0)) : cross(n, vec3(1.0, 0.0, 0.0))), v = cross(n, u);
        seed += uint(i) * 2246822519u;
        rnd();
        // (4 x 4 cells of the half sphere, each as much of the light that falls; of each cell this block has a
        // quarter and its three neighbours in a square the others: what is read between the four is 8 x 8)
        ivec3 B = (uFirst >> 1) + b;
        int   part = ((B[(side / 2 + 1) % 3] & 1) + 2 * (B[(side / 2 + 2) % 3] & 1) + int(uTurn & 3u)) & 3;
        float r2 = (float(i % 4) + (float(part & 1) + rnd()) * 0.5) / 4.0, a = 6.2831853 * (float(i / 4) + (float(part >> 1) + rnd()) * 0.5) / 4.0;
        vec3  d  = normalize(sqrt(r2) * (cos(a) * u + sin(a) * v) + sqrt(1.0 - r2) * n);
        int   lv;
        ivec3 hc;
        float th;
        vec3  l;
        // (the voxel's own light, not the mean over the ray's cone: in a coarse voxel the top of a lamp is
        // averaged with the floor under it, and the floor then gives off the lamp's light over all its width)
        if (uOccluderCount > 0) l = byShapes(p, d);
        else if (voxMarchNear(p, d, 1.0e6, 0.0, uMaxDistance, lv, hc, th)) l = voxRadiance(lv, hc, d);
        else l = uHasSky == 1 ? textureLod(uSky, d, uSkyLod).rgb * uSkyScale : vec3(0.0);
        // Do not accumulate escaped light even if the other rays keep this block alive.
        if (uBuried == 1 && voxBack) l = vec3(0.0);
        float top = max(max(l.r, l.g), l.b);
        if (top > uMaxRay) l *= uMaxRay / top;
        if (!any(isnan(l)) && !any(isinf(l))) sLight[gl_LocalInvocationID.x] = l;
        sBack[gl_LocalInvocationID.x] = voxBack ? 1u : 0u;
    }
    memoryBarrierShared();
    barrier();
    if (i != 0 || !here) return;
    vec3 sum   = vec3(0.0);
    uint backs = 0u;
    for (uint j = 0u; j < 16u; ++j) sum += sLight[gl_LocalInvocationID.x + j], backs += sBack[gl_LocalInvocationID.x + j];
    ivec3 texel = ivec3(at.x + side * h, at.y, at.z + uLevel * h);
    vec4  was   = imageLoad(uBounceOut, texel);
    // (alpha: the times in the mean, below nought where the block holds more than one surface)
    // A voxel inside a wall (the floor under it, the faces of two boxes that touch): its rays leave
    // through the wall's back and find the sky, which a shut room then had along all its edges. It has
    // no light (what it had is from before the wall was there).
    if (uBuried == 1 && (backs >= (uDiag == 2 ? 16u : 12u) || !room)) {
        imageStore(uBounceOut, texel, vec4(-1.0, 0.0, 0.0, 0.0));
        return;
    }
    float kept  = min(abs(was.a), float(uMaxFrames - 1));
    // (SE_GI_BOUNCE_DIAG, for checks: 1 the mean over the rays that did not leave through a back; 2 a block is
    // emptied only when all 16 did; 3 never from the anchor; 4 never marked as holding two surfaces.)
    float over = uDiag == 1 && uBuried == 1 ? float(max(16u - backs, 1u)) : 16.0;
    imageStore(uBounceOut, texel, vec4(mix(was.rgb * uScale, sum / over, 1.0 / (kept + 1.0)), mixed && uDiag != 4 ? -kept - 1.0 : kept + 1.0));
}
)";

// That light where a voxel's side is (c: the voxel of level k, p: its centre): the four blocks round
// it in the side's own plane, each by how near. A block that holds more than one surface (alpha below
// nought) may have its light from past a wall: the voxels of other blocks leave it out, and those in
// it take, of the four, the ones whose place they see (voxOfBlock). None yet (the level has just come
// here): the next level's.
const char* kBounceReadGlsl = R"(
uniform sampler3D uBounce;
uniform int   uBounceOn;
uniform ivec4 uBounceFirst[4];
uniform float uBounceScale[4];
vec4 voxBlock(int q, ivec3 B, int side) {
    int   h   = uVoxRes / 2;
    ivec3 in1 = B - (uBounceFirst[q].xyz >> 1);
    if (any(lessThan(in1, ivec3(0))) || any(greaterThanEqual(in1, ivec3(h)))) return vec4(0.0);
    ivec3 at = ((B % h) + h) % h;
    return texelFetch(uBounce, ivec3(at.x + side * h, at.y, at.z + q * h), 0);
}
bool voxSees(int k, vec3 a, vec3 b) {  // (in voxels of the level)
    vec3  d = (b - a) * uVoxLevel[k].w;
    float l = length(d);
    int   lv;
    ivec3 hc;
    float th;
    voxBack = false;
    return l < 1e-3 || !(voxMarchNear(uVoxLevel[k].xyz + a * uVoxLevel[k].w, d / l, 1.0e6, 0.0, l, lv, hc, th) || voxBack);
}
vec3 voxBounce(int k, ivec3 c, vec3 p, int side) {
    if (uBounceOn == 0) return vec3(0.0);
    int axis = side / 2, u = (axis + 1) % 3, w = (axis + 2) % 3;
    for (int q = k; q < uVoxLevels; ++q) {
        vec3  g   = p / (2.0 * uVoxLevel[q].w);
        ivec3 own = ivec3(floor(g)), b = ivec3(floor(g - 0.5));
        vec3  f   = g - 0.5 - vec3(b), sum = vec3(0.0);
        vec4  v0  = voxBlock(q, own, side);
        bool  mixed = q == k && (voxSides(k, c) & (262144u << uint(side))) != 0u;
        if (v0.a < 0.0 && !mixed) continue;
        vec3  from, n;
        if (mixed && !voxAnchor(k, c, side, from, n)) return vec3(0.0);
        float all1 = 0.0;
        for (int i = 0; i < 4; ++i) {
            ivec3 B = own;
            B[u] = b[u] + (i & 1), B[w] = b[w] + (i >> 1);
            vec4 v = B == own ? v0 : voxBlock(q, B, side);
            if (v.a == 0.0 || (v.a < 0.0 && !mixed)) continue;
            float t = ((i & 1) == 1 ? f[u] : 1.0 - f[u]) * ((i >> 1) == 1 ? f[w] : 1.0 - f[w]);
            if (mixed) {
                ivec3 there = voxOfBlock(q, 2 * B - uBounceFirst[q].xyz, side);
                vec3  to, nTo;
                if (there.x < 0 || !voxAnchor(q, there, side, to, nTo)) continue;
                if (there != c && !voxSees(q, from + n * 0.1, to + nTo * 0.1)) continue;
                t = max(t, 0.01);
            }
            sum += t * v.rgb, all1 += t;
        }
        if (all1 > 1e-3) return sum / all1 * uBounceScale[q];
        if (mixed) return vec3(0.0);
    }
    return vec3(0.0);
}
)";

// Which voxels, and blocks of two voxels a side, hold more than one surface on a side (bits 12..17 and
// 18..23 of the mask): another surface across it in there (a wall on a floor: what is past it may be
// outside), or the same way at another depth (a ceiling and the lid above the roof). The finer level's
// blocks are this level's voxels where the two overlap. After each fill, the finest level first.
const char* kMixedSource = R"(
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(r32ui, binding = 0) uniform uimage3D uMask;
uniform sampler3D uVoxNormal;
uniform int uLevel;
uniform ivec3 uFirstBlock, uPastBlock;
uint maskAt(int k, ivec3 c) { return imageLoad(uMask, voxTexel(k, c)).r; }
void main() {
    ivec3 b = (uFirstBlock + ivec3(gl_GlobalInvocationID)) * 2;
    if (any(greaterThanEqual(b, uPastBlock * 2))) return;
    uint m[8], other[8], any8 = 0u;
    for (int i = 0; i < 8; ++i) m[i] = maskAt(uLevel, b + ivec3(i & 1, (i >> 1) & 1, i >> 2)), other[i] = m[i] & (1u << 30u), m[i] &= 4095u, any8 |= m[i];
    if (any8 == 0u) return;
    uint  own[8];
    uint  block = 0u, seen = 0u;
    vec3  n0[6], p0[6];  // each side's first surface in the block
    for (int i = 0; i < 8; ++i) {
        own[i] = 0u;
        if (m[i] == 0u) continue;
        ivec3 c = b + ivec3(i & 1, (i >> 1) & 1, i >> 2);
        if (uLevel > 0) {
            vec3  lo = uVoxLevel[uLevel].xyz + vec3(c) * uVoxLevel[uLevel].w;
            ivec3 g  = ivec3(floor((lo - uVoxLevel[uLevel - 1].xyz) / uVoxLevel[uLevel - 1].w + 0.5));
            if (all(greaterThanEqual(g, ivec3(0))) && all(lessThanEqual(g, ivec3(uVoxRes - 2))))
                for (int j = 0; j < 8; ++j) own[i] |= (maskAt(uLevel - 1, g + ivec3(j & 1, (j >> 1) & 1, j >> 2)) >> 18u) & 63u;
        }
        vec3 here[6];
        for (int side = 0; side < 6; ++side) {
            if ((m[i] & (1u << uint(side))) == 0u) continue;
            vec4 nd    = texelFetch(uVoxNormal, voxSideTexel(uLevel, c, side), 0);
            here[side] = normalize(nd.xyz * 2.0 - 1.0);
            vec3 p     = vec3(c - b) + 0.5 + here[side] * (nd.a * 2.0 - 1.0);
            if ((seen & (1u << uint(side))) == 0u) seen |= 1u << uint(side), n0[side] = here[side], p0[side] = p;
            else if (dot(here[side], n0[side]) < 0.8 || abs(dot(p - p0[side], n0[side])) > 0.4) block |= 1u << uint(side);
        }
        for (int side = 0; side < 6; ++side)
            for (int other = 0; other < 6; ++other)
                if ((m[i] & (1u << uint(side))) != 0u && (m[i] & (1u << uint(other))) != 0u && other / 2 != side / 2 && dot(here[side], here[other]) < 0.8)
                    own[i] |= 1u << uint(side);
        block |= own[i];
    }
    for (int side = 0; side < 6; ++side)
        for (int other = 0; other < 6; ++other)
            if ((seen & (1u << uint(side))) != 0u && (seen & (1u << uint(other))) != 0u && other / 2 != side / 2 && dot(n0[side], n0[other]) < 0.8) block |= 1u << uint(side);
    for (int i = 0; i < 8; ++i) {
        if (m[i] == 0u) continue;
        ivec3 c = b + ivec3(i & 1, (i >> 1) & 1, i >> 2);
        imageStore(uMask, voxTexel(uLevel, c), uvec4(m[i] | (own[i] << 12u) | (block << 18u) | other[i]));
    }
}
)";

const char* kClearSource = R"(
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(r32ui, binding = 0) uniform writeonly uimage3D uMask;
layout(r32ui, binding = 3) uniform writeonly uimage3D uGlow;
layout(r32ui, binding = 4) uniform writeonly uimage3D uLight;
layout(r32ui, binding = 5) uniform writeonly uimage3D uDirect;
uniform int   uLevel, uDark;  // uDark: the light too, that of the places which were there before
uniform ivec3 uFrom, uTo;
void main() {
    ivec3 c = uFrom + ivec3(gl_GlobalInvocationID);
    if (any(greaterThanEqual(c, uTo))) return;
    ivec3 at = voxTexel(uLevel, c);
    imageStore(uMask, at, uvec4(0u));
    imageStore(uGlow, at, uvec4(0u));
    for (int side = 0; side < 6 && uDark == 1; ++side) {
        imageStore(uLight, voxSideTexel(uLevel, c, side), uvec4(0u));
        imageStore(uDirect, voxSideTexel(uLevel, c, side), uvec4(0u));
    }
}
)";

// The triangles into the voxels. One thread a triangle: each voxel of the level its triangle overlaps
// (the separating axis test of Akenine-Moller) gets the sides the triangle faces (each axis its
// normal leans along by more than 0.2), its colour and normal on those sides, and its glow (the
// brightest a voxel is given, on the sides it is given for: the mask's bits 6 to 11. On all of them, the
// ceiling round a lamp against it glowed as the lamp as far as the voxel went). voxWrite: p0 to p2 in the world, nv a normal on the triangle's outer
// side.
const char* kVoxelWriteGlsl = R"(
layout(r32ui, binding = 0) uniform uimage3D uMask;
layout(rgba8, binding = 1) uniform writeonly image3D uAlbedo;
layout(rgba8, binding = 2) uniform writeonly image3D uNormal;
layout(r32ui, binding = 3) uniform uimage3D uGlow;
uniform int   uLevel;
uniform ivec3 uFrom, uTo;  // the voxels that are filled
uniform vec4  uBox;        // the level's lowest corner (m), its voxel's size (m)

bool apart(vec3 a, vec3 v0, vec3 v1, vec3 v2) {
    float p0 = dot(v0, a), p1 = dot(v1, a), p2 = dot(v2, a);
    float r  = 0.5 * (abs(a.x) + abs(a.y) + abs(a.z));
    return max(max(p0, p1), p2) < -r || min(min(p0, p1), p2) > r;
}
// The triangle (relative to a voxel's centre, in voxels) overlaps the voxel.
bool overlaps(vec3 v0, vec3 v1, vec3 v2) {
    vec3 e0 = v1 - v0, e1 = v2 - v1, e2 = v0 - v2;
    for (int i = 0; i < 3; ++i) {
        vec3 a = vec3(0.0);
        a[i]   = 1.0;
        if (apart(cross(a, e0), v0, v1, v2) || apart(cross(a, e1), v0, v1, v2) || apart(cross(a, e2), v0, v1, v2)) return false;
        if (apart(a, v0, v1, v2)) return false;
    }
    vec3 n = cross(e0, e1);
    return abs(dot(n, v0)) <= 0.5 * (abs(n.x) + abs(n.y) + abs(n.z));
}
void voxWrite(vec3 p0, vec3 p1, vec3 p2, vec3 nv, vec3 albedo, vec3 glow) {
    vec3  nf  = cross(p1 - p0, p2 - p0);
    float len = length(nf);
    if (len < 1e-12) return;
    nf /= len;
    if (dot(nf, nv) < 0.0) nf = -nf;
    uint sides = 0u;
    for (int a = 0; a < 3; ++a)
        if (nf[a] * nf[a] > 0.04) sides |= 1u << uint(2 * a + (nf[a] > 0.0 ? 1 : 0));
    // (A hair into the thing: a face just between two voxels is in the one that has the thing, with its other faces,
    // which way it looks or not. In the voxel before it nothing said where it ends: the side of a lit panel 4 cm thick
    // shone as wide as the voxel.)
    vec3  hair = uBox.xyz + nf * (1e-3 * uBox.w);
    vec3  g0 = (p0 - hair) / uBox.w, g1 = (p1 - hair) / uBox.w, g2 = (p2 - hair) / uBox.w;
    ivec3 lo = max(ivec3(floor(min(min(g0, g1), g2))), uFrom);
    // An edge exactly on the far boundary has zero area in the next voxel.
    // Keep a planar triangle in its own slice even on a grid plane.
    vec3 high = max(max(g0, g1), g2);
    ivec3 hi = min(max(ivec3(ceil(high)) - 1, ivec3(floor(min(min(g0, g1), g2)))), uTo - 1);
    if (any(greaterThan(lo, hi))) return;
    uint glowBits = dot(glow, glow) > 0.0 ? voxPack(glow) : 0u;
    uint other    = onShape(p0, p1, p2) ? 0u : 1u << 30u;
    for (int z = lo.z; z <= hi.z; ++z)
        for (int y = lo.y; y <= hi.y; ++y)
            for (int x = lo.x; x <= hi.x; ++x) {
                vec3 cc = vec3(x, y, z) + 0.5;
                if (!overlaps(g0 - cc, g1 - cc, g2 - cc)) continue;
                ivec3 at = voxTexel(uLevel, ivec3(x, y, z));
                // (alpha: how far the triangle's plane is from the voxel's centre along the normal, in
                // voxels, -1..1 as 0..1: where the surface is, for its light to be worked out there)
                vec4  nOut = vec4(nf * 0.5 + 0.5, clamp(dot(nf, g0 - cc) * 0.5 + 0.5, 0.0, 1.0));
                imageAtomicOr(uMask, at, (glowBits != 0u ? sides | (sides << 6u) : sides) | other);
                for (int side = 0; side < 6; ++side) {
                    if ((sides & (1u << uint(side))) == 0u) continue;
                    ivec3 as = at + ivec3(side * uVoxRes, 0, 0);
                    imageStore(uAlbedo, as, vec4(albedo, 1.0));
                    imageStore(uNormal, as, nOut);
                }
                if (glowBits != 0u) imageAtomicMax(uGlow, at, glowBits);
            }
}
)";

// The cluster geometry: one work group a cluster of one copy, with the material's mean colour.
const char* kVoxelizeHead = R"(
layout(local_size_x = 128) in;
struct Vtx { vec4 posU; vec4 normalV; vec4 tangent; };
struct Clu { vec4 bounds; vec4 lodBounds; vec4 groupLodBounds; vec2 errors; uint firstIndex; uint bits; };
struct Cpy { mat4 world; uvec4 mesh; vec4 sphere; };
layout(std430, binding = 0) readonly buffer VoxV { Vtx vtx[]; };
layout(std430, binding = 1) readonly buffer VoxI { uint idx[]; };
layout(std430, binding = 2) readonly buffer VoxC { Clu clu[]; };
layout(std430, binding = 3) readonly buffer VoxP { Cpy cpy[]; };
layout(std430, binding = 4) readonly buffer VoxW { uvec2 work[]; };
layout(std430, binding = 5) readonly buffer VoxM { vec4 mats[]; };
uniform int uWorkFirst, uWorkCount;
)";
const char* kVoxelizeMain = R"(
void main() {
    uint w = uint(uWorkFirst) + gl_WorkGroupID.x;
    if (w >= uint(uWorkCount)) return;
    uvec2 job = work[w];
    Clu   c   = clu[job.y];
    uint  t   = gl_LocalInvocationID.x;
    if (t >= (c.bits >> 24u)) return;
    Cpy  cp     = cpy[job.x];
    uint bucket = cp.mesh.w + (c.bits & 0xFFFFFu);
    vec4 albedo = mats[2u * bucket];
    if (albedo.a < 0.5) return;
    vec3 glow = mats[2u * bucket + 1u].rgb;
    uint i0 = idx[c.firstIndex + 3u * t], i1 = idx[c.firstIndex + 3u * t + 1u], i2 = idx[c.firstIndex + 3u * t + 2u];
    vec3 p0 = (cp.world * vec4(vtx[i0].posU.xyz, 1.0)).xyz;
    vec3 p1 = (cp.world * vec4(vtx[i1].posU.xyz, 1.0)).xyz;
    vec3 p2 = (cp.world * vec4(vtx[i2].posU.xyz, 1.0)).xyz;
    voxWrite(p0, p1, p2, mat3(cp.world) * (vtx[i0].normalV.xyz + vtx[i1].normalV.xyz + vtx[i2].normalV.xyz), albedo.rgb, glow);
}
)";

// A mesh that is not cluster geometry, from its own buffers: the vertices as floats (uStride each,
// the position first, the normal at uNormalAt), 32-bit indices; one colour and glow for all of it.
const char* kVoxelizePlainHead = R"(
layout(local_size_x = 128) in;
layout(std430, binding = 0) readonly buffer PlainV { float pv[]; };
layout(std430, binding = 1) readonly buffer PlainI { uint pidx[]; };
uniform int  uFirstTri, uTriCount, uStride, uNormalAt;
uniform mat4 uWorld, uNormalWorld;
uniform vec3 uColour, uGlowLight;
)";
const char* kVoxelizePlainMain = R"(
vec3 plainAt(uint i, int o) {
    uint b = i * uint(uStride) + uint(o);
    return vec3(pv[b], pv[b + 1u], pv[b + 2u]);
}
void main() {
    uint t = uint(uFirstTri) + gl_GlobalInvocationID.x;
    if (t >= uint(uTriCount)) return;
    uint i0 = pidx[3u * t], i1 = pidx[3u * t + 1u], i2 = pidx[3u * t + 2u];
    vec3 p0 = (uWorld * vec4(plainAt(i0, 0), 1.0)).xyz;
    vec3 p1 = (uWorld * vec4(plainAt(i1, 0), 1.0)).xyz;
    vec3 p2 = (uWorld * vec4(plainAt(i2, 0), 1.0)).xyz;
    vec3 nv = mat3(uNormalWorld) * (plainAt(i0, uNormalAt) + plainAt(i1, uNormalAt) + plainAt(i2, uNormalAt));
    voxWrite(p0, p1, p2, nv, uColour, uGlowLight);
}
)";

// Which blocks of 4 voxels of a level are lit: one in uLightShare, by turn, and those a lamp that
// changed reaches (uChangedCount of them, as they were and as they are, after the lamps; extra.x: the
// shadow rays are sent again too, extra.y: within a budget); of those,
// the ones with a surface in them. An invocation a block: most of a level is air.
const char* kShadeSelect = R"(
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
struct Lamp { vec4 posRange; vec4 color; vec4 dirCone; vec4 extra; };
layout(std430, binding = 6) readonly buffer VoxL { Lamp lamps[]; };
layout(std430, binding = 5) buffer VoxJ { uint groups[4]; uint jobs[]; };  // groups[3]: how many jobs
uniform int uLevel, uLampCount, uLightShare, uLightTurn, uChangedCount, uDirectShare, uDirectAll;
uniform ivec3 uMoved;  // the voxels the level has just gone: those that were not in it have no light yet
void main() {
    ivec3 wg = ivec3(gl_GlobalInvocationID);
    if (any(greaterThanEqual(wg * 4, ivec3(uVoxRes)))) return;
    int  turn  = wg.x + 3 * wg.y + 5 * wg.z + uLightTurn;
    int  share = uLightShare > 1 ? shareOf(uLightShare) : 1;
    bool mine  = turn % share == 0;
    bool again = uDirectAll == 1 || (mine && (turn / share) % uDirectShare == 0);  // (its shadow rays too)
    bool late  = false;
    ivec3 lowest = wg * 4 + uMoved;
    if (any(lessThan(lowest, ivec3(0))) || any(greaterThan(lowest, ivec3(uVoxRes - 4)))) again = true;
    if (!again && (!mine || uChangedCount > 0)) {
        vec3  mid = uVoxLevel[uLevel].xyz + (vec3(wg) * 4.0 + 2.0) * uVoxLevel[uLevel].w;
        float out0 = 3.5 * uVoxLevel[uLevel].w;  // (the block's corner)
        bool  now = false, waited = false, turnNow = turn % hurryShare(1) == 0;
        for (int i = uLampCount; i < uLampCount + uChangedCount && !again; ++i) {
            bool budget = lamps[i].extra.y > 0.5;
            if (budget && !turnNow) continue;
            vec3  to  = mid - lamps[i].posRange.xyz;
            float far = length(to);
            bool  hit = far < lamps[i].posRange.w + out0;
            if (hit && lamps[i].dirCone.w > 0.5) {  // (its cone, against the ball round the block)
                float cosA = lamps[i].dirCone.w - 2.0, sinA = sqrt(max(1.0 - cosA * cosA, 0.0)), ahead = dot(to, lamps[i].dirCone.xyz);
                hit = far < out0 || cosA * sqrt(max(far * far - ahead * ahead, 0.0)) - ahead * sinA < out0;
            }
            if (!hit) continue;
            again = lamps[i].extra.x > 0.5;
            if (budget) waited = true;
            else now = true;
        }
        if (!now && !waited && !mine) return;
        late = !mine && !now;
    }
    uint sides[64], count = 0u;
    for (int i = 0; i < 64; ++i) {
        ivec3 c  = wg * 4 + ivec3(i & 3, (i >> 2) & 3, i >> 4);
        sides[i] = any(greaterThanEqual(c, ivec3(uVoxRes))) ? 0u : texelFetch(uVoxMask, voxTexel(uLevel, c), 0).r & 63u;
        count += uint(bitCount(sides[i]));
    }
    if (count == 0u) return;
    if (mine) atomicAdd(tally[uTally].x, 1u);
    if (late) atomicAdd(tally[uTally].z, 1u);
    uint at = atomicAdd(groups[3], count), end = min(at + count, uint(jobs.length()));
    atomicMax(groups[0], (end + 63u) / 64u);
    for (int side = 0; side < 6; ++side)
        for (int i = 0; i < 64; ++i) {
            if ((sides[i] >> uint(side) & 1u) == 0u || at >= end) continue;
            uvec3 c    = uvec3(wg * 4 + ivec3(i & 3, (i >> 2) & 3, i >> 4));
            jobs[at++] = c.x | c.y << 8u | c.z << 16u | uint(side) << 24u | (again ? 1u << 27u : 0u);
        }
}
)";

// Each side of each voxel of a level: the sun and the lamps on it (as point_lights.glsl falls
// them off), each seen or not by a ray through the voxels from a voxel out along its normal, sent
// back by a matt surface (colour / pi), and the light that comes from all round (kBounceSource), plus
// the voxel's glow.
const char* kShadeSource = R"(
layout(local_size_x = 64) in;
layout(r32ui, binding = 0) uniform uimage3D uDirect;  // what the sun and the lamps light of each side, kept (at the exposure uKept has it)
layout(rgba8, binding = 1) uniform readonly image3D uAlbedo;
layout(rgba8, binding = 2) uniform readonly image3D uNormal;
layout(r32ui, binding = 3) uniform readonly uimage3D uGlow;
layout(r32ui, binding = 4) uniform writeonly uimage3D uOut;
struct Lamp { vec4 posRange; vec4 color; vec4 dirCone; vec4 extra; };
layout(std430, binding = 6) readonly buffer VoxL { Lamp lamps[]; };
uniform int   uLevel, uLampCount, uStanding, uAtSurface;  // (from uStanding on, lamps on the move: not in uDirect)
uniform vec3  uSunDir, uSunLight;
uniform float uPre, uKept;
// The sides to light, a thread each (kShadeSelect): with a block a group, most threads had no surface and
// the group waited for the voxel with the most sides.
layout(std430, binding = 5) readonly buffer VoxJ { uint groups[4]; uint jobs[]; };
// The sun through glass (sun_shadow.glsl SunThroughGlass, the same maps).
uniform int            uSunGlassOn;
uniform sampler2DArray uSunGlassColour, uSunGlassDepth;
uniform mat4           uSunGlassMatrix[4];

vec3 sunGlass(vec3 p) {
    if (uSunGlassOn != 1) return vec3(1.0);
    vec2 size = vec2(textureSize(uSunGlassColour, 0).xy);
    for (int k = 0; k < 4; ++k) {
        vec4 clip = uSunGlassMatrix[k] * vec4(p, 1.0);
        vec3 uvz  = clip.xyz / clip.w * 0.5 + 0.5;
        if (uvz.z <= 0.0 || uvz.z >= 1.0 || any(lessThan(uvz.xy, 1.0 / size)) || any(greaterThan(uvz.xy, vec2(1.0) - 1.0 / size))) continue;
        vec4 d = textureGather(uSunGlassDepth, vec3(uvz.xy, float(k)), 0);
        if (uvz.z <= min(min(d.x, d.y), min(d.z, d.w))) return vec3(1.0);
        return textureLod(uSunGlassColour, vec3(uvz.xy, float(k)), 0.0).rgb;
    }
    return vec3(1.0);
}

// A lamp's light profile, as light_profile.glsl draws it (SceneRenderer::SetLightProfile).
layout(binding = 40) uniform sampler2DArray uLightProfiles;
float lightProfile(float layer, vec3 axis, vec3 fromLight) {
    float c    = clamp(dot(axis, fromLight), -1.0, 1.0);
    vec3  side = cross(vec3(0.0, 1.0, 0.0), axis);
    side       = dot(side, side) > 1e-6 ? normalize(side) : vec3(1.0, 0.0, 0.0);
    vec3  up   = cross(axis, side);
    float x = dot(fromLight, side), y = dot(fromLight, up);
    float turn = abs(x) + abs(y) > 1e-7 ? atan(y, x) : 0.0;
    return textureLod(uLightProfiles, vec3(acos(c) / 3.14159265, turn / 6.2831853 + 0.5, layer), 0.0).r;
}

float cone(int i, vec3 fromLight) {
    float w = lamps[i].dirCone.w;
    if (w < 0.5) return 1.0;
    float c        = dot(lamps[i].dirCone.xyz, fromLight);
    float cosOuter = w - 2.0;
    if (lamps[i].extra.z > 3.5) return c >= cosOuter ? lightProfile(lamps[i].extra.z - 4.0, lamps[i].dirCone.xyz, fromLight) : 0.0;  // (as spotCone)
    float cosInner = mix(cosOuter, 1.0, 0.45);
    float t        = clamp((c - cosOuter) / max(cosInner - cosOuter, 1e-4), 0.0, 1.0);
    float s        = t * t * (3.0 - 2.0 * t);
    float kind     = lamps[i].extra.z;
    if (kind > 1.5) {
        float cosCore = lamps[i].extra.w - 2.0;
        float cosHot  = mix(cosCore, 1.0, 0.45);
        float u       = clamp((c - cosCore) / max(cosHot - cosCore, 1e-4), 0.0, 1.0);
        s             = mix(s * (kind - 2.0), 1.0, u * u * (3.0 - 2.0 * u));
    }
    return s;
}
// How much of a voxel's side the sun reaches: four places on its surface, each by a ray that only the
// surfaces themselves stop. By one ray from the voxel's middle that any filled voxel stopped, the sun
// through a hole of 2.5 m fell on a patch a voxel narrower each way, and what the room had from it in
// bounces was a third short. A place behind another of the voxel's surfaces (the floor under a wall)
// does not count.
uniform int uSunWhole;
vec3 arriving(ivec3 c, vec3 centre, vec3 surf, vec3 n, int side) {
#ifdef SE_ARRIVING
    if (uBounceOn == 0) return vec3(0.0);
    vec4  told = voxArriving(surf, n);
    float sure = smoothstep(0.0, 0.5, told.a);
    if (sure >= 1.0) return told.rgb * uArrivingScale;
    return mix(voxBounce(uLevel, c, centre, side), told.rgb * uArrivingScale, sure);
#else
    return voxBounce(uLevel, c, centre, side);
#endif
}
float sunOpen(vec3 surf, vec3 n, int side, float s) {
    vec3 u = vec3(0.0), v = vec3(0.0);
    u[(side / 2 + 1) % 3] = 1.0, v[(side / 2 + 2) % 3] = 1.0;
    u = normalize(u - n * dot(u, n)), v = normalize(v - n * dot(v, n));
    float seen = 0.0, all1 = 0.0;
    for (int i = 0; i < 4; ++i) {
        if (i == 2 && all1 > 1.5 && (seen < 0.5 || seen > 1.5)) break;  // (two across from each other agree: all four do)
        vec3  o = surf + (u * ((i & 1) == 1 ? 0.25 : -0.25) + v * (i == 1 || i == 2 ? 0.25 : -0.25) + n * 0.03) * s;
        int   lv;
        ivec3 hc;
        float th;
        voxBack = false;
        bool stopped = voxMarchNear(o, uSunDir, 1.0e6, 0.0, 1.0e4, lv, hc, th);
        if (voxBack) continue;
        all1 += 1.0;
        if (!stopped) seen += 1.0;
    }
    return seen / max(all1, 1.0);
}
// The light of the lamps from first on, short of past, each with its shadow.
vec3 lampsLight(int first, int past, vec3 from, vec3 surf, vec3 n, float s) {
    vec3  e = vec3(0.0);
    int   lv;
    ivec3 hc;
    float th;
    for (int i = first; i < past; ++i) {
        vec3  toL = lamps[i].posRange.xyz - surf;
        float d2  = dot(toL, toL), r = lamps[i].posRange.w;
        if (d2 >= r * r || abs(lamps[i].extra.z - 1.0) < 0.5) continue;  // out of reach, or a bounce's own light
        vec3  l  = toL * inversesqrt(max(d2, 1e-6));
        float ln = dot(n, l);
        if (ln <= 0.0) continue;
        float f   = d2 / (r * r);
        float win = clamp(1.0 - f * f, 0.0, 1.0);
        vec3  add = lamps[i].color.rgb * (lamps[i].color.w * cone(i, -l) * win * win / max(d2, 0.04) * ln);
        if (max(max(add.r, add.g), add.b) < 1e-5) continue;
        vec3  ray  = lamps[i].posRange.xyz - from;
        float dist = length(ray);
        // (The march stops short of the lamp, by its fitting and the voxels that fitting lies
        // in, as far as a voxel's corner: what holds the bulb is not its shadow.)
        if (dist > 1e-3 && voxMarch(from, ray / dist, 0.0, dist - (0.3 + 1.75 * s), lv, hc, th)) continue;
        e += add;
    }
    return e;
}
// The sun's and the lamps' light on a place of a voxel's side, each with its shadow.
vec3 directLight(vec3 centre, vec3 surf, vec3 n, int side, float s) {
    vec3  from = centre + n * s;  // out of its own voxel (the shadows' rays: the voxels are cubes)
    vec3  e    = vec3(0.0);
    int   lv;
    ivec3 hc;
    float th;
    float nl = dot(n, uSunDir);
    if (dot(uSunLight, uSunLight) > 0.0 && nl > 0.0) {
        float open = uSunWhole == 1 ? (voxMarch(from, uSunDir, 0.0, 1.0e4, lv, hc, th) ? 0.0 : 1.0) : sunOpen(surf, n, side, s);
        if (open > 0.0) e += uSunLight * nl * open * sunGlass(surf + n * 0.05);
    }
    return e + lampsLight(0, uStanding, from, surf, n, s);
}
void main() {
    if (gl_GlobalInvocationID.x >= min(groups[3], uint(jobs.length()))) return;
    uint  job   = jobs[gl_GlobalInvocationID.x];
    bool  again = (job >> 27u & 1u) != 0u;
    int   side  = int(job >> 24u & 7u);
    ivec3 c     = ivec3(job & 255u, job >> 8u & 255u, job >> 16u & 255u);
    uint  m     = texelFetch(uVoxMask, voxTexel(uLevel, c), 0).r;
    float s      = uVoxLevel[uLevel].w;
    vec3  centre = uVoxLevel[uLevel].xyz + (vec3(c) + 0.5) * s;
    vec3  glow   = voxUnpack(imageLoad(uGlow, voxTexel(uLevel, c)).r) * uPre;
    ivec3 at     = voxSideTexel(uLevel, c, side);
    vec3  albedo = imageLoad(uAlbedo, at).rgb;
    vec4  nd     = imageLoad(uNormal, at);
    vec3  n      = normalize(nd.xyz * 2.0 - 1.0);
    // Where the surface is in the voxel: the light is worked out there, as Lumen lights each
    // texel of its surface cache at the texel's own place (with a voxel 2 m wide its centre is
    // up to 1.7 m from the surface, and a lamp 3 m off lit it as if at half or twice the distance).
    vec3  surf   = uAtSurface == 1 ? centre + n * ((nd.a * 2.0 - 1.0) * s) : centre;
    vec3  direct;
    if (again) {
        direct = albedo * (1.0 / 3.14159265) * directLight(centre, surf, n, side, s);
        imageStore(uDirect, at, uvec4(voxPack(direct * uKept)));
    } else {
        direct = voxUnpack(imageLoad(uDirect, at).r) / uKept;
    }
    if (uStanding < uLampCount) direct += albedo * (1.0 / 3.14159265) * lampsLight(uStanding, uLampCount, centre + n * s, surf, n, s);
    // (No surface sends back more than 0.95 of what comes round again: in a closed white room the
    // light would grow without end.)
    imageStore(uOut, at, uvec4(voxPack(direct + min(albedo, vec3(0.95)) * arriving(c, centre, surf, n, side) +
                                     ((m & (64u << uint(side))) != 0u ? glow : vec3(0.0)))));
}
)";

// Each voxel of a level that lies inside the next finer one: each of its sides the mean of that side
// over the eight finer voxels it holds that have it (a mip of the finer level's light).
const char* kDownSource = R"(
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(r32ui, binding = 4) uniform uimage3D uLight;
uniform int uLevel;  // the coarser level
void main() {
    ivec3 c = ivec3(gl_GlobalInvocationID);
    if (any(greaterThanEqual(c, ivec3(uVoxRes)))) return;
    int  k = uLevel - 1;
    uint m = texelFetch(uVoxMask, voxTexel(uLevel, c), 0).r;
    if (m == 0u) return;
    vec3  lo = uVoxLevel[uLevel].xyz + vec3(c) * uVoxLevel[uLevel].w;
    ivec3 g  = ivec3(floor((lo - uVoxLevel[k].xyz) / uVoxLevel[k].w + 0.5));
    if (any(lessThan(g, ivec3(0))) || any(greaterThan(g, ivec3(uVoxRes - 2)))) return;
    uint fm[8];
    for (int i = 0; i < 8; ++i) {
        ivec3 f = g + ivec3(i & 1, (i >> 1) & 1, i >> 2);
        fm[i]   = texelFetch(uVoxMask, voxTexel(k, f), 0).r;
    }
    for (int side = 0; side < 6; ++side) {
        if ((m & (1u << uint(side))) == 0u) continue;
        vec3  sum = vec3(0.0);
        float n   = 0.0;
        for (int i = 0; i < 8; ++i) {
            if ((fm[i] & (1u << uint(side))) == 0u) continue;
            ivec3 f = g + ivec3(i & 1, (i >> 1) & 1, i >> 2);
            sum += voxUnpack(imageLoad(uLight, voxSideTexel(k, f, side)).r);
            n += 1.0;
        }
        if (n > 0.0) imageStore(uLight, voxSideTexel(uLevel, c, side), uvec4(voxPack(sum / n)));
    }
}
)";

// A material's mean colour and glow: its maps' last level (the mean of the picture).
const char* kMeanSource = R"(
layout(local_size_x = 1) in;
layout(std430, binding = 5) buffer VoxM { vec4 mats[]; };
uniform sampler2D uMap, uGlowMap;
uniform int  uIndex, uHasMap, uHasGlowMap;
uniform vec3 uTint;
void main() {
    if (uHasMap == 1) mats[2 * uIndex].rgb = pow(max(textureLod(uMap, vec2(0.5), 20.0).rgb, vec3(0.0)), vec3(2.2)) * uTint;
    if (uHasGlowMap == 1) mats[2 * uIndex + 1].rgb *= pow(max(textureLod(uGlowMap, vec2(0.5), 20.0).rgb, vec3(0.0)), vec3(2.2));
}
)";

// Each empty voxel's distance to the nearest that is not, in voxels and by the largest of the three
// axes' (Chebyshev), at most uCap: along one axis a pass, each the least over its neighbours of the
// greater of their distance and how far off they are (the first pass from the mask: 0 where a voxel
// is not empty). Every voxel nearer than that on all three axes is then empty.
const char* kDistanceSource = R"(
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
uniform usampler3D uFrom;
layout(r8ui, binding = 0) uniform writeonly uimage3D uTo;
uniform int   uLevel, uAxis, uCap, uFromMask, uToLevel;
uniform ivec3 uFirst, uPast;  // the voxels it is worked out for
void main() {
    ivec3 c = uFirst + ivec3(gl_GlobalInvocationID);
    if (any(greaterThanEqual(c, uPast))) return;
    ivec3 ax   = ivec3(uAxis == 0 ? 1 : 0, uAxis == 1 ? 1 : 0, uAxis == 2 ? 1 : 0);
    int   best = uCap;
    for (int a = 0; a <= uCap && a < best; ++a) {
        for (int side = -1; side <= 1; side += 2) {
            ivec3 p = c + ax * (a * side);
            if (any(lessThan(p, ivec3(0))) || any(greaterThanEqual(p, ivec3(uVoxRes)))) continue;
            int v = uFromMask == 1 ? (texelFetch(uFrom, voxTexel(uLevel, p), 0).r != 0u ? 0 : uCap) : int(texelFetch(uFrom, p, 0).r);
            best  = min(best, max(v, a));
        }
    }
    imageStore(uTo, uToLevel == 1 ? voxTexel(uLevel, c) : c, uvec4(uint(best)));
}
)";

std::shared_ptr<ComputeShader> Make(const std::string& body, const char* name) {
    auto shader = std::make_shared<ComputeShader>();
    if (!shader->LoadFromSource("#version 430 core\n" + body)) {
        SE_LOG_ERROR("[voxel lighting] the {} shader did not build", name);
        return nullptr;
    }
    shader->SetLabel(std::string("voxel lighting: ") + name);
    return shader;
}

uint32_t Make3D(GLenum format, int w, int h, int d) {
    uint32_t tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_3D, tex);
    glTexStorage3D(GL_TEXTURE_3D, 1, format, w, h, d);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_3D, 0);
    return tex;
}

void Store(uint32_t& buf, size_t& capacity, const void* data, size_t bytes) {
    if (!buf) glGenBuffers(1, &buf);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buf);
    if (bytes > capacity || capacity == 0) {
        capacity = std::max<size_t>(bytes, 256);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(capacity), nullptr, GL_DYNAMIC_DRAW);
    }
    if (bytes > 0 && data) glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(bytes), data);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
}

}  // namespace

const char* VoxelLighting::TraceGlsl() { return TraceSource().c_str(); }
const char* VoxelLighting::MarchGlsl() { return kMarchGlsl; }
const char* VoxelLighting::NearGlsl() { return NearSource().c_str(); }

const std::string& VoxelLighting::ShapesGlsl() { return ShapesSource(); }

void VoxelLighting::SetShapes(const Shapes& shapes) {
    const bool same = shapes.Stamp == shapes_.Stamp && shapes.Count == shapes_.Count;
    shapes_ = shapes;
    if (same) return;
    for (bool& a : again_) a = true;
    for (bool& k : knownStale_) k = false;
}

void VoxelLighting::BindTree(ComputeShader& shader, const Shapes& shapes) {
    shader.SetInt("uOccluderCount", shapes.Count);
    shader.SetInt("uOccGlowing", 1);
    if (shapes.Count <= 0) return;
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, shapes.Nodes);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 12, shapes.Items);
}

VoxelLighting::VoxelLighting() = default;
VoxelLighting::~VoxelLighting() { Shutdown(); }

bool VoxelLighting::Init(const VoxelLightingConfig& config) {
    Shutdown();
    config_        = config;
    config_.Levels = std::clamp(config_.Levels, 1, kMaxLevels);
    config_.Resolution = std::max(8, config_.Resolution / 4 * 4);
    clear_    = Make(std::string(kMarchGlsl) + kClearSource, "clear");
    voxelize_ = Make(std::string(kMarchGlsl) + kVoxelizeHead + TreeSource() + kKnownGlsl + kVoxelWriteGlsl + kVoxelizeMain, "voxelize");
    voxelizePlain_ = Make(std::string(kMarchGlsl) + kVoxelizePlainHead + TreeSource() + kKnownGlsl + kVoxelWriteGlsl + kVoxelizePlainMain, "voxelize plain meshes");
    shade_    = MakeShade();
    lightSelect_ = Make(std::string(kMarchGlsl) + kShareGlsl + kShadeSelect, "light's list");
    select_   = Make(kMarchGlsl + std::string(kShareGlsl) + kBounceHead + kBounceSelect, "bounced light's list");
    bounce_   = Make(TraceSource() + NearSource() + ShapesSource() + kAnchorGlsl + kBounceHead + kBounceSource, "bounced light");
    down_     = Make(std::string(kMarchGlsl) + kDownSource, "light mips");
    mean_     = Make(kMeanSource, "material");
    distance_ = Make(std::string(kMarchGlsl) + kDistanceSource, "empty distance");
    mixed_    = Make(std::string(kMarchGlsl) + kMixedSource, "mixed voxels");
    if (!mixed_ || !clear_ || !voxelize_ || !shade_ || !lightSelect_ || !down_ || !mean_ || !select_ || !bounce_ || !distance_) return false;
    const int r = config_.Resolution, l = config_.Levels;
    mask_   = Make3D(GL_R32UI, r, r, r * l);
    glow_   = Make3D(GL_R32UI, r, r, r * l);
    albedo_ = Make3D(GL_RGBA8, r * 6, r, r * l);
    normal_ = Make3D(GL_RGBA8, r * 6, r, r * l);
    light_  = Make3D(GL_R32UI, r * 6, r, r * l);
    direct_ = Make3D(GL_R32UI, r * 6, r, r * l);
    for (LitBy& lit : litBy_) lit = {};
    bounceTex_ = Make3D(GL_RGBA16F, r / 2 * 6, r / 2, r / 2 * l);
    dist_       = Make3D(GL_R8UI, r, r, r * l);
    distWork_[0] = Make3D(GL_R8UI, r, r, r);
    distWork_[1] = Make3D(GL_R8UI, r, r, r);
    for (bool& f : filled_) f = false;
    for (bool& f : bounceKnown_) f = false;
    for (bool& a : again_) a = false;
    nextBounce_ = 0, bounceTurn_ = 0;
    hurried_.clear(), noted_.clear(), parts_.clear(), plainIn_.clear();
    plainSignature_ = 0, plainAge_ = 1000;
    nextLight_ = fills_ = 0;
    ready_     = true;
    return true;
}

void VoxelLighting::Shutdown() {
    for (uint32_t* t : {&mask_, &glow_, &albedo_, &normal_, &light_, &direct_, &bounceTex_, &dist_, &distWork_[0], &distWork_[1]})
        if (*t) glDeleteTextures(1, t), *t = 0;
    for (uint32_t* b : {&workBuf_, &matBuf_, &lampBuf_, &meanBuf_, &jobBuf_, &lightJobBuf_, &hurryBuf_, &tallyBuf_})
        if (*b) glDeleteBuffers(1, b), *b = 0;
    workCapacity_ = lampCapacity_ = matCount_ = 0;
    clear_.reset(), voxelize_.reset(), voxelizePlain_.reset(), shade_.reset(), lightSelect_.reset(), down_.reset(), mean_.reset(), select_.reset(), bounce_.reset(), distance_.reset(), mixed_.reset();
    means_.clear();
    ready_ = false;
}

int VoxelLighting::LevelAt(const glm::vec3& p) const {
    for (int k = 0; k < config_.Levels; ++k) {
        const glm::vec3 g = (p - lowest_[k]) / VoxelSize(k);
        if (filled_[k] && glm::all(glm::greaterThanEqual(g, glm::vec3(1.0f))) && glm::all(glm::lessThan(g, glm::vec3(static_cast<float>(config_.Resolution) - 1.0f))))
            return k;
    }
    return -1;
}

void VoxelLighting::Materials(ClusterRenderer& clusters) {
    const size_t count = clusters.BucketCount();
    std::vector<glm::vec4> mats(count * 2, glm::vec4(0.5f, 0.5f, 0.5f, 1.0f));
    for (size_t b = 0; b < count; ++b) {
        const ClusterRenderer::Bucket& bucket = clusters.GetBucket(static_cast<int>(b));
        glm::vec4& albedo = mats[b * 2];
        glm::vec4& glow   = mats[b * 2 + 1];
        glow              = glm::vec4(bucket.Emissive * bucket.EmissiveFactor, 0.0f);
        if (const auto& look = bucket.Look) {
            // (As model.frag reads it: the map alone where there is one, else the colour.)
            albedo = glm::vec4(glm::length(glm::vec3(look->BaseColor)) < 0.01f ? glm::vec3(0.5f) : glm::vec3(look->BaseColor), look->Glass > 0.0f ? 0.0f : 1.0f);
            glow   = glm::vec4(look->EmissiveColor, 0.0f);
        }
    }
    size_t capacity = 0;
    if (matBuf_) glDeleteBuffers(1, &matBuf_), matBuf_ = 0;
    Store(matBuf_, capacity, mats.data(), mats.size() * sizeof(glm::vec4));
    mean_->Bind();
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, matBuf_);
    mean_->SetInt("uMap", 0);
    mean_->SetInt("uGlowMap", 1);
    for (size_t b = 0; b < count; ++b) {
        const auto& look = clusters.GetBucket(static_cast<int>(b)).Look;
        if (!look) continue;
        const bool map = look->Albedo && look->Albedo->GetId() != 0, glowMap = look->Emissive && look->Emissive->GetId() != 0 && glm::length(look->EmissiveColor) > 0.0f;
        if (!map && !glowMap) continue;
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, map ? look->Albedo->GetId() : 0);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, glowMap ? look->Emissive->GetId() : 0);
        mean_->SetInt("uIndex", static_cast<int>(b));
        mean_->SetVec3("uTint", look->Tint);
        mean_->SetInt("uHasMap", map ? 1 : 0);
        mean_->SetInt("uHasGlowMap", glowMap ? 1 : 0);
        mean_->Dispatch(1, 1, 1);
    }
    glActiveTexture(GL_TEXTURE0);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    matCount_ = count;
}

void VoxelLighting::BindTexels(ComputeShader& shader) const {
    const int r = config_.Resolution;
    shader.SetInt("uVoxRes", r);
    for (int k = 0; k < config_.Levels; ++k) {
        const glm::ivec3 turn = ((centre_[k] - r / 2) % r + r) % r;
        glUniform3i(glGetUniformLocation(shader.GetID(), ("uVoxTurn[" + std::to_string(k) + "]").c_str()), turn.x, turn.y, turn.z);
    }
}

void VoxelLighting::FillFrom(ComputeShader& shader, const glm::ivec3& from, const glm::ivec3& to) const {
    BindTexels(shader);
    glUniform3i(glGetUniformLocation(shader.GetID(), "uFrom"), from.x, from.y, from.z);
    glUniform3i(glGetUniformLocation(shader.GetID(), "uTo"), to.x, to.y, to.z);
}

// A number asked for by a SE_GI_ switch, read once by its owner; fallback where it is not set.
static int NumberAsked(const char* name, int fallback) {
    const char* v = std::getenv(name);
    return v && v[0] ? std::atoi(v) : fallback;
}

void VoxelLighting::FillPart(ClusterRenderer& clusters, int level, const Box& part) {
    const glm::vec3  lo = lowest_[level];
    const float      s  = VoxelSize(level);
    const glm::ivec3 whole(config_.Resolution);
    // (Whole voxels: each one touched is cleared and filled again.)
    const glm::ivec3 from = glm::clamp(glm::ivec3(glm::floor((part.lo - lo) / s)), glm::ivec3(0), whole);
    const glm::ivec3 to   = glm::clamp(glm::ivec3(glm::ceil((part.hi - lo) / s)), glm::ivec3(0), whole);
    if (glm::any(glm::lessThanEqual(to, from))) return;
    FillVoxels(clusters, level, from, to, false);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    BuildDistance(level, from, to);
    AskAgain(level, from / 2, (to + 1) / 2);
}

// m round what moves or was filled again: as far as its shadow is followed at once (further off, within DirectShare turns).
constexpr float kShadowReach = 3.0f;

// What has come or gone among the plain meshes since the last fill, each a part to fill again. False where that is too
// much, or not known: the levels whole. (SE_GI_PLAIN_PARTS=0: always, as before, for checks.)
bool VoxelLighting::RefreshPlain(const glm::vec3& eye) {
    static const bool parts   = NumberAsked("SE_GI_PLAIN_PARTS", 1) != 0;
    constexpr size_t  kMost   = 96;
    constexpr float   kWidest = 12.0f;  // m, the radius of a mesh filled by itself
    std::vector<glm::vec4> other;
    const auto away = [&](const glm::vec4& s) { return glm::distance(glm::vec3(s), eye) - s.w; };
    const auto note = [&](const glm::vec4& s) {
        if (std::find(other.begin(), other.end(), s) == other.end()) other.push_back(s);  // (the parts of one tree have its sphere)
    };
    for (auto& [id, in] : plainIn_) in.Here = false;
    if (plain_)
        for (const PlainMesh& m : *plain_) {
            const auto [in, fresh] = plainIn_.try_emplace(m.Id, PlainIn{m.Sphere});
            // (One that comes back may be missing from the voxels a level has gone into meanwhile.)
            if (fresh || (in->second.Gone >= 0 && in->second.Gone != fills_)) note(m.Sphere);
            in->second.Here = true, in->second.Gone = -1;
        }
    std::erase_if(plainIn_, [&](auto& entry) {
        PlainIn& in = entry.second;
        if (in.Here) return false;
        // (Far off a tree is a picture of itself from here on: it stands where it stood, and the voxels keep it.)
        const bool stays = parts && in.Sphere.w >= 0.0f && away(in.Sphere) > kPartNear;
        if (stays && in.Gone < 0) in.Gone = fills_;
        if (!stays) note(in.Sphere);
        return !stays;
    });
    if (!parts || !filled_[0]) return false;
    if (std::any_of(other.begin(), other.end(), [](const glm::vec4& s) { return s.w < 0.0f; })) return false;
    if (other.size() > kMost || std::any_of(other.begin(), other.end(), [](const glm::vec4& s) { return s.w > kWidest; })) {
        // (Filled whole, and lit again only near what changed, unless that is nearly everywhere.)
        constexpr size_t kMostStale = 32;
        if (other.size() > kMostStale) return false;
        for (const glm::vec4& s : other) Stale(glm::vec3(s), s.w + kShadowReach);
        for (int k = 0; k < kMaxLevels; ++k) knownStale_[k] = knownStale_[k] || !again_[k];
        return false;
    }
    std::sort(other.begin(), other.end(), [&](const glm::vec4& a, const glm::vec4& b) { return away(a) < away(b); });
    if (!other.empty() && away(other.front()) < kPartNear) still_ = 0;  // (a door that opened: the light behind it is waited for)
    for (const glm::vec4& s : other) parts_.push_back({glm::vec3(s) - s.w, glm::vec3(s) + s.w});
    return true;
}

// Some of those parts at each update: two while the first is near or many wait, else one every other update.
void VoxelLighting::NextParts(const glm::vec3& eye) {
    constexpr size_t kMany = 48;
    if (parts_.empty()) return;
    const bool   hurry = parts_.size() > kMany || glm::distance(glm::clamp(eye, parts_.front().lo, parts_.front().hi), eye) < kPartNear;
    const size_t count = std::min(hurry ? size_t{2} : static_cast<size_t>(plainAge_ & 1), parts_.size());
    for (size_t i = 0; i < count; ++i) Refresh(parts_[i].lo, parts_[i].hi);
    parts_.erase(parts_.begin(), parts_.begin() + static_cast<std::ptrdiff_t>(count));
}

void VoxelLighting::FillVoxels(ClusterRenderer& clusters, int level, const glm::ivec3& from, const glm::ivec3& to, bool dark) {
    const float s = VoxelSize(level);
    clear_->Bind();
    glBindImageTexture(0, mask_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R32UI);
    glBindImageTexture(3, glow_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R32UI);
    glBindImageTexture(4, light_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R32UI);
    glBindImageTexture(5, direct_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R32UI);
    clear_->SetInt("uLevel", level);
    clear_->SetInt("uDark", dark ? 1 : 0);
    FillFrom(*clear_, from, to);
    const glm::vec3 lo = lowest_[level];
    const Box       of{lo + glm::vec3(from) * s, lo + glm::vec3(to) * s};
    const glm::ivec3 groups = (to - from + 3) / 4;
    clear_->Dispatch(groups.x, groups.y, groups.z);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);

    clusters.LeafClustersIn(of.lo, of.hi, work_);
    lastClusters_ += work_.size();
    if (work_.empty()) {
        FillPlain(level, of, from, to);
        return;
    }
    Store(workBuf_, workCapacity_, work_.data(), work_.size() * sizeof(glm::uvec2));
    const ClusterRenderer::GpuBuffers geo = clusters.Buffers();
    voxelize_->Bind();
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, geo.Vertices);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, geo.Indices);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, geo.Clusters);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, geo.Copies);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, workBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, matBuf_);
    BindShapes(*voxelize_);
    glBindImageTexture(0, mask_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
    glBindImageTexture(1, albedo_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(2, normal_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(3, glow_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
    FillFrom(*voxelize_, from, to);
    voxelize_->SetInt("uLevel", level);
    voxelize_->SetInt("uWorkCount", static_cast<int>(work_.size()));
    voxelize_->SetVec4("uBox", glm::vec4(lo, s));
    constexpr size_t kGroups = 65535;
    for (size_t first = 0; first < work_.size(); first += kGroups) {
        voxelize_->SetInt("uWorkFirst", static_cast<int>(first));
        voxelize_->Dispatch(static_cast<uint32_t>(std::min(kGroups, work_.size() - first)), 1, 1);
    }
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    FillPlain(level, of, from, to);
}

void VoxelLighting::BuildDistance(int level, const glm::ivec3& from0, const glm::ivec3& to0) {
    const glm::ivec3 whole(config_.Resolution);
    distance_->Bind();
    BindTexels(*distance_);
    distance_->SetInt("uLevel", level);
    distance_->SetInt("uCap", kDistanceCap);
    // x from the mask into a work texture, y into the other, z into the level's slab.
    const uint32_t from[3] = {mask_, distWork_[0], distWork_[1]}, to[3] = {distWork_[0], distWork_[1], dist_};
    for (int axis = 0; axis < 3; ++axis) {
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_3D, from[axis]);
        distance_->SetInt("uFrom", 0);
        glBindImageTexture(0, to[axis], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R8UI);
        distance_->SetInt("uAxis", axis);
        distance_->SetInt("uFromMask", axis == 0 ? 1 : 0);
        distance_->SetInt("uToLevel", axis == 2 ? 1 : 0);
        // (Those that a voxel of the part is within reach of; the passes to come read further along their own axes.)
        glm::ivec3 first = glm::max(from0 - kDistanceCap, glm::ivec3(0)), past = glm::min(to0 + kDistanceCap, whole);
        for (int later = axis + 1; later < 3; ++later) first[later] = std::max(first[later] - kDistanceCap, 0), past[later] = std::min(past[later] + kDistanceCap, whole[later]);
        glUniform3i(glGetUniformLocation(distance_->GetID(), "uFirst"), first.x, first.y, first.z);
        glUniform3i(glGetUniformLocation(distance_->GetID(), "uPast"), past.x, past.y, past.z);
        const glm::ivec3 groups = (past - first + 3) / 4;
        distance_->Dispatch(groups.x, groups.y, groups.z);
        glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    }
    glBindTexture(GL_TEXTURE_3D, 0);
}

void VoxelLighting::MarkMixed(int finest, const Box* part) {
    mixed_->Bind();
    BindMarch(*mixed_, 8);
    BindNear(*mixed_, 10);
    glBindImageTexture(0, mask_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
    for (int k = finest; k < config_.Levels; ++k) {
        glm::ivec3 first(0), past(config_.Resolution / 2);  // (blocks of 2)
        if (part) {
            const float block = 2.0f * VoxelSize(k);
            first = glm::clamp(glm::ivec3(glm::floor((part->lo - lowest_[k]) / block)) - 1, glm::ivec3(0), past);
            past  = glm::clamp(glm::ivec3(glm::ceil((part->hi - lowest_[k]) / block)) + 1, glm::ivec3(0), past);
            if (glm::any(glm::lessThanEqual(past, first))) continue;
        }
        const glm::ivec3 groups = (past - first + 3) / 4;
        mixed_->SetInt("uLevel", k);
        glUniform3i(glGetUniformLocation(mixed_->GetID(), "uFirstBlock"), first.x, first.y, first.z);
        glUniform3i(glGetUniformLocation(mixed_->GetID(), "uPastBlock"), past.x, past.y, past.z);
        mixed_->Dispatch(groups.x, groups.y, groups.z);
        glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    }
}

void VoxelLighting::FillPlain(int level, const Box& of, const glm::ivec3& from, const glm::ivec3& to) {
    if (!plain_ || plain_->empty() || !voxelizePlain_) return;
    const float     s  = VoxelSize(level);
    const glm::vec3 lo = lowest_[level];
    voxelizePlain_->Bind();
    BindShapes(*voxelizePlain_);
    glBindImageTexture(0, mask_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
    glBindImageTexture(1, albedo_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(2, normal_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(3, glow_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
    FillFrom(*voxelizePlain_, from, to);
    voxelizePlain_->SetInt("uLevel", level);
    voxelizePlain_->SetVec4("uBox", glm::vec4(lo, s));
    constexpr uint32_t kGroups = 65535, kThreads = 128;
    for (const PlainMesh& m : *plain_) {
        if (!m.Vertices || !m.Indices || m.IndexCount < 3 || m.Stride < 6) continue;
        if (m.Sphere.w >= 0.0f && (glm::any(glm::lessThan(glm::vec3(m.Sphere) + m.Sphere.w, of.lo)) || glm::any(glm::greaterThan(glm::vec3(m.Sphere) - m.Sphere.w, of.hi)))) continue;
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, m.Vertices);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, m.Indices);
        const uint32_t triangles = m.IndexCount / 3;
        voxelizePlain_->SetInt("uStride", static_cast<int>(m.Stride));
        voxelizePlain_->SetInt("uNormalAt", static_cast<int>(m.NormalAt));
        voxelizePlain_->SetInt("uTriCount", static_cast<int>(triangles));
        voxelizePlain_->SetMat4("uWorld", m.World);
        voxelizePlain_->SetMat4("uNormalWorld", glm::mat4(glm::transpose(glm::inverse(glm::mat3(m.World)))));
        voxelizePlain_->SetVec3("uColour", m.Albedo);
        voxelizePlain_->SetVec3("uGlowLight", m.Glow);
        for (uint32_t first = 0; first < triangles; first += kGroups * kThreads) {
            voxelizePlain_->SetInt("uFirstTri", static_cast<int>(first));
            voxelizePlain_->Dispatch(std::min(kGroups, (triangles - first + kThreads - 1) / kThreads), 1, 1);
        }
        ++lastPlain_;
    }
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, 0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, 0);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
}

glm::vec3 VoxelLighting::MeanColour(uint32_t texture) {
    if (!texture || !mean_) return glm::vec3(1.0f);
    if (const auto known = means_.find(texture); known != means_.end()) return known->second;
    glm::vec4 two[2] = {glm::vec4(1.0f), glm::vec4(0.0f)};
    if (!meanBuf_) glGenBuffers(1, &meanBuf_);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, meanBuf_);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof two, two, GL_DYNAMIC_READ);
    mean_->Bind();
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, meanBuf_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    mean_->SetInt("uMap", 0);
    mean_->SetInt("uGlowMap", 1);
    mean_->SetInt("uIndex", 0);
    mean_->SetVec3("uTint", glm::vec3(1.0f));
    mean_->SetInt("uHasMap", 1);
    mean_->SetInt("uHasGlowMap", 0);
    mean_->Dispatch(1, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, meanBuf_);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof two, two);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    const glm::vec3 mean(two[0]);
    return means_[texture] = glm::any(glm::isnan(mean)) ? glm::vec3(0.5f) : mean;
}

const glm::ivec3 kNotCarried{1 << 24};
constexpr int   kMostShare   = 64;  // (as kShareGlsl)

// SE_GI_HURRY=0: every block in its turn, as at rest (for checks). -1: not asked.
static int HurryAsked() {
    static const int asked = [] { const char* v = std::getenv("SE_GI_HURRY"); return v && v[0] ? std::max(std::atoi(v), 0) : -1; }();
    return asked;
}

void VoxelLighting::Light(int level, const glm::vec3& sunDir, const glm::vec3& sunLight, const std::vector<Lamp>& lamps, bool whole, const glm::ivec3* carried) {
    const int r = config_.Resolution, lampCount = static_cast<int>(lamps.size());
    // (SE_GI_LIGHT_SHARE=1: the whole level every time, as before: for checks.)
    static const int shareAsked = [] { const char* v = std::getenv("SE_GI_LIGHT_SHARE"); return v && v[0] ? std::max(std::atoi(v), 1) : 0; }();
    const int        share      = shareAsked ? shareAsked : std::max(config_.LightShare, 1);
    // What has changed since the level was lit: a light by more than 2 % (the exposure is in them,
    // and drifts), a place by 5 cm (a fifth of the finest voxel) or a direction by 1.5 degrees (a
    // torch in a hand is never quite still). Lamps are told by what they are, not by their place in
    // the list, which is sorted by how far they are.
    auto apart = [](const glm::vec3& a, const glm::vec3& b) { return glm::length(a - b) > 0.02f * std::max(glm::length(a), glm::length(b)); };
    auto same  = [&](const Lamp& a, const Lamp& b) {
        const glm::vec3 lit = glm::vec3(b.ColorIntensity) * (b.ColorIntensity.w / exposure_);
        return a.PosRange.w == b.PosRange.w && a.Extra == b.Extra && a.DirCone.w == b.DirCone.w && glm::distance(glm::vec3(a.PosRange), glm::vec3(b.PosRange)) < 0.05f &&
               glm::distance(glm::vec3(a.DirCone), glm::vec3(b.DirCone)) < 0.026f && !apart(glm::vec3(a.ColorIntensity) * a.ColorIntensity.w, lit);
    };
    const auto bare = [&](Lamp l) { l.ColorIntensity.w /= exposure_; return l; };
    LitBy& was = litBy_[level];
    if (apart(was.SunLight, sunLight / exposure_) || (glm::dot(sunLight, sunLight) > 0.0f && glm::length(was.SunDir - sunDir) > 0.002f)) whole = true, still_ = 0;
    // (SE_GI_DIRECT_SHARE=1: the shadow rays every turn, for checks.)
    static const int directAsked = [] { const char* v = std::getenv("SE_GI_DIRECT_SHARE"); return v && v[0] ? std::max(std::atoi(v), 1) : 0; }();
    static const int budgetAsked = [] { const char* v = std::getenv("SE_GI_LIGHT_BUDGET"); return v && v[0] ? std::max(std::atoi(v), 1) : 0; }();
    const int        lightBudget = budgetAsked ? budgetAsked : std::max(config_.LightBudget, 1) * (settling_ > 0 ? 4 : 1);
    const int        directShare = directAsked ? directAsked : std::max(config_.DirectShare, 1);
    bool             directAll   = whole;  // (an exposure that drifts leaves the kept light as it is: uKept)
    if (std::abs(was.Exposure - exposure_) > 0.02f * exposure_) whole = true;
    static thread_local std::vector<Lamp> sent, kept;
    kept.clear();
    sent = lamps;
    size_t from = 0;  // (both lists keep their order but for a few: the search goes on from the last one found)
    static thread_local std::vector<uint8_t> apart0, cameAt;
    static thread_local std::vector<Lamp>    turned;  // came to rest, or began to move: the kept light gains or loses it
    apart0.clear(), cameAt.clear(), turned.clear();
    std::vector<uint8_t>& found = lampFound_;
    found.assign(was.Lamps.size(), 0);
    for (size_t n = 0; n < lamps.size(); ++n) {
        const Lamp&   l     = lamps[n];
        const uint8_t moves = n >= static_cast<size_t>(standing_) ? 1 : 0;
        apart0.push_back(moves);
        bool known = false;
        for (size_t k = 0; k < was.Lamps.size() && !known; ++k) {
            const size_t at = (from + k) % was.Lamps.size();
            if (found[at] || !same(was.Lamps[at], l)) continue;
            known = true, found[at] = 1, from = at + 1;
            if (was.Apart[at] != moves) turned.push_back(was.Lamps[at]);
            kept.push_back(was.Lamps[at]);  // (as it was lit by, so that a slow drift adds up)
        }
        cameAt.push_back(known ? 0 : 1);
        if (!known) sent.push_back(l), kept.push_back(bare(l));
    }
    const size_t gone = sent.size();
    for (size_t k = 0; k < was.Lamps.size(); ++k)
        if (!found[k]) sent.push_back(was.Lamps[k]);
    const int changed = static_cast<int>(sent.size() - lamps.size());
    if (changed > 0) still_ = 0;
    if (HurryAsked() != 0 && config_.HurryFor > 0 && config_.Bounce) HurryLamps(sent, lamps.size(), gone);
    // (Of what follows the lamps, Extra says how it is lit: x, the shadow rays again; y, within the budget.)
    size_t entry = lamps.size();
    for (size_t n = 0; n < lamps.size(); ++n)  // (a lamp that has come is the last kept with its own numbers)
        if (cameAt[n]) sent[entry++].Extra = glm::vec4(apart0[n] ? 0.0f : 1.0f, 0.0f, 0.0f, 0.0f);
    for (size_t k = 0; k < was.Lamps.size(); ++k)
        if (!found[k]) sent[entry++].Extra = glm::vec4(was.Apart[k] ? 0.0f : 1.0f, 0.0f, 0.0f, 0.0f);
    was.Lamps.swap(kept);
    was.Apart.swap(apart0);
    for (Lamp& l : turned) l.Extra = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f), sent.push_back(l);
    for (const glm::vec4& s : stale_[level]) {
        Lamp l{};
        l.PosRange = s;
        l.Extra    = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
        sent.push_back(l);
    }
    stale_[level].clear();
    // (Round these only what comes from all round is new: the lamps' own light was worked out when they changed.
    // SE_GI_HURRY_RAYS=0: their shadow rays only in the update they changed in, for checks.)
    static const bool raysAsked = NumberAsked("SE_GI_HURRY_RAYS", 1) != 0;
    const bool        hurryRays = raysAsked && !bouncesOnly_;
    if (HurryAsked() != 0 && config_.HurryFor > 0 && config_.Bounce)
        for (const Hurried& h : hurried_) sent.push_back(h.lamp), sent.back().Extra = glm::vec4(hurryRays && !h.apart ? 1.0f : 0.0f, 1.0f, 0.0f, 0.0f);
    const int count = static_cast<int>(sent.size() - lamps.size());
    if (changed > 64) whole = directAll = true;
    if (was.Kept <= 0.0f || exposure_ > 64.0f * was.Kept || was.Kept > 64.0f * exposure_) whole = directAll = true;
    if (directAll) was.Kept = exposure_;
    if (whole) was.Exposure = exposure_;
    if (directAll) {
        was.SunDir = sunDir, was.SunLight = sunLight / exposure_, was.Lamps.clear();
        for (const Lamp& l : lamps) was.Lamps.push_back(bare(l));
    }  // (which of them are apart is the same list)
    Store(lampBuf_, lampCapacity_, sent.data(), sent.size() * sizeof(Lamp));  // (the lamps, then those that changed)
    lastShared_ = !whole && share > 1;
    const int blocks = (r + 3) / 4;
    if (!lightJobBuf_) {
        glGenBuffers(1, &lightJobBuf_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, lightJobBuf_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>((4 + static_cast<size_t>(r) * r * r * 3 / 2) * sizeof(uint32_t)), nullptr, GL_DYNAMIC_COPY);  // (twice what a dense forest fills)
    }
    const uint32_t none[4] = {0, 1, 1, 0};
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, lightJobBuf_);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof none, none);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, lightJobBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, lampBuf_);
    lightSelect_->Bind();
    BindMarch(*lightSelect_, 8);
    lightSelect_->SetInt("uLevel", level);
    lightSelect_->SetInt("uLampCount", lampCount);
    lightSelect_->SetInt("uLightShare", whole ? 1 : share);
    lightSelect_->SetInt("uLightTurn", static_cast<int>(lightTurn_[level]++ % static_cast<uint32_t>(kMostShare * directShare)));
    BindTally(*lightSelect_, level, whole ? 1 << 24 : lightBudget);
    lightSelect_->SetInt("uDirectShare", directShare);
    const glm::ivec3 moved = carried && *carried != kNotCarried ? *carried : glm::ivec3(0);
    glUniform3i(glGetUniformLocation(lightSelect_->GetID(), "uMoved"), moved.x, moved.y, moved.z);
    lightSelect_->SetInt("uDirectAll", directAll ? 1 : 0);
    lightSelect_->SetInt("uChangedCount", directAll ? 0 : count);
    lightSelect_->Dispatch((blocks + 3) / 4, (blocks + 3) / 4, (blocks + 3) / 4);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
    if (marks_) marks_->Mark("voxels: light's list");
    shade_->Bind();
    if (bindArriving_) {
        bindArriving_(*shade_);
        shade_->SetFloat("uArrivingScale", exposureWas_ > 0.0f ? exposure_ / exposureWas_ : 1.0f);
    }
    BindMarch(*shade_, 8);
    BindNear(*shade_, 10);
    shade_->SetFloat("uKept", was.Kept / std::max(exposure_, 1e-12f));
    glBindImageTexture(0, direct_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
    glBindImageTexture(1, albedo_, 0, GL_TRUE, 0, GL_READ_ONLY, GL_RGBA8);
    glBindImageTexture(2, normal_, 0, GL_TRUE, 0, GL_READ_ONLY, GL_RGBA8);
    glBindImageTexture(3, glow_, 0, GL_TRUE, 0, GL_READ_ONLY, GL_R32UI);
    glBindImageTexture(4, light_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R32UI);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, lampBuf_);
    shade_->SetInt("uLevel", level);
    shade_->SetInt("uLampCount", lampCount);
    shade_->SetInt("uStanding", standing_);
    // (SE_GI_VOXEL_SURFACE=0: the lamps' light at the voxel's centre, as before: for checks.)
    static const bool atSurface = [] { const char* v = std::getenv("SE_GI_VOXEL_SURFACE"); return !(v && v[0] == '0'); }();
    shade_->SetInt("uAtSurface", atSurface ? 1 : 0);
    // (SE_GI_SUN_WHOLE=1: whole voxels stop the sun, one ray a side, as before, for checks.)
    static const bool sunWhole = [] { const char* v = std::getenv("SE_GI_SUN_WHOLE"); return v && v[0] == '1'; }();
    shade_->SetInt("uSunWhole", sunWhole ? 1 : 0);
    BindBounce(*shade_, 9);
    shade_->SetVec3("uSunDir", sunDir);
    shade_->SetVec3("uSunLight", sunLight);
    // (SE_GI_SUN_GLASS=0: the sun on the voxels whole, through glass or not, as before: for checks.)
    static const bool glassOn = [] { const char* v = std::getenv("SE_GI_SUN_GLASS"); return !(v && v[0] == '0'); }();
    const bool        glass   = glassOn && sunGlassOn_ && sunGlassColour_ != 0 && sunGlassDepth_ != 0;
    shade_->SetInt("uSunGlassOn", glass ? 1 : 0);
    if (sunGlassColour_ != 0 && sunGlassDepth_ != 0) {
        glActiveTexture(GL_TEXTURE14);
        glBindTexture(GL_TEXTURE_2D_ARRAY, sunGlassColour_);
        glActiveTexture(GL_TEXTURE15);
        glBindTexture(GL_TEXTURE_2D_ARRAY, sunGlassDepth_);
        glActiveTexture(GL_TEXTURE0);
        shade_->SetInt("uSunGlassColour", 14);
        shade_->SetInt("uSunGlassDepth", 15);
        for (int k = 0; k < 4; ++k) shade_->SetMat4("uSunGlassMatrix[" + std::to_string(k) + "]", sunGlassMatrix_[k]);
    }
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, lightJobBuf_);
    glDispatchComputeIndirect(0);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
}

std::shared_ptr<ComputeShader> VoxelLighting::MakeShade() const {
    const std::string more = arriving_.empty() ? "" : "#define SE_ARRIVING\nuniform float uArrivingScale;\n" + arriving_;
    return Make(std::string(kMarchGlsl) + NearSource() + kAnchorGlsl + kBounceReadGlsl + more + kShadeSource, "light");
}

void VoxelLighting::SetArriving(const std::string& glsl, std::function<void(ComputeShader&)> bind) {
    const bool same = glsl == arriving_;
    bindArriving_ = std::move(bind);
    if (same) return;
    arriving_ = glsl;
    if (!shade_) return;
    if (auto made = MakeShade()) shade_ = made;
    else arriving_.clear(), bindArriving_ = nullptr;
}

int VoxelLighting::HurryLevel() const {
    return hurried_.empty() ? -1 : LevelAt(glm::vec3(hurried_.back().lamp.PosRange));
}

void VoxelLighting::SetMovers(const std::vector<Mover>& movers) {
    movers_.clear(), moversWere_.clear(), movingGlows_.clear();
    for (const Mover& m : movers) {
        if (glm::dot(m.Glow, m.Glow) > 0.0f) movingGlows_.push_back({m.Box, m.Glow});
        if (movers_.size() >= 5 * kMaxMovers) break;
        const glm::mat4 in = glm::inverse(m.Box), had = glm::inverse(m.Was);
        for (int r = 0; r < 3; ++r) moversWere_.push_back({had[0][r], had[1][r], had[2][r], had[3][r]});
        for (int r = 0; r < 3; ++r) movers_.push_back({in[0][r], in[1][r], in[2][r], in[3][r]});
        movers_.push_back(glm::vec4(m.Color, 0.0f)), movers_.push_back(glm::vec4(m.Glow, 0.0f));
        if (m.Moved) Stale(glm::vec3(m.Box[3]), kShadowReach);
        // What it let through or kept out is lit again at once, as round a lamp that changed.
        if (m.Moved && (m.Panel || glm::dot(m.Glow, m.Glow) > 0.0f) && HurryAsked() != 0) still_ = 0, Hurry(glm::vec3(m.Box[3]), config_.MoverReach);
    }
}

std::vector<VoxelLighting::Glowing> VoxelLighting::Glows(const glm::vec3& eye, size_t most) const {
    std::vector<Glowing> all = movingGlows_;
    all.insert(all.end(), glows_.begin(), glows_.end());
    for (Glowing& g : all) g.Light *= GlowScale();
    const auto gives = [&](const Glowing& g) {
        const float a = glm::length(glm::vec3(g.Box[0])), b = glm::length(glm::vec3(g.Box[1])), c = glm::length(glm::vec3(g.Box[2]));
        const glm::vec3 to = glm::vec3(g.Box[3]) - eye;
        return glm::dot(g.Light, glm::vec3(0.2126f, 0.7152f, 0.0722f)) * (a * b + b * c + c * a) / std::max(glm::dot(to, to), 1.0f);
    };
    if (all.size() > most) std::partial_sort(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(most), all.end(), [&](const Glowing& a, const Glowing& b) { return gives(a) > gives(b); }), all.resize(most);
    return all;
}

void VoxelLighting::Stale(const glm::vec3& at, float reach) {
    for (std::vector<glm::vec4>& level : stale_)
        if (level.size() < 64) level.push_back(glm::vec4(at, reach));
}

void VoxelLighting::BindTally(ComputeShader& shader, int slot, int budget) {
    constexpr int kSlots = 2 * kMaxLevels;
    if (!tallyBuf_) {
        const std::vector<uint32_t> none(static_cast<size_t>(2 * kSlots) * 4, 0u);
        glGenBuffers(1, &tallyBuf_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, tallyBuf_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(none.size() * sizeof(uint32_t)), none.data(), GL_DYNAMIC_COPY);
    }
    const uint32_t zero[4] = {0, 0, 0, 0};
    const int      now     = 2 * slot + static_cast<int>(tallyTurn_[slot]++ & 1u);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, tallyBuf_);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, now * static_cast<GLintptr>(sizeof zero), sizeof zero, zero);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, tallyBuf_);
    shader.SetInt("uTally", now);
    shader.SetInt("uTallyWas", now ^ 1);
    shader.SetInt("uBudget", budget);
    // (The bounce's in sides of blocks of 2 voxels, the light's in blocks of 4: about eight times fewer.)
    static const int asked   = NumberAsked("SE_GI_HURRY_BUDGET", 0);
    const bool       carried = !hurried_.empty() && std::all_of(hurried_.begin(), hurried_.end(), [](const Hurried& h) { return h.carried; });
    const int        hurry   = std::max(asked ? asked : carried ? config_.HurryBudgetCarried : config_.HurryBudget, 8);
    shader.SetInt("uHurryBudget", slot < kMaxLevels ? hurry / 8 : hurry);
    // (SE_GI_HURRY_FIRST=1: all a new change reaches at its first update, as before: single frames of 40 ms.)
    static const int first = NumberAsked("SE_GI_HURRY_FIRST", config_.HurryFirst);
    shader.SetInt("uHurryFirst", std::max(first, 1));
}

const char* VoxelLighting::ChangedGlsl() {
    return R"(
uniform int   uChangedCount;
uniform vec4  uChangedAt[8];   // a ball the light has changed in
uniform float uChangedKept[8];
float changedKept(vec3 p, float most) {
    float kept = most;
    for (int i = 0; i < uChangedCount; ++i) {
        float far = smoothstep(uChangedAt[i].w, 2.0 * uChangedAt[i].w, distance(p, uChangedAt[i].xyz));
        kept = min(kept, mix(min(uChangedKept[i], most), most, far));
    }
    return kept;
}
)";
}

void VoxelLighting::BindChanged(ComputeShader& shader, bool pixels) const {
    static const int probes = std::max(NumberAsked("SE_GI_SINCE", config_.KeepFewest), 0);
    static const int last   = std::max(NumberAsked("SE_GI_SINCE_LAST", config_.KeepFewestLast), 0);
    const int fewest = pixels ? last : probes;
    const int count  = probes > 0 ? static_cast<int>(changed_.size()) : 0;
    shader.SetInt("uChangedCount", count);
    for (int i = 0; i < count; ++i) {
        const std::string at = "[" + std::to_string(i) + "]";
        shader.SetVec4("uChangedAt" + at, changed_[i].Ball);
        // (What was seen while the voxels were still without light is no light to start from.)
        static const int unlit = NumberAsked("SE_GI_UNLIT", config_.UnlitFor);
        const bool       none  = changed_[i].Unlit && changed_[i].Age < unlit;
        shader.SetFloat("uChangedKept" + at, none ? 0.0f : static_cast<float>(std::max(changed_[i].Age / 2, fewest)));
    }
}

void VoxelLighting::HurryLamps(const std::vector<Lamp>& sent, size_t come, size_t gone) {
    // (SE_GI_SWAY=0: every lamp that changed at all, as before, for checks.)
    static const bool swayAsked = NumberAsked("SE_GI_SWAY", 1) != 0;
    constexpr float   kSameLamp = 1.0f, kMoved = 0.25f, kTurned = 0.174f, kBrighter = 0.1f;  // m, m, radians (10 degrees), a share
    // (All round it: what a lamp lights sends the light everywhere.)
    const auto rush = [&](const Lamp& l, bool carriedOn) { Hurry(glm::vec3(l.PosRange), std::min(l.PosRange.w, config_.MoverReach), carriedOn, carriedOn && Apart(l)); };
    const auto alike = [](const Lamp& a, const Lamp& b, float reach) {
        return a.PosRange.w == b.PosRange.w && a.DirCone.w == b.DirCone.w && glm::distance(glm::vec3(a.PosRange), glm::vec3(b.PosRange)) < reach;
    };
    const auto light = [](const Lamp& l) { return glm::vec3(l.ColorIntensity) * l.ColorIntensity.w; };
    const auto sways = [&](const Lamp& a, const Lamp& b) {
        return alike(a, b, kMoved) && glm::distance(glm::vec3(a.DirCone), glm::vec3(b.DirCone)) < kTurned &&
               glm::length(light(a) - light(b)) < kBrighter * std::max(glm::length(light(a)), glm::length(light(b)));
    };
    // (Carried about further off than the second level goes, a torch has the voxels' next turns: seconds late at a distance is not seen.)
    const float reach = 0.5f * static_cast<float>(config_.Resolution) * VoxelSize(1);
    const glm::vec3 middle = lowest_[0] + 0.5f * static_cast<float>(config_.Resolution) * VoxelSize(0);
    const auto carried = [&](const Lamp& a, const Lamp& b) {
        return glm::distance(glm::vec3(b.PosRange), middle) > reach && glm::length(light(a) - light(b)) < kBrighter * std::max(glm::length(light(a)), glm::length(light(b)));
    };
    std::vector<uint8_t> paired(sent.size(), 0);
    for (size_t n = come; n < gone; ++n) {
        Lamp now = sent[n];
        now.ColorIntensity.w /= exposure_;  // (those gone are kept so)
        size_t old = gone;
        while (old < sent.size() && (paired[old] || !alike(sent[old], now, kSameLamp))) ++old;
        const bool there = old < sent.size();
        if (there) paired[old] = 1;
        auto last = std::find_if(rushed_.begin(), rushed_.end(), [&](const Lamp& l) { return alike(l, now, kSameLamp); });
        if (last == rushed_.end()) {
            if (rushed_.size() >= 64) rushed_.erase(rushed_.begin());
            last = rushed_.insert(rushed_.end(), there ? sent[old] : now);
        }
        if (swayAsked && there && (sways(*last, now) || carried(*last, now))) continue;
        const bool same = there && glm::length(light(*last) - light(now)) < kBrighter * glm::length(light(now));
        *last           = now;
        rush(now, same);
    }
    for (size_t k = gone; k < sent.size(); ++k)
        if (!paired[k]) rush(sent[k], false);
}

bool VoxelLighting::Apart(const Lamp& lamp) const {
    return std::any_of(lampsNow_.begin() + standing_, lampsNow_.end(), [&](const Lamp& l) { return l.PosRange == lamp.PosRange && l.DirCone == lamp.DirCone; });
}

// Which lamps are on the move: the voxels keep the light of those that stand, and work out that of the others each time.
// With all of them kept, a torch that swung had every lamp's shadow sent again wherever it reached.
void VoxelLighting::NoteLamps(const std::vector<Lamp>& lamps) {
    // (SE_GI_CARRIED_APART=0: none apart, as before, for checks.)
    static const int most = NumberAsked("SE_GI_CARRIED_APART", config_.CarriedApart);
    constexpr float  kSame = 1.0f, kMoved = 0.05f, kTurned = 0.026f;  // m, m, radians (1.5 degrees): as Light tells a lamp has changed
    constexpr int    kRests = 60;                                     // updates
    static thread_local std::vector<Lamp> moving;
    moving.clear(), lampsNow_.clear();
    for (Noted& n : noted_) n.seen = false;
    size_t from = 0;
    for (const Lamp& l : lamps) {
        const size_t count = noted_.size();
        size_t       at    = count;
        for (size_t k = 0; k < count && at == count; ++k) {
            const Noted& n = noted_[(from + k) % count];
            if (!n.seen && n.lamp.PosRange.w == l.PosRange.w && n.lamp.DirCone.w == l.DirCone.w && glm::distance(glm::vec3(n.lamp.PosRange), glm::vec3(l.PosRange)) < kSame)
                at = (from + k) % count;
        }
        if (at == count) noted_.push_back({l});
        Noted& n = noted_[at];
        n.seen = true, from = at + 1;
        ++n.rest;
        const bool moved = glm::distance(glm::vec3(n.lamp.PosRange), glm::vec3(l.PosRange)) > kMoved || glm::distance(glm::vec3(n.lamp.DirCone), glm::vec3(l.DirCone)) > kTurned;
        if (moved) n.lamp = l, n.rest = 0, n.moves = true;
        else if (n.rest > kRests) n.moves = false;
        const bool bounce = std::abs(l.Extra.z - 1.0f) < 0.5f;  // (light a surface sends back: no lamp of the voxels')
        if (n.moves && !bounce && static_cast<int>(moving.size()) < most) moving.push_back(l);
        else lampsNow_.push_back(l);
    }
    std::erase_if(noted_, [](const Noted& n) { return !n.seen; });
    standing_ = static_cast<int>(lampsNow_.size());
    lampsNow_.insert(lampsNow_.end(), moving.begin(), moving.end());
}

void VoxelLighting::Hurry(const glm::vec3& at, float reach, bool carried, bool apart) {
    ++rushes_;
    std::erase_if(changed_, [&](const Changed& c) { return glm::distance(glm::vec3(c.Ball), at) < 0.5f; });
    if (changed_.size() >= 8) changed_.erase(changed_.begin());
    changed_.push_back({glm::vec4(at, reach), 0});
    Lamp l{};
    l.PosRange = glm::vec4(at, reach);
    auto same  = std::find_if(hurried_.begin(), hurried_.end(), [&](const Hurried& h) { return glm::distance(glm::vec3(h.lamp.PosRange), at) < 0.5f; });
    if (same != hurried_.end()) hurried_.erase(same);
    else if (hurried_.size() >= 8) hurried_.erase(hurried_.begin());
    hurried_.push_back({l, HurryAsked() > 1 ? HurryAsked() : config_.HurryFor, carried, apart});
}

void VoxelLighting::BindBounceJobs(ComputeShader& shader, int level, uint32_t turn) const {
    const glm::ivec3 first = centre_[level] - config_.Resolution / 2;
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, jobBuf_);
    glBindImageTexture(0, bounceTex_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_RGBA16F);
    shader.SetInt("uLevel", level);
    glUniform1ui(glGetUniformLocation(shader.GetID(), "uTurn"), turn);
    glUniform3i(glGetUniformLocation(shader.GetID(), "uFirst"), first.x, first.y, first.z);
}

// The level's blocks from first on, short of past, have been filled again: their next two turns look at those without light.
void VoxelLighting::AskAgain(int level, const glm::ivec3& first, const glm::ivec3& past) {
    if (!config_.Bounce || !jobBuf_) return;
    bounceFresh_[level] = 2;
    select_->Bind();
    BindMarch(*select_, 8);
    BindBounceJobs(*select_, level, bounceLevelTurn_[level]);
    select_->SetInt("uPass", 2);
    glUniform3i(glGetUniformLocation(select_->GetID(), "uPartFirst"), first.x, first.y, first.z);
    glUniform3i(glGetUniformLocation(select_->GetID(), "uPartPast"), past.x, past.y, past.z);
    const int groups = (config_.Resolution / 2 + 3) / 4;
    select_->Dispatch(groups, groups, groups);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
}

void VoxelLighting::RunBounce(int level, int pass, const glm::ivec3& wasFirst) {
    constexpr uint32_t kJobs = 1u << 17;
    const int          h     = config_.Resolution / 2;
    const uint32_t     none[8] = {0, 1, 1, 0, 0, 0, 0, 0};
    if (!jobBuf_) {
        glGenBuffers(1, &jobBuf_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, jobBuf_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof none + kJobs * 4, nullptr, GL_DYNAMIC_DRAW);
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, jobBuf_);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof none, none);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    // While the light changes nothing of the last time is kept, and each block sends the same rays every
    // time: what it holds then moves only as the light does. With new ones each time the light in a room
    // with a hatch opening trembled by an eighth from frame to frame. (SE_GI_BOUNCE_STEADY=0: new ones.)
    static const bool steady   = [] { const char* v = std::getenv("SE_GI_BOUNCE_STEADY"); return !(v && v[0] == '0'); }();
    static const int  freshAsked = NumberAsked("SE_GI_HURRY_FRESH", 0);
    const bool        fresh    = !hurried_.empty() && still_ < (freshAsked ? freshAsked : freshFor_ > config_.HurryFresh ? config_.FillForget : config_.HurryFresh);
    const bool        changing = fresh && steady;
    select_->Bind();
    BindMarch(*select_, 8);
    BindBounceJobs(*select_, level, bounceLevelTurn_[level]);
    select_->SetInt("uPass", pass);
    static const int budgetAsked = [] { const char* v = std::getenv("SE_GI_BOUNCE_BUDGET"); return v && v[0] ? std::max(std::atoi(v), 1) : 0; }();
    if (pass == 0) BindTally(*select_, kMaxLevels + level, budgetAsked ? budgetAsked : std::max(config_.BounceBudget, 1) * (settling_ > 0 ? 4 : 1));
    select_->SetInt("uShare", std::max(1, config_.BounceShare) * (still_ > config_.RestAfter || !hurried_.empty() ? std::max(1, config_.BounceRest) : 1));
    if (!hurried_.empty()) {
        static thread_local std::vector<Lamp> near1;
        near1.clear();
        for (const Hurried& h : hurried_) near1.push_back(h.lamp);
        Store(hurryBuf_, hurryCapacity_, near1.data(), near1.size() * sizeof(Lamp));
    } else if (!hurryBuf_) {
        const Lamp none1{};
        Store(hurryBuf_, hurryCapacity_, &none1, sizeof none1);
    }
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, hurryBuf_);
    select_->SetInt("uHurried", static_cast<int>(hurried_.size()));
    static const int every = std::max(NumberAsked("SE_GI_HURRY_EVERY", config_.HurryEvery), 1);
    select_->SetInt("uHurryEvery", every);
    select_->SetInt("uMips", config_.Mips ? 1 : 0);
    select_->SetInt("uFresh", bounceFresh_[level] > 0 ? 1 : 0);
    // (SE_GI_ASK_BURIED=1: the sides inside walls traced again after each fill, as before, for checks.)
    static const bool askBuried = NumberAsked("SE_GI_ASK_BURIED", 0) != 0;
    select_->SetInt("uAskBuried", askBuried ? 1 : 0);
    if (pass == 0 && bounceFresh_[level] > 0) --bounceFresh_[level];
    glUniform3i(glGetUniformLocation(select_->GetID(), "uWasFirst"), wasFirst.x, wasFirst.y, wasFirst.z);
    const int groups = (h + 3) / 4;
    select_->Dispatch(groups, groups, groups);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    if (pass == 0) bounceDue_ = {level, changing, fresh};
    if (marks_) marks_->Mark("voxels: bounce's list");
}

void VoxelLighting::TraceBounce() {
    if (bounceDue_.Level < 0) return;
    const int level = bounceDue_.Level;
    bounceDue_.Level = -1;
    bounce_->Bind();
    Bind(*bounce_, 8);
    BindNear(*bounce_, 10);
    BindShapes(*bounce_);
    BindBounceJobs(*bounce_, level, bounceDue_.Changing ? 0u : bounceTurn_);
    glActiveTexture(GL_TEXTURE11);
    glBindTexture(GL_TEXTURE_CUBE_MAP, sky_);
    glActiveTexture(GL_TEXTURE0);
    bounce_->SetInt("uSky", 11);
    bounce_->SetInt("uHasSky", sky_ ? 1 : 0);
    bounce_->SetFloat("uSkyLod", skyLod_);
    bounce_->SetFloat("uSkyScale", skyScale_);
    bounce_->SetInt("uMaxFrames", bounceDue_.Fresh ? 1 : std::max(1, config_.BounceFrames));
    // (SE_GI_BURIED=0: what is inside a wall lights it, as before, for checks.)
    static const bool buried = [] { const char* v = std::getenv("SE_GI_BURIED"); return !(v && v[0] == '0'); }();
    bounce_->SetInt("uBuried", buried ? 1 : 0);
    static const int diag = [] { const char* v = std::getenv("SE_GI_BOUNCE_DIAG"); return v && v[0] ? std::atoi(v) : 0; }();
    bounce_->SetInt("uDiag", diag);
    // (SE_GI_SHAPES_FIRST=0: the voxels gone through past the shape a ray meets, as before, for checks: the same light.)
    static const bool shapesFirst = NumberAsked("SE_GI_SHAPES_FIRST", 1) != 0;
    bounce_->SetInt("uShapesFirst", shapesFirst ? 1 : 0);
    bounce_->SetFloat("uMaxRay", config_.BounceMaxRay);
    bounce_->SetFloat("uMaxDistance", 200.0f);
    bounce_->SetFloat("uScale", bounceExposure_[level] > 0.0f ? exposure_ / bounceExposure_[level] : 1.0f);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, jobBuf_);
    glDispatchComputeIndirect(0);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    bounceExposure_[level] = exposure_;
    ++bounceTurn_, ++bounceLevelTurn_[level];
}

// The voxels that have come into a level gone by `moved`, along one axis: a slab as thick as the way it went.
glm::ivec3 VoxelLighting::NewFrom(const glm::ivec3& moved, int axis) const {
    glm::ivec3 from(0);
    if (moved[axis] > 0) from[axis] = config_.Resolution - moved[axis];
    return from;
}
glm::ivec3 VoxelLighting::NewTo(const glm::ivec3& moved, int axis) const {
    glm::ivec3 to(config_.Resolution);
    if (moved[axis] < 0) to[axis] = -moved[axis];
    return to;
}

int VoxelLighting::Follow(ClusterRenderer& clusters, const glm::vec3& eye, int (&refilled)[kMaxLevels], glm::ivec3 (&carried)[kMaxLevels]) {
    // (SE_GI_CARRY=0: a level filled again is lit anew, all of it at once, for checks.)
    static const bool carry   = [] { const char* v = std::getenv("SE_GI_CARRY"); return !(v && v[0] == '0'); }();
    constexpr int     kStep   = 4;  // voxels: whole blocks of those lit together (kShadeSelect), and of the bounced light
    int               refills = 0;
    for (int k = 0; k < config_.Levels; ++k) {
        const float      s     = VoxelSize(k);
        const glm::ivec3 was = centre_[k];
        glm::ivec3       at  = kStep * glm::ivec3(glm::round(eye / (static_cast<float>(kStep) * s)));
        for (int a = 0; a < 3 && filled_[k]; ++a)
            if (std::abs(eye[a] / s - static_cast<float>(was[a])) <= static_cast<float>(config_.RefillMoved)) at[a] = was[a];
        const glm::ivec3 moved = at - was, gone = glm::abs(moved);
        const int        most  = std::max(gone.x, std::max(gone.y, gone.z));
        const bool       known = filled_[k] && most < config_.Resolution / 4;
        if (known && !again_[k] && most == 0) continue;
        if (known && refills > 0) continue;  // (at its next update)
        const bool keeps = carry && known && !again_[k];
        if (!keeps && !again_[k]) settling_ = config_.SettleFor;
        // (A level lit from nothing is like a lamp switched on: what is round the eye comes first.)
        static const bool hurryFill = NumberAsked("SE_GI_HURRY_FILL", 1) != 0;
        if (hurryFill && !known && k == 0) still_ = 0, freshFor_ = config_.FillFresh, Hurry(eye, config_.MoverReach), changed_.back().Unlit = true;
        centre_[k] = at;
        lowest_[k] = (glm::vec3(at) - static_cast<float>(config_.Resolution / 2)) * s;
        const bool lit = known && most == 0 && knownStale_[k];
        filled_[k] = true, again_[k] = knownStale_[k] = false;
        ++fills_;
        const glm::ivec3 r(config_.Resolution);
        if (!keeps) FillVoxels(clusters, k, glm::ivec3(0), r, false);
        for (int a = 0; a < 3 && keeps; ++a)
            if (moved[a] != 0) FillVoxels(clusters, k, NewFrom(moved, a), NewTo(moved, a), true);
        if (marks_) marks_->Mark("voxels: drawn in");
        if (!keeps) BuildDistance(k, glm::ivec3(0), r);
        for (int a = 0; a < 3 && keeps; ++a)
            if (moved[a] != 0) BuildDistance(k, NewFrom(moved, a), NewTo(moved, a));
        if (marks_) marks_->Mark("voxels: distances");
        if (config_.Bounce) RunBounce(k, 1, bounceKnown_[k] ? was - config_.Resolution / 2 : glm::ivec3(1 << 24));
        if (!keeps) AskAgain(k, glm::ivec3(0), r / 2);
        bounceKnown_[k]   = true;
        bounceFresh_[k]   = 2;  // (its next two turns: the list may have had no room at the first)
        carried[refills]  = keeps || lit ? moved : kNotCarried;
        refilled[refills] = k;
        ++refills;
        lastRefilled_ |= 1 << k;
    }
    return refills;
}

void VoxelLighting::Update(ClusterRenderer& clusters, const glm::vec3& eye, const glm::vec3& sunDir, const glm::vec3& sunLight, const std::vector<Lamp>& given,
                           float preExposure) {
    if (!ready_) return;
    exposureWas_ = exposureWas_ > 0.0f ? exposure_ : preExposure, exposure_ = preExposure;
    sunDir_ = sunDir, sunLight_ = sunLight;
    if (++still_ >= freshFor_) freshFor_ = config_.HurryFresh;
    for (Changed& c : changed_) ++c.Age;
    std::erase_if(changed_, [](const Changed& c) { return c.Age > 64; });  // (twice the longest history)
    settling_ = std::max(settling_ - 1, 0);
    if (clusters.BucketCount() != matCount_) Materials(clusters);
    lastClusters_ = 0;
    lastRefilled_ = 0, lastLit_ = -1, lastLitLevels_ = 0;
    lastPlain_ = 0;
    if (frozen_) {
        bool all = true;
        for (int k = 0; k < config_.Levels; ++k) all = all && filled_[k];
        if (all) { steadyFor_ = 0; return; }
    }
    // The plain meshes that stand still are others than at the last fill: every level again, no more
    // often than every 30 updates (a door swinging does not fill them each frame).
    if (++plainAge_ >= 30 && plainWanted_ != plainSignature_) {
        plainSignature_ = plainWanted_, plainAge_ = 0;
        if (!RefreshPlain(eye)) {
            still_ = 0, parts_.clear();
            for (bool& a : again_) a = true;
        }
    }
    NextParts(eye);
    NoteLamps(given);
    const std::vector<Lamp>& lamps = lampsNow_;
    int        refilled[kMaxLevels];
    glm::ivec3 carried[kMaxLevels];
    const int  refills = Follow(clusters, eye, refilled, carried);
    for (const Box& b : refresh_) Stale(0.5f * (b.lo + b.hi), 0.5f * glm::distance(b.lo, b.hi) + kShadowReach);
    for (const Box& b : refresh_)
        for (int k = 0; k < config_.Levels; ++k) FillPart(clusters, k, b);
    if (refills > 0) MarkMixed(refilled[0]);
    for (const Box& b : refresh_) MarkMixed(0, &b);
    if (marks_ && (refills > 0 || !refresh_.empty())) marks_->Mark("voxels: filled");
    refresh_.clear();
    shade_->Bind();
    shade_->SetFloat("uPre", glowOn_ ? preExposure : 0.0f);
    const glm::vec3 toSun = glm::length(sunDir) > 1e-6f ? glm::normalize(sunDir) : glm::vec3(0.0f, 1.0f, 0.0f);
    for (Hurried& h : hurried_) --h.left;
    std::erase_if(hurried_, [](const Hurried& h) { return h.left <= 0; });
    // (Three updates in four to the level of a lamp that has just changed, the fourth to the next in turn.)
    const int  urgent = HurryLevel();
    const bool first  = urgent >= 0 && ++hurryTurn_ % 4 != 0;
    if (refills == 0) {
        const int level = first ? urgent : nextLight_;
        Light(level, toSun, sunLight, lamps, false);
        lastLit_       = level;
        lastLitLevels_ = 1 << level;
        // While a change is fresh, some bounces more in the same update (SE_GI_HURRY_BOUNCES in all).
        static const int bounces = NumberAsked("SE_GI_HURRY_BOUNCES", config_.HurryBounces);
        const bool       fresh   = first && config_.Bounce && still_ < freshFor_;
        // (What goes on moving has its light nearly right already: SE_GI_HURRY_STEADY bounces.)
        static const int steady = NumberAsked("SE_GI_HURRY_STEADY", config_.HurryBouncesSteady);
        const int        rounds = !fresh ? 1 : steadyFor_ < freshFor_ ? bounces : steady;
        for (int i = 1; i < rounds; ++i) {
            RunBounce(level, 0, glm::ivec3(0));
            TraceBounce();
            bouncesOnly_ = true;
            Light(level, toSun, sunLight, lamps, false);
            bouncesOnly_ = false;
            glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
        }
        if (!first) nextLight_ = (nextLight_ + 1) % config_.Levels;
    } else {
        for (int i = 0; i < refills; ++i) Light(refilled[i], toSun, sunLight, lamps, carried[i] == kNotCarried, &carried[i]);
        lastLitLevels_ = lastRefilled_;
    }
    for (int k = 0; k < config_.Levels; ++k)
        if ((relight_ >> k & 1) && !(lastLitLevels_ >> k & 1)) Light(k, toSun, sunLight, lamps, false), lastLitLevels_ |= 1 << k;
    relight_ = 0;
    if (marks_) marks_->Mark("voxels: lit");
    perf::FrameLog::Get().Count("voxels: levels filled", refills);
    perf::FrameLog::Get().Count("voxels: levels lit", std::popcount(static_cast<unsigned>(lastLitLevels_)));
    perf::FrameLog::Get().Count("voxels: updates of four times the budget left", settling_);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    if (config_.Mips) {
        const int r = config_.Resolution;
        down_->Bind();
        BindMarch(*down_, 8);
        glBindImageTexture(4, light_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
        // (only the levels from the finest one lit on: what is under them has not changed)
        int finest = 0;
        while (finest < config_.Levels && !(lastLitLevels_ >> finest & 1)) ++finest;
        for (int k = std::max(finest, 1); k < config_.Levels; ++k) {
            down_->SetInt("uLevel", k);
            down_->Dispatch(r / 4, r / 4, r / 4);
            glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
        }
    }
    if (marks_) marks_->Mark("voxels: coarser");
    if (config_.Bounce) {
        const int level = first ? urgent : nextBounce_;
        steadyFor_      = !hurried_.empty() && still_ < freshFor_ ? steadyFor_ + 1 : 0;
        RunBounce(level, 0, glm::ivec3(0));
        if (!first) nextBounce_ = (nextBounce_ + 1) % config_.Levels;
    }
}

void VoxelLighting::BindMarch(ComputeShader& shader, int unit) const {
    shader.SetInt("uMoverCount", static_cast<int>(movers_.size() / 5));
    if (!movers_.empty()) glUniform4fv(glGetUniformLocation(shader.GetID(), "uMovers"), static_cast<GLsizei>(movers_.size()), &movers_[0].x), glUniform4fv(glGetUniformLocation(shader.GetID(), "uMoversWere"), static_cast<GLsizei>(moversWere_.size()), &moversWere_[0].x);
    shader.SetFloat("uMoverPre", GlowScale());
    BindTexels(shader);
    shader.SetInt("uVoxLevels", config_.Levels);
    for (int k = 0; k < config_.Levels; ++k) shader.SetVec4("uVoxLevel[" + std::to_string(k) + "]", glm::vec4(lowest_[k], VoxelSize(k)));
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_3D, mask_);
    shader.SetInt("uVoxMask", unit);
    // (On a unit of its own, past those the GI's shaders use. SE_GI_VOXEL_SKIP=0: voxel by voxel, for checks.)
    static const bool skip = [] { const char* v = std::getenv("SE_GI_VOXEL_SKIP"); return !(v && v[0] == '0'); }();
    static const bool skipNear = [] { const char* v = std::getenv("SE_GI_VOXEL_SKIP_NEAR"); return !(v && v[0] == '0'); }();
    glActiveTexture(GL_TEXTURE0 + kDistanceUnit);
    glBindTexture(GL_TEXTURE_3D, dist_);
    shader.SetInt("uVoxDist", kDistanceUnit);
    shader.SetInt("uVoxSkip", skip ? 1 : 0);
    shader.SetInt("uVoxSkipNear", skip && skipNear ? 1 : 0);
    glActiveTexture(GL_TEXTURE0);
}

void VoxelLighting::BindNear(ComputeShader& shader, int unit) const {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_3D, normal_);
    shader.SetInt("uVoxNormal", unit);
    glActiveTexture(GL_TEXTURE0);
}

std::string VoxelLighting::BounceGlsl() { return std::string(kAnchorGlsl) + kBounceReadGlsl; }

void VoxelLighting::BindBounce(ComputeShader& shader, int unit) const {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_3D, bounceTex_);
    shader.SetInt("uBounce", unit);
    shader.SetInt("uBounceOn", config_.Bounce ? 1 : 0);
    glActiveTexture(GL_TEXTURE0);
    for (int k = 0; k < config_.Levels; ++k) {
        const std::string at    = "[" + std::to_string(k) + "]";
        const glm::ivec3  first = centre_[k] - config_.Resolution / 2;
        glUniform4i(glGetUniformLocation(shader.GetID(), ("uBounceFirst" + at).c_str()), first.x, first.y, first.z, 0);
        shader.SetFloat("uBounceScale" + at, bounceExposure_[k] > 0.0f ? exposure_ / bounceExposure_[k] : 1.0f);
    }
}

void VoxelLighting::Bind(ComputeShader& shader, int firstUnit) const {
    BindMarch(shader, firstUnit);
    glActiveTexture(GL_TEXTURE0 + firstUnit + 1);
    glBindTexture(GL_TEXTURE_3D, light_);
    shader.SetInt("uVoxLight", firstUnit + 1);
    glActiveTexture(GL_TEXTURE0);
}

}  // namespace se::gi
