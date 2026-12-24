#include "engine/renderer/gi/VoxelLighting.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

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
// mantissas, a shared exponent): what a 32-bit image can hold without losing the bright lamps. Bit 31: bars
// too thin for a voxel (TextureMaterial::Slender) go through it: it stops no ray, and dims what comes through.
const char* kMarchGlsl = R"(
uniform int  uVoxRes;
uniform int  uVoxLevels;
uniform vec4 uVoxLevel[4];  // xyz: the level's lowest corner (m), w: its voxel's size (m)
uniform usampler3D uVoxMask;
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
int  voxMoved = -1;           // which one voxMover met last
const uint  kVeil = 1u << 31u;
// Of the light that comes to a window, what its bars let by, by path tracing: 0.6 goes between those of a sash window
// of 0.9 m, and what they send on themselves makes it 0.7. Once a ray: how many voxels they lie in says nothing.
const float kVeilOpen = 0.7;
float voxOpen = 1.0;          // of what the last march found (or of the sky, where it found nothing), what comes through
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
// Where a mover is met first: level -1, which sends no light back (voxRadiance).
// (voxMet: which of the voxel's sides the ray met, where the march knows it: voxMarchNear.)
int voxMet = -1;
bool voxMarch(vec3 o, vec3 d, float tMin, float tMax, out int level, out ivec3 cell, out float tHit) {
    voxMet  = -1;
    voxOpen = 1.0;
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
        int   zOff   = k * uVoxRes;
        for (int i = 0; i < 3 * uVoxRes; ++i) {
            uint m = texelFetch(uVoxMask, ivec3(c.x, c.y, c.z + zOff), 0).r;
            if (m >= kVeil) {
                m ^= kVeil;
                if (t > tMin) voxOpen = kVeilOpen;  // (not of one it begins in: what stands beside a window is not behind it)
            }
            if (m != 0u) {
                level = k, cell = c, tHit = t;
                return true;
            }
            int e = uVoxSkip == 1 ? int(texelFetch(uVoxDist, ivec3(c.x, c.y, c.z + zOff), 0).r) : 0;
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
    return voxUnpack(texelFetch(uVoxLight, ivec3(c.x + side * uVoxRes, c.y, c.z + k * uVoxRes), 0).r);
}
// The light a voxel sends back along -d: its sides that face the ray, each by how squarely. The others
// are backs, and send nothing: of a coarse voxel with a whole wall in it they are the wall's far side,
// and a ray along the wall took the sun on it into a shut room.
vec3 voxRadiance(int k, ivec3 c, vec3 d) {
    if (k < 0) return vec3(0.0);
    if (voxMet >= 0) return voxSide(k, c, voxMet);  // (the surface it met: in a corner not the wall's light for the floor's)
    uint  m   = texelFetch(uVoxMask, ivec3(c.x, c.y, c.z + k * uVoxRes), 0).r;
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
    uint  m    = texelFetch(uVoxMask, ivec3(own.x, own.y, own.z + k * uVoxRes), 0).r;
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
            if ((texelFetch(uVoxMask, ivec3(c.x, c.y, c.z + k * uVoxRes), 0).r & (has | mixed)) != has) continue;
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
    if (k < 0) return vec3(0.0);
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
uint voxSides(int k, ivec3 c) {
    if (any(lessThan(c, ivec3(0))) || any(greaterThanEqual(c, ivec3(uVoxRes)))) return 0u;
    return texelFetch(uVoxMask, ivec3(c.x, c.y, c.z + k * uVoxRes), 0).r;
}
// One side's plane in its voxel (read where it is wanted: the six held in an array took the
// registers of every ray that marches near, the radiance cache's and the probes' traces among them).
vec4 voxPlane(int k, ivec3 c, int side) {
    vec4 nd = texelFetch(uVoxNormal, ivec3(c.x + side * uVoxRes, c.y, c.z + k * uVoxRes), 0);
    return vec4(normalize(nd.xyz * 2.0 - 1.0), nd.a * 2.0 - 1.0);
}
// (voxBack: a surface was met from behind on the way, which only a ray from inside a wall does, or one
// through a thing with a single side. It goes on, as if nothing were there.)
bool voxBack = false;
bool voxFront(int k, ivec3 c, vec3 o, vec3 d) {
    uint m = voxSides(k, c);
    vec3 p = (o - uVoxLevel[k].xyz) / uVoxLevel[k].w - vec3(c) - 0.5;
    // (The nearest of its surfaces: past an outer corner's near face the ray would come out through the
    // back of the other, and what it met counted as seen from inside the wall.)
    float front = 1.0e30, behind = 1.0e30;
    for (int side = 0; side < 6; ++side) {
        if ((m & (1u << uint(side))) == 0u) continue;
        vec4  plane = voxPlane(k, c, side);
        float down = -dot(plane.xyz, d), above = dot(p, plane.xyz) - plane.w;
        // The origin is already biased along its own normal. A second bias would
        // discard the perpendicular wall at a corner, especially at grazing angles.
        if (abs(down) < 1e-6 || above * sign(down) <= 1e-6) continue;
        bool back = down < 0.0;
        vec3 q = p + d * (above / down);
        // (a quarter of a voxel over: round a bend each voxel has its own mean plane, and they do not meet)
        if (any(greaterThan(abs(q), vec3(0.75)))) continue;
        // (... and only where the surface goes on into the voxel over there: at its own edge it ends. The hole
        // of a hatch was a quarter of a voxel narrower each way, and what passed by a corner met its back.)
        ivec3 over = ivec3(floor(q * 0.98 + 0.5));
        over[side / 2] = 0;
        if (over != ivec3(0)) {
            ivec3 up = ivec3(0);
            up[side / 2] = 1;
            if (((voxSides(k, c + over) | voxSides(k, c + over + up) | voxSides(k, c + over - up)) & (1u << uint(side))) == 0u) continue;
        }
        bool there = true;
        for (int other = 0; other < 6 && there; ++other) {
            if ((m & (1u << uint(other))) == 0u || other / 2 == side / 2) continue;
            const vec4 across = voxPlane(k, c, other);
            if (dot(q, across.xyz) <= across.w + 0.02) continue;
            ivec3 next = c;
            next[other / 2] += (other & 1) == 1 ? 1 : -1;
            there = (voxSides(k, next) & (1u << uint(side))) != 0u;
        }
        if (!there) continue;
        float at = above / down;
        if (back) behind = min(behind, at);
        else if (at < front) front = at, voxMet = side;
    }
    if (behind < front) voxBack = true;
    return front < 1.0e30;
}
)";

// voxMarch under another name, stopped where `stops` says.
std::string MarchThat(const char* as, const char* stops) {
    std::string       march(kMarchGlsl);
    const std::string name = "bool voxMarch(vec3 o, vec3 d, float tMin,", hit = "if (m != 0u) {", skip = "uVoxSkip == 1";
    march = march.substr(march.find(name));
    march.replace(0, name.size(), as);
    march.replace(march.find(hit), hit.size(), stops);
    march.replace(march.find(skip), skip.size(), "uVoxSkipNear == 1");
    return march;
}

const std::string& NearSource() {
    static const std::string s = std::string(kFrontGlsl) + "uniform int uVoxSkipNear;\n" +
                                 MarchThat("bool voxMarchNear(vec3 o, vec3 d, float tNear, float tMin,", "if (m != 0u && (t >= tNear || voxFront(k, c, o, d))) {");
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
bool solid(ivec3 c, int zOff) {
    return all(greaterThanEqual(c, ivec3(0))) && all(lessThan(c, ivec3(uVoxRes))) && (texelFetch(uVoxMask, ivec3(c.x, c.y, c.z + zOff), 0).r & ~kVeil) != 0u;
}
)";
const char* kBounceSelect = R"(
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
struct Lamp { vec4 posRange; vec4 color; vec4 dirCone; vec4 extra; };
layout(std430, binding = 6) readonly buffer VoxH { Lamp hurried[]; };  // the lamps that have just changed
uniform int uHurried;
void main() {
    int   h = uVoxRes / 2, zOff = uLevel * uVoxRes;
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
    // A share of the blocks in turn, spread evenly along any wall or floor; those with no light yet at
    // once (uFresh: the level has been filled since its last turn, there may be some).
    // Those near a lamp that has just changed, every other time.
    bool turn = (at.x + 3 * at.y + 5 * at.z + int(uTurn)) % uShare == 0;
    vec3 mid  = uVoxLevel[uLevel].xyz + (vec3(2 * b) + 1.0) * uVoxLevel[uLevel].w;
    if (((at.x + at.y + at.z + int(uTurn)) & 1) == 0)
        for (int i = 0; i < uHurried && !turn; ++i) turn = distance(mid, hurried[i].posRange.xyz) < hurried[i].posRange.w;
    if (!turn && uFresh == 0) return;
    uint any8 = 0u;
    for (int i = 0; i < 8; ++i) any8 |= texelFetch(uVoxMask, ivec3(2 * b.x + (i & 1), 2 * b.y + ((i >> 1) & 1), 2 * b.z + (i >> 2) + zOff), 0).r;
    if (any8 == 0u) return;
    // Well inside the next finer level its voxels are the finer one's mean (kDownSource): no rays.
    if (uLevel > 0 && uMips == 1) {
        vec3 lo = uVoxLevel[uLevel].xyz + vec3(2 * b) * uVoxLevel[uLevel].w, in0 = (lo - uVoxLevel[uLevel - 1].xyz) / uVoxLevel[uLevel - 1].w;
        if (all(greaterThanEqual(in0, vec3(16.0))) && all(lessThan(in0, vec3(float(uVoxRes) - 20.0)))) return;
    }
    for (int side = 0; side < 6; ++side) {
        if ((any8 & (1u << uint(side))) == 0u) continue;
        if (!turn && imageLoad(uBounceOut, ivec3(at.x + side * h, at.y, at.z + uLevel * h)).a != 0.0) continue;
        uint n = atomicAdd(count.x, 1u);
        if (n >= uint(jobs.length())) return;  // (no room: at its next turn)
        jobs[n] = uint(b.x) | (uint(b.y) << 8u) | (uint(b.z) << 16u) | (uint(side) << 24u);
        atomicMax(args.x, n / 4u + 1u);
    }
}
)";
const char* kBounceSource = R"(
layout(local_size_x = 64) in;  // four sides, 16 rays each
shared vec3 sLight[64];
shared uint sBack[64];  // the ray came out through a surface's back
void main() {
    uint n0 = gl_WorkGroupID.x * 4u + gl_LocalInvocationID.x / 16u;
    int  i  = int(gl_LocalInvocationID.x % 16u);
    sLight[gl_LocalInvocationID.x] = vec3(0.0);
    sBack[gl_LocalInvocationID.x]  = 0u;
    bool  here = n0 < min(count.x, uint(jobs.length()));
    uint  job  = here ? jobs[n0] : 0u;
    ivec3 b    = ivec3(job & 255u, (job >> 8u) & 255u, (job >> 16u) & 255u);
    int   side = int(job >> 24u), h = uVoxRes / 2, zOff = uLevel * uVoxRes;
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
        if ((texelFetch(uVoxMask, ivec3(c.x, c.y, c.z + zOff), 0).r & (1u << uint(side))) == 0u) continue;
        float w = solid(c + step1, zOff) ? 1e-4 : 1.0;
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
        vec4 nd = texelFetch(uVoxNormal, ivec3(cell.x + side * uVoxRes, cell.y, cell.z + zOff), 0);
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
        if (voxMarchNear(p, d, 1.0e6, 0.0, uMaxDistance, lv, hc, th)) l = voxRadiance(lv, hc, d);
        else l = uHasSky == 1 ? textureLod(uSky, d, uSkyLod).rgb * uSkyScale : vec3(0.0);
        l *= voxOpen;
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
        imageStore(uBounceOut, texel, vec4(0.0));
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
uint maskAt(int k, ivec3 c) { return imageLoad(uMask, ivec3(c.x, c.y, c.z + k * uVoxRes)).r; }
void main() {
    ivec3 b = ivec3(gl_GlobalInvocationID) * 2;
    if (any(greaterThanEqual(b, ivec3(uVoxRes)))) return;
    uint m[8], other[8], any8 = 0u;
    for (int i = 0; i < 8; ++i) m[i] = maskAt(uLevel, b + ivec3(i & 1, (i >> 1) & 1, i >> 2)), other[i] = m[i] & (kVeil | 1u << 30u), m[i] &= 4095u, any8 |= m[i];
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
            vec4 nd    = texelFetch(uVoxNormal, ivec3(c.x + side * uVoxRes, c.y, c.z + uLevel * uVoxRes), 0);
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
        imageStore(uMask, ivec3(c.x, c.y, c.z + uLevel * uVoxRes), uvec4(m[i] | (own[i] << 12u) | (block << 18u) | other[i]));
    }
}
)";

const char* kClearSource = R"(
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(r32ui, binding = 0) uniform writeonly uimage3D uMask;
layout(r32ui, binding = 3) uniform writeonly uimage3D uGlow;
uniform int   uRes, uLevel;
uniform ivec3 uFrom, uTo;
void main() {
    ivec3 c = uFrom + ivec3(gl_GlobalInvocationID);
    if (any(greaterThanEqual(c, uTo))) return;
    ivec3 at = ivec3(c.x, c.y, c.z + uLevel * uRes);
    imageStore(uMask, at, uvec4(0u));
    imageStore(uGlow, at, uvec4(0u));
}
)";

// The triangles into the voxels. One thread a triangle: each voxel of the level its triangle overlaps
// (the separating axis test of Akenine-Moller) gets the sides the triangle faces (each axis its
// normal leans along by more than 0.2), its colour and normal on those sides, and its glow (the
// brightest a voxel is given, on the sides it is given for: the mask's bits 6 to 11. On all of them, the
// ceiling round a lamp against it glowed as the lamp as far as the voxel went). voxWrite: p0 to p2 in the world, nv a normal on the triangle's outer
// side. voxVeil: the triangle is of bars too thin for a voxel, and only marks those it lies in (kVeil).
const char* kVoxelWriteGlsl = R"(
layout(r32ui, binding = 0) uniform uimage3D uMask;
layout(rgba8, binding = 1) uniform writeonly image3D uAlbedo;
layout(rgba8, binding = 2) uniform writeonly image3D uNormal;
layout(r32ui, binding = 3) uniform uimage3D uGlow;
uniform int  uRes, uLevel;
uniform vec4 uBox;  // the level's lowest corner (m), its voxel's size (m)
uniform ivec3 uPartFrom, uPartTo;  // the voxels that are being filled
bool voxVeil = false;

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
// The part of an edge that is between two rows, along the row.
void inRow(vec2 a, vec2 b, float lo, float hi, inout vec2 span) {
    float d = b.y - a.y, t0 = 0.0, t1 = 1.0;
    if (abs(d) > 1e-9) {
        float ta = (lo - a.y) / d, tb = (hi - a.y) / d;
        t0 = max(t0, min(ta, tb)), t1 = min(t1, max(ta, tb));
        if (t0 > t1) return;
    } else if (a.y < lo || a.y > hi) return;
    float u0 = mix(a.x, b.x, t0), u1 = mix(a.x, b.x, t1);
    span = vec2(min(span.x, min(u0, u1)), max(span.y, max(u0, u1)));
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
    ivec3 lo = max(ivec3(floor(min(min(g0, g1), g2))), uPartFrom);
    // An edge exactly on the far boundary has zero area in the next voxel.
    // Keep a planar triangle in its own slice even on a grid plane.
    vec3 high = max(max(g0, g1), g2);
    ivec3 hi = min(max(ivec3(ceil(high)) - 1, ivec3(floor(min(min(g0, g1), g2)))), uPartTo - 1);
    if (any(greaterThan(lo, hi))) return;
    uint glowBits = dot(glow, glow) > 0.0 ? voxPack(glow) : 0u;
    uint other    = onShape(p0, p1, p2) ? 0u : 1u << 30u;
    int  zOff     = uLevel * uRes;
    // Row by row of the plane it lies closest to, only the voxels it can touch: over the box round it a floor or a
    // roof kept one thread for 14 ms, and the GPU with it.
    vec3 size = abs(nf);
    int  w = size.x >= size.y && size.x >= size.z ? 0 : size.y >= size.z ? 1 : 2, u = (w + 1) % 3, v = (w + 2) % 3;
    float deep = 0.5 * (size[u] + size[v]) / size[w] + 1e-3, plane = dot(nf, g0);
    vec2  a0 = vec2(g0[u], g0[v]), a1 = vec2(g1[u], g1[v]), a2 = vec2(g2[u], g2[v]);
    for (int row = lo[v]; row <= hi[v]; ++row) {
        vec2 span = vec2(1e9, -1e9);
        inRow(a0, a1, float(row), float(row + 1), span);
        inRow(a1, a2, float(row), float(row + 1), span);
        inRow(a2, a0, float(row), float(row + 1), span);
        if (span.x > span.y) continue;
        int last = min(hi[u], int(floor(span.y + 1e-3)));
        for (int col = max(lo[u], int(floor(span.x - 1e-3))); col <= last; ++col) {
            float mid = (plane - nf[u] * (float(col) + 0.5) - nf[v] * (float(row) + 0.5)) / nf[w];
            int   top = min(hi[w], int(floor(mid + deep)));
            for (int up = max(lo[w], int(ceil(mid - deep - 1.0))); up <= top; ++up) {
                ivec3 c;
                c[u] = col, c[v] = row, c[w] = up;
                vec3 cc = vec3(c) + 0.5;
                if (!overlaps(g0 - cc, g1 - cc, g2 - cc)) continue;
                ivec3 at = ivec3(c.x, c.y, c.z + zOff);
                if (voxVeil) { imageAtomicOr(uMask, at, kVeil); continue; }
                // (alpha: how far the triangle's plane is from the voxel's centre along the normal, in
                // voxels, -1..1 as 0..1: where the surface is, for its light to be worked out there)
                vec4  nOut = vec4(nf * 0.5 + 0.5, clamp(dot(nf, g0 - cc) * 0.5 + 0.5, 0.0, 1.0));
                imageAtomicOr(uMask, at, (glowBits != 0u ? sides | (sides << 6u) : sides) | other);
                for (int side = 0; side < 6; ++side) {
                    if ((sides & (1u << uint(side))) == 0u) continue;
                    ivec3 as = ivec3(c.x + side * uRes, c.y, c.z + zOff);
                    imageStore(uAlbedo, as, vec4(albedo, 1.0));
                    imageStore(uNormal, as, nOut);
                }
                if (glowBits != 0u) imageAtomicMax(uGlow, at, glowBits);
            }
        }
    }
}
)";

// The cluster geometry: one work group a cluster of one copy, with the material's mean colour.
const char* kVoxelizeHead = R"(
layout(local_size_x = 128) in;
struct Vtx { vec4 posU; vec4 normalV; vec4 tangent; };
struct Clu { vec4 bounds; vec4 lodBounds; vec4 groupLodBounds; vec2 errors; uint firstIndex; uint packed; };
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
    if (t >= (c.packed >> 24u)) return;
    Cpy  cp     = cpy[job.x];
    uint bucket = cp.mesh.w + (c.packed & 0xFFFFFu);
    vec4 albedo = mats[2u * bucket];
    if (albedo.a <= 0.0) return;
    voxVeil = albedo.a < 1.0;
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
// changed reaches (uChangedCount of them, as they were and as they are, after the lamps); of those,
// the ones with a surface in them. An invocation a block: most of a level is air.
const char* kShadeSelect = R"(
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
struct Lamp { vec4 posRange; vec4 color; vec4 dirCone; vec4 extra; };
layout(std430, binding = 6) readonly buffer VoxL { Lamp lamps[]; };
layout(std430, binding = 5) buffer VoxJ { uint groups[4]; uint blocks[]; };
uniform int uLevel, uLampCount, uLightShare, uLightTurn, uChangedCount;
uniform ivec3 uLitFrom, uLitTo;  // the voxels that have their light already (ShiftLevel): a block that is not all in there is lit
void main() {
    ivec3 wg = ivec3(gl_GlobalInvocationID);
    if (any(greaterThanEqual(wg * 4, ivec3(uVoxRes)))) return;
    bool has = all(greaterThanEqual(wg * 4, uLitFrom)) && all(lessThanEqual(min(wg * 4 + 4, ivec3(uVoxRes)), uLitTo));
    if (has && uLightShare > 1 && (wg.x + 3 * wg.y + 5 * wg.z + uLightTurn) % uLightShare != 0) {
        vec3  mid = uVoxLevel[uLevel].xyz + (vec3(wg) * 4.0 + 2.0) * uVoxLevel[uLevel].w;
        float out0 = 3.5 * uVoxLevel[uLevel].w;  // (the block's corner)
        bool  hit = false;
        for (int i = uLampCount; i < uLampCount + uChangedCount && !hit; ++i) {
            vec3  to  = mid - lamps[i].posRange.xyz;
            float far = length(to);
            hit = far < lamps[i].posRange.w + out0;
            if (hit && lamps[i].dirCone.w > 0.5) {  // (its cone, against the ball round the block)
                float cosA = lamps[i].dirCone.w - 2.0, sinA = sqrt(max(1.0 - cosA * cosA, 0.0)), ahead = dot(to, lamps[i].dirCone.xyz);
                hit = far < out0 || cosA * sqrt(max(far * far - ahead * ahead, 0.0)) - ahead * sinA < out0;
            }
        }
        if (!hit) return;
    }
    for (int i = 0; i < 64; ++i) {
        ivec3 c = wg * 4 + ivec3(i & 3, (i >> 2) & 3, i >> 4);
        if (any(greaterThanEqual(c, ivec3(uVoxRes))) || texelFetch(uVoxMask, ivec3(c.x, c.y, c.z + uLevel * uVoxRes), 0).r == 0u) continue;
        blocks[atomicAdd(groups[0], 1u)] = uint(wg.x) | (uint(wg.y) << 10u) | (uint(wg.z) << 20u);
        return;
    }
}
)";

// Each side of each voxel of a level: the sun and the lamps on it (as point_lights.glsl falls
// them off), each seen or not by a ray through the voxels from a voxel out along its normal, sent
// back by a matt surface (colour / pi), and the light that comes from all round (kBounceSource), plus
// the voxel's glow.
const char* kShadeSource = R"(
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(rgba8, binding = 1) uniform readonly image3D uAlbedo;
layout(rgba8, binding = 2) uniform readonly image3D uNormal;
layout(r32ui, binding = 3) uniform readonly uimage3D uGlow;
layout(r32ui, binding = 4) uniform writeonly uimage3D uOut;
struct Lamp { vec4 posRange; vec4 color; vec4 dirCone; vec4 extra; };
layout(std430, binding = 6) readonly buffer VoxL { Lamp lamps[]; };
uniform int   uLevel, uLampCount, uAtSurface;
uniform vec3  uSunDir, uSunLight;
uniform float uPre;
// The blocks to light, a work group each (kShadeSelect).
layout(std430, binding = 5) readonly buffer VoxJ { uint groups[4]; uint blocks[]; };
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
        if (!stopped) seen += voxOpen;
    }
    return seen / max(all1, 1.0);
}
void main() {
    uint  b = blocks[gl_WorkGroupID.x];
    ivec3 c = ivec3(b & 1023u, (b >> 10u) & 1023u, b >> 20u) * 4 + ivec3(gl_LocalInvocationID);
    if (any(greaterThanEqual(c, ivec3(uVoxRes)))) return;
    int  zOff = uLevel * uVoxRes;
    uint m    = texelFetch(uVoxMask, ivec3(c.x, c.y, c.z + zOff), 0).r;
    if (m == 0u) return;
    float s      = uVoxLevel[uLevel].w;
    vec3  centre = uVoxLevel[uLevel].xyz + (vec3(c) + 0.5) * s;
    vec3  glow   = voxUnpack(imageLoad(uGlow, ivec3(c.x, c.y, c.z + zOff)).r) * uPre;
    bool  sun    = dot(uSunLight, uSunLight) > 0.0;
    for (int side = 0; side < 6; ++side) {
        if ((m & (1u << uint(side))) == 0u) continue;
        ivec3 at     = ivec3(c.x + side * uVoxRes, c.y, c.z + zOff);
        vec3  albedo = imageLoad(uAlbedo, at).rgb;
        vec4  nd     = imageLoad(uNormal, at);
        vec3  n      = normalize(nd.xyz * 2.0 - 1.0);
        // Where the surface is in the voxel: the light is worked out there, as Lumen lights each
        // texel of its surface cache at the texel's own place (with a voxel 2 m wide its centre is
        // up to 1.7 m from the surface, and a lamp 3 m off lit it as if at half or twice the distance).
        vec3  surf   = uAtSurface == 1 ? centre + n * ((nd.a * 2.0 - 1.0) * s) : centre;
        vec3  from   = centre + n * s;  // out of its own voxel (the shadows' rays: the voxels are cubes)
        vec3  e      = vec3(0.0);
        int   lv;
        ivec3 hc;
        float th;
        float nl = dot(n, uSunDir);
        if (sun && nl > 0.0) {
            float open = uSunWhole == 1 ? (voxMarch(from, uSunDir, 0.0, 1.0e4, lv, hc, th) ? 0.0 : 1.0) : sunOpen(surf, n, side, s);
            if (open > 0.0) e += uSunLight * nl * open * sunGlass(surf + n * 0.05);
        }
        for (int i = 0; i < uLampCount; ++i) {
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
            voxOpen = 1.0;
            if (dist > 1e-3 && voxMarch(from, ray / dist, 0.0, dist - (0.3 + 1.75 * s), lv, hc, th)) continue;
            e += add * voxOpen;
        }
        // (No surface sends back more than 0.95 of what comes round again: in a closed white room the
        // light would grow without end.)
        imageStore(uOut, at, uvec4(voxPack(albedo * (1.0 / 3.14159265) * e + min(albedo, vec3(0.95)) * arriving(c, centre, surf, n, side) +
                                         ((m & (64u << uint(side))) != 0u ? glow : vec3(0.0)))));
    }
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
    uint m = texelFetch(uVoxMask, ivec3(c.x, c.y, c.z + uLevel * uVoxRes), 0).r;
    if (m == 0u) return;
    vec3  lo = uVoxLevel[uLevel].xyz + vec3(c) * uVoxLevel[uLevel].w;
    ivec3 g  = ivec3(floor((lo - uVoxLevel[k].xyz) / uVoxLevel[k].w + 0.5));
    if (any(lessThan(g, ivec3(0))) || any(greaterThan(g, ivec3(uVoxRes - 2)))) return;
    uint fm[8];
    for (int i = 0; i < 8; ++i) {
        ivec3 f = g + ivec3(i & 1, (i >> 1) & 1, i >> 2);
        fm[i]   = texelFetch(uVoxMask, ivec3(f.x, f.y, f.z + k * uVoxRes), 0).r;
    }
    for (int side = 0; side < 6; ++side) {
        if ((m & (1u << uint(side))) == 0u) continue;
        vec3  sum = vec3(0.0);
        float n   = 0.0;
        for (int i = 0; i < 8; ++i) {
            if ((fm[i] & (1u << uint(side))) == 0u) continue;
            ivec3 f = g + ivec3(i & 1, (i >> 1) & 1, i >> 2);
            sum += voxUnpack(imageLoad(uLight, ivec3(f.x + side * uVoxRes, f.y, f.z + k * uVoxRes)).r);
            n += 1.0;
        }
        if (n > 0.0) imageStore(uLight, ivec3(c.x + side * uVoxRes, c.y, c.z + uLevel * uVoxRes), uvec4(voxPack(sum / n)));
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
uniform int uRes, uLevel, uAxis, uCap, uFromMask, uToLevel;
void main() {
    ivec3 c = ivec3(gl_GlobalInvocationID);
    if (any(greaterThanEqual(c, ivec3(uRes)))) return;
    ivec3 ax   = ivec3(uAxis == 0 ? 1 : 0, uAxis == 1 ? 1 : 0, uAxis == 2 ? 1 : 0);
    int   best = uCap;
    for (int a = 0; a <= uCap && a < best; ++a) {
        for (int side = -1; side <= 1; side += 2) {
            ivec3 p = c + ax * (a * side);
            if (any(lessThan(p, ivec3(0))) || any(greaterThanEqual(p, ivec3(uRes)))) continue;
            int v = uFromMask == 1 ? (texelFetch(uFrom, ivec3(p.x, p.y, p.z + uLevel * uRes), 0).r != 0u ? 0 : uCap) : int(texelFetch(uFrom, p, 0).r);
            best  = min(best, max(v, a));
        }
    }
    imageStore(uTo, uToLevel == 1 ? ivec3(c.x, c.y, c.z + uLevel * uRes) : c, uvec4(uint(best)));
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

const std::string& VoxelLighting::ShapesGlsl() {
    static const std::string s = TreeSource() + kKnownGlsl + MarchThat("bool voxMarchElse(vec3 o, vec3 d, float tMin,", "if (m >= 1u << 30u && voxFront(k, c, o, d)) {");
    return s;
}

void VoxelLighting::SetShapes(const Shapes& shapes) {
    const bool same = shapes.Stamp == shapes_.Stamp && shapes.Count == shapes_.Count;
    shapes_ = shapes;
    if (!same)
        for (bool& f : filled_) f = false;
}

void VoxelLighting::BindShapes(ComputeShader& shader) const {
    shader.SetInt("uOccluderCount", shapes_.Count);
    shader.SetInt("uOccGlowing", 1);
    if (shapes_.Count <= 0) return;
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, shapes_.Nodes);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 12, shapes_.Items);
}

VoxelLighting::VoxelLighting() = default;
VoxelLighting::~VoxelLighting() { Shutdown(); }

bool VoxelLighting::Init(const VoxelLightingConfig& config) {
    Shutdown();
    config_        = config;
    config_.Levels = std::clamp(config_.Levels, 1, kMaxLevels);
    config_.Resolution = std::max(8, config_.Resolution / 4 * 4);
    clear_    = Make(kClearSource, "clear");
    voxelize_ = Make(std::string(kMarchGlsl) + kVoxelizeHead + TreeSource() + kKnownGlsl + kVoxelWriteGlsl + kVoxelizeMain, "voxelize");
    voxelizePlain_ = Make(std::string(kMarchGlsl) + kVoxelizePlainHead + TreeSource() + kKnownGlsl + kVoxelWriteGlsl + kVoxelizePlainMain, "voxelize plain meshes");
    shade_    = MakeShade();
    lightSelect_ = Make(std::string(kMarchGlsl) + kShadeSelect, "light's list");
    select_   = Make(kMarchGlsl + std::string(kBounceHead) + kBounceSelect, "bounced light's list");
    bounce_   = Make(TraceSource() + NearSource() + kAnchorGlsl + kBounceHead + kBounceSource, "bounced light");
    down_     = Make(std::string(kMarchGlsl) + kDownSource, "light mips");
    mean_     = Make(kMeanSource, "material");
    distance_ = Make(kDistanceSource, "empty distance");
    mixed_    = Make(std::string(kMarchGlsl) + kMixedSource, "mixed voxels");
    if (!mixed_ || !clear_ || !voxelize_ || !shade_ || !lightSelect_ || !down_ || !mean_ || !select_ || !bounce_ || !distance_) return false;
    const int r = config_.Resolution, l = config_.Levels;
    mask_   = Make3D(GL_R32UI, r, r, r * l);
    glow_   = Make3D(GL_R32UI, r, r, r * l);
    albedo_ = Make3D(GL_RGBA8, r * 6, r, r * l);
    normal_ = Make3D(GL_RGBA8, r * 6, r, r * l);
    light_  = Make3D(GL_R32UI, r * 6, r, r * l);
    bounceTex_ = Make3D(GL_RGBA16F, r / 2 * 6, r / 2, r / 2 * l);
    dist_       = Make3D(GL_R8UI, r, r, r * l);
    distWork_[0] = Make3D(GL_R8UI, r, r, r);
    distWork_[1] = Make3D(GL_R8UI, r, r, r);
    for (bool& f : filled_) f = false;
    for (bool& f : bounceKnown_) f = false;
    nextBounce_ = 0, bounceTurn_ = 0;
    hurried_.clear();
    plainSignature_ = 0, plainAge_ = 1000;
    nextLight_ = fills_ = mended_ = movedFor_ = 0;
    ready_     = true;
    return true;
}

void VoxelLighting::Shutdown() {
    for (uint32_t* t : {&mask_, &glow_, &albedo_, &normal_, &light_, &bounceTex_, &dist_, &distWork_[0], &distWork_[1], &shiftWork_})
        if (*t) glDeleteTextures(1, t), *t = 0;
    for (uint32_t* b : {&workBuf_, &matBuf_, &lampBuf_, &meanBuf_, &jobBuf_, &lightJobBuf_, &hurryBuf_})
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
            albedo = glm::vec4(glm::length(glm::vec3(look->BaseColor)) < 0.01f ? glm::vec3(0.5f) : glm::vec3(look->BaseColor), look->Glass > 0.0f ? 0.0f : look->Slender ? 0.5f : 1.0f);  // (0: no voxel has it; 0.5: a veil)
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

void VoxelLighting::Fill(ClusterRenderer& clusters, int level, const Box* part) {
    const int   r = config_.Resolution;
    const float s = VoxelSize(level);
    clear_->Bind();
    glBindImageTexture(0, mask_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R32UI);
    glBindImageTexture(3, glow_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R32UI);
    clear_->SetInt("uRes", r);
    clear_->SetInt("uLevel", level);
    const glm::vec3 lo = lowest_[level], hi = lo + glm::vec3(static_cast<float>(r) * s);
    Box             of{lo, hi};
    glm::ivec3      from(0), to(r);
    if (part) {  // (whole voxels: each one touched is cleared and filled again)
        from = glm::clamp(glm::ivec3(glm::floor((part->lo - lo) / s)), glm::ivec3(0), glm::ivec3(r));
        to   = glm::clamp(glm::ivec3(glm::ceil((part->hi - lo) / s)), glm::ivec3(0), glm::ivec3(r));
        if (glm::any(glm::lessThanEqual(to, from))) return;
        of = {lo + glm::vec3(from) * s, lo + glm::vec3(to) * s};
    }
    glUniform3i(glGetUniformLocation(clear_->GetID(), "uFrom"), from.x, from.y, from.z);
    glUniform3i(glGetUniformLocation(clear_->GetID(), "uTo"), to.x, to.y, to.z);
    const glm::ivec3 groups = (to - from + 3) / 4;
    clear_->Dispatch(groups.x, groups.y, groups.z);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);

    clusters.LeafClustersIn(of.lo, of.hi, work_);
    lastClusters_ += work_.size();
    ++(part ? mended_ : fills_);
    if (work_.empty()) {
        FillPlain(level, part ? &of : nullptr);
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
    voxelize_->SetInt("uRes", r);
    voxelize_->SetInt("uLevel", level);
    voxelize_->SetInt("uWorkCount", static_cast<int>(work_.size()));
    voxelize_->SetVec4("uBox", glm::vec4(lo, s));
    glUniform3i(glGetUniformLocation(voxelize_->GetID(), "uPartFrom"), from.x, from.y, from.z);
    glUniform3i(glGetUniformLocation(voxelize_->GetID(), "uPartTo"), to.x, to.y, to.z);
    constexpr size_t kGroups = 65535;
    for (size_t first = 0; first < work_.size(); first += kGroups) {
        voxelize_->SetInt("uWorkFirst", static_cast<int>(first));
        voxelize_->Dispatch(static_cast<uint32_t>(std::min(kGroups, work_.size() - first)), 1, 1);
    }
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    FillPlain(level, part ? &of : nullptr);
}

void VoxelLighting::BuildDistance(int level) {
    const int r = config_.Resolution;
    distance_->Bind();
    distance_->SetInt("uRes", r);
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
        distance_->Dispatch(r / 4, r / 4, r / 4);
        glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    }
    glBindTexture(GL_TEXTURE_3D, 0);
}

void VoxelLighting::MarkMixed(int finest) {
    const int groups = (config_.Resolution / 2 + 3) / 4;
    mixed_->Bind();
    BindMarch(*mixed_, 8);
    BindNear(*mixed_, 10);
    glBindImageTexture(0, mask_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
    for (int k = finest; k < config_.Levels; ++k) {
        mixed_->SetInt("uLevel", k);
        mixed_->Dispatch(groups, groups, groups);
        glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    }
}

void VoxelLighting::FillPlain(int level, const Box* part) {
    if (!plain_ || plain_->empty() || !voxelizePlain_) return;
    const int       r  = config_.Resolution;
    const float     s  = VoxelSize(level);
    const glm::vec3 lo = lowest_[level], hi = lo + glm::vec3(static_cast<float>(r) * s);
    voxelizePlain_->Bind();
    BindShapes(*voxelizePlain_);
    glBindImageTexture(0, mask_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
    glBindImageTexture(1, albedo_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(2, normal_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(3, glow_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
    voxelizePlain_->SetInt("uRes", r);
    voxelizePlain_->SetInt("uLevel", level);
    voxelizePlain_->SetVec4("uBox", glm::vec4(lo, s));
    const glm::ivec3 from = part ? glm::ivec3(glm::round((part->lo - lo) / s)) : glm::ivec3(0), to = part ? glm::ivec3(glm::round((part->hi - lo) / s)) : glm::ivec3(r);
    glUniform3i(glGetUniformLocation(voxelizePlain_->GetID(), "uPartFrom"), from.x, from.y, from.z);
    glUniform3i(glGetUniformLocation(voxelizePlain_->GetID(), "uPartTo"), to.x, to.y, to.z);
    constexpr uint32_t kGroups = 65535, kThreads = 128;
    for (const PlainMesh& m : *plain_) {
        if (!m.Vertices || !m.Indices || m.IndexCount < 3 || m.Stride < 6) continue;
        if (part && m.Sphere.w >= 0.0f && (glm::any(glm::lessThan(glm::vec3(m.Sphere) + m.Sphere.w, part->lo)) || glm::any(glm::greaterThan(glm::vec3(m.Sphere) - m.Sphere.w, part->hi)))) continue;
        if (m.Sphere.w >= 0.0f && (glm::any(glm::lessThan(glm::vec3(m.Sphere) + m.Sphere.w, lo)) || glm::any(glm::greaterThan(glm::vec3(m.Sphere) - m.Sphere.w, hi)))) continue;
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

// SE_GI_HURRY=0: every block in its turn, as at rest (for checks). -1: not asked.
static int HurryAsked() {
    static const int asked = [] { const char* v = std::getenv("SE_GI_HURRY"); return v && v[0] ? std::max(std::atoi(v), 0) : -1; }();
    return asked;
}

void VoxelLighting::Light(int level, const glm::vec3& sunDir, const glm::vec3& sunLight, const std::vector<Lamp>& lamps, bool whole) {
    const int r = config_.Resolution, lampCount = static_cast<int>(lamps.size());
    // (SE_GI_LIGHT_SHARE=1: the whole level every time, as before: for checks.)
    static const int shareAsked = [] { const char* v = std::getenv("SE_GI_LIGHT_SHARE"); return v && v[0] ? std::max(std::atoi(v), 1) : 0; }();
    // (A level filled again has its new edge to light: little of the rest with it.)
    const int        share      = shareAsked ? shareAsked : std::max(config_.LightShare, 1) * ((lastRefilled_ >> level & 1) ? std::max(config_.LightRest, 1) : 1);
    // What has changed since the level was lit: a light by more than 2 % (the exposure is in them,
    // and drifts), a place by 5 cm (a fifth of the finest voxel) or a direction by 1.5 degrees (a
    // torch in a hand is never quite still). Lamps are told by what they are, not by their place in
    // the list, which is sorted by how far they are.
    auto apart = [](const glm::vec3& a, const glm::vec3& b) { return glm::length(a - b) > 0.02f * std::max(glm::length(a), glm::length(b)); };
    auto same  = [&](const Lamp& a, const Lamp& b) {
        return a.PosRange.w == b.PosRange.w && a.Extra == b.Extra && a.DirCone.w == b.DirCone.w && glm::distance(glm::vec3(a.PosRange), glm::vec3(b.PosRange)) < 0.05f &&
               glm::distance(glm::vec3(a.DirCone), glm::vec3(b.DirCone)) < 0.026f && !apart(glm::vec3(a.ColorIntensity) * a.ColorIntensity.w, glm::vec3(b.ColorIntensity) * b.ColorIntensity.w);
    };
    LitBy& was = litBy_[level];
    if (apart(was.SunLight, sunLight) || (glm::dot(sunLight, sunLight) > 0.0f && glm::length(was.SunDir - sunDir) > 0.002f)) whole = true, still_ = 0;
    if (std::abs(was.Exposure - exposure_) > 0.02f * exposure_) whole = true;
    static thread_local std::vector<Lamp> sent, kept;
    kept.clear();
    sent = lamps;
    size_t from = 0;  // (both lists keep their order but for a few: the search goes on from the last one found)
    std::vector<uint8_t>& found = lampFound_;
    found.assign(was.Lamps.size(), 0);
    for (const Lamp& l : lamps) {
        bool known = false;
        for (size_t k = 0; k < was.Lamps.size() && !known; ++k) {
            const size_t at = (from + k) % was.Lamps.size();
            if (found[at] || !same(was.Lamps[at], l)) continue;
            known = true, found[at] = 1, from = at + 1;
            kept.push_back(was.Lamps[at]);  // (as it was lit by, so that a slow drift adds up)
        }
        if (!known) sent.push_back(l), kept.push_back(l);
    }
    for (size_t k = 0; k < was.Lamps.size(); ++k)
        if (!found[k]) sent.push_back(was.Lamps[k]);
    was.Lamps.swap(kept);
    const int changed = static_cast<int>(sent.size() - lamps.size());
    if (changed > 0) still_ = 0;
    if (HurryAsked() != 0 && config_.HurryFor > 0 && config_.Bounce) {
        for (size_t k = lamps.size(); k < lamps.size() + static_cast<size_t>(changed); ++k) {
            const glm::vec4 at = sent[k].PosRange;
            Hurry(glm::vec3(at), std::min(at.w, config_.MoverReach));  // (all round: what it lights sends the light everywhere)
        }
        for (const Hurried& h : hurried_) sent.push_back(h.lamp);
    }
    const int count = static_cast<int>(sent.size() - lamps.size());
    if (changed > 64) whole = true;
    if (whole) was.Lamps = lamps, was.SunDir = sunDir, was.SunLight = sunLight, was.Exposure = exposure_;
    Store(lampBuf_, lampCapacity_, sent.data(), sent.size() * sizeof(Lamp));  // (the lamps, then those that changed)
    lastShared_ = !whole && share > 1;
    const int blocks = (r + 3) / 4;
    if (!lightJobBuf_) {
        glGenBuffers(1, &lightJobBuf_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, lightJobBuf_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>((4 + static_cast<size_t>(blocks) * blocks * blocks) * sizeof(uint32_t)), nullptr, GL_DYNAMIC_COPY);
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
    lightSelect_->SetInt("uLightTurn", static_cast<int>(lightTurn_[level]++ % static_cast<uint32_t>(share)));
    lightSelect_->SetInt("uChangedCount", whole ? 0 : count);
    glUniform3i(glGetUniformLocation(lightSelect_->GetID(), "uLitFrom"), litFrom_.x, litFrom_.y, litFrom_.z);
    glUniform3i(glGetUniformLocation(lightSelect_->GetID(), "uLitTo"), litTo_.x, litTo_.y, litTo_.z);
    lightSelect_->Dispatch((blocks + 3) / 4, (blocks + 3) / 4, (blocks + 3) / 4);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
    shade_->Bind();
    if (bindArriving_) {
        bindArriving_(*shade_);
        shade_->SetFloat("uArrivingScale", exposureWas_ > 0.0f ? exposure_ / exposureWas_ : 1.0f);
    }
    BindMarch(*shade_, 8);
    BindNear(*shade_, 10);
    glBindImageTexture(1, albedo_, 0, GL_TRUE, 0, GL_READ_ONLY, GL_RGBA8);
    glBindImageTexture(2, normal_, 0, GL_TRUE, 0, GL_READ_ONLY, GL_RGBA8);
    glBindImageTexture(3, glow_, 0, GL_TRUE, 0, GL_READ_ONLY, GL_R32UI);
    glBindImageTexture(4, light_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R32UI);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, lampBuf_);
    shade_->SetInt("uLevel", level);
    shade_->SetInt("uLampCount", lampCount);
    // (SE_GI_VOXEL_SURFACE=0: the lamps' light at the voxel's centre, as before: for checks.)
    static const bool atSurface = [] { const char* v = std::getenv("SE_GI_VOXEL_SURFACE"); return !(v && v[0] == '0'); }();
    shade_->SetInt("uAtSurface", atSurface ? 1 : 0);
    shade_->SetInt("uBounceOn", config_.Bounce ? 1 : 0);
    // (SE_GI_SUN_WHOLE=1: whole voxels stop the sun, one ray a side, as before, for checks.)
    static const bool sunWhole = [] { const char* v = std::getenv("SE_GI_SUN_WHOLE"); return v && v[0] == '1'; }();
    shade_->SetInt("uSunWhole", sunWhole ? 1 : 0);
    glActiveTexture(GL_TEXTURE9);
    glBindTexture(GL_TEXTURE_3D, bounceTex_);
    shade_->SetInt("uBounce", 9);
    glActiveTexture(GL_TEXTURE0);
    for (int k = 0; k < config_.Levels; ++k) {
        const std::string at    = "[" + std::to_string(k) + "]";
        const glm::ivec3  first = centre_[k] - r / 2;
        glUniform4i(glGetUniformLocation(shade_->GetID(), ("uBounceFirst" + at).c_str()), first.x, first.y, first.z, 0);
        shade_->SetFloat("uBounceScale" + at, bounceExposure_[k] > 0.0f ? exposure_ / bounceExposure_[k] : 1.0f);
    }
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
    if (std::any_of(movers.begin(), movers.end(), [](const Mover& m) { return m.Moved; })) ++movedFor_;
    for (const Mover& m : movers) {
        if (glm::dot(m.Glow, m.Glow) > 0.0f) movingGlows_.push_back({m.Box, m.Glow});
        if (movers_.size() >= 5 * kMaxMovers) break;
        const glm::mat4 in = glm::inverse(m.Box), had = glm::inverse(m.Was);
        for (int r = 0; r < 3; ++r) moversWere_.push_back({had[0][r], had[1][r], had[2][r], had[3][r]});
        for (int r = 0; r < 3; ++r) movers_.push_back({in[0][r], in[1][r], in[2][r], in[3][r]});
        movers_.push_back(glm::vec4(m.Color, 0.0f)), movers_.push_back(glm::vec4(m.Glow, 0.0f));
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

void VoxelLighting::Hurry(const glm::vec3& at, float reach) {
    Lamp l{};
    l.PosRange = glm::vec4(at, reach);
    auto same  = std::find_if(hurried_.begin(), hurried_.end(), [&](const Hurried& h) { return glm::distance(glm::vec3(h.lamp.PosRange), at) < 0.5f; });
    if (same != hurried_.end()) hurried_.erase(same);
    else if (hurried_.size() >= 8) hurried_.erase(hurried_.begin());
    hurried_.push_back({l, config_.HurryFor});
}

void VoxelLighting::RunBounce(int level, int pass, const glm::ivec3& wasFirst) {
    constexpr uint32_t kJobs = 1u << 17;
    const int          h     = config_.Resolution / 2;
    const glm::ivec3   first = centre_[level] - h;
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
    const bool        fresh    = !hurried_.empty() && still_ < config_.HurryFresh;
    const bool        changing = fresh && steady;
    auto common = [&](ComputeShader& shader) {
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, jobBuf_);
        glBindImageTexture(0, bounceTex_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_RGBA16F);
        shader.SetInt("uLevel", level);
        glUniform1ui(glGetUniformLocation(shader.GetID(), "uTurn"), &shader == select_.get() ? bounceLevelTurn_[level] : changing ? 0u : bounceTurn_);
        glUniform3i(glGetUniformLocation(shader.GetID(), "uFirst"), first.x, first.y, first.z);
    };
    select_->Bind();
    BindMarch(*select_, 8);
    common(*select_);
    select_->SetInt("uPass", pass);
    select_->SetInt("uShare", std::max(1, config_.BounceShare) * (hurried_.empty() ? 1 : std::max(1, config_.BounceRest)));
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
    select_->SetInt("uMips", config_.Mips ? 1 : 0);
    select_->SetInt("uFresh", bounceFresh_[level] > 0 ? 1 : 0);
    if (pass == 0 && bounceFresh_[level] > 0) --bounceFresh_[level];
    glUniform3i(glGetUniformLocation(select_->GetID(), "uWasFirst"), wasFirst.x, wasFirst.y, wasFirst.z);
    const int groups = (h + 3) / 4;
    select_->Dispatch(groups, groups, groups);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    if (pass == 1) return;
    bounce_->Bind();
    Bind(*bounce_, 8);
    BindNear(*bounce_, 10);
    common(*bounce_);
    glActiveTexture(GL_TEXTURE11);
    glBindTexture(GL_TEXTURE_CUBE_MAP, sky_);
    glActiveTexture(GL_TEXTURE0);
    bounce_->SetInt("uSky", 11);
    bounce_->SetInt("uHasSky", sky_ ? 1 : 0);
    bounce_->SetFloat("uSkyLod", skyLod_);
    bounce_->SetFloat("uSkyScale", skyScale_);
    bounce_->SetInt("uMaxFrames", fresh ? 1 : std::max(1, config_.BounceFrames));
    // (SE_GI_BURIED=0: what is inside a wall lights it, as before, for checks.)
    static const bool buried = [] { const char* v = std::getenv("SE_GI_BURIED"); return !(v && v[0] == '0'); }();
    bounce_->SetInt("uBuried", buried ? 1 : 0);
    static const int diag = [] { const char* v = std::getenv("SE_GI_BOUNCE_DIAG"); return v && v[0] ? std::atoi(v) : 0; }();
    bounce_->SetInt("uDiag", diag);
    bounce_->SetFloat("uMaxRay", config_.BounceMaxRay);
    bounce_->SetFloat("uMaxDistance", 200.0f);
    bounce_->SetFloat("uScale", bounceExposure_[level] > 0.0f ? exposure_ / bounceExposure_[level] : 1.0f);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, jobBuf_);
    glDispatchComputeIndirect(0);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    ++bounceTurn_, ++bounceLevelTurn_[level];
}

void VoxelLighting::Update(ClusterRenderer& clusters, const glm::vec3& eye, const glm::vec3& sunDir, const glm::vec3& sunLight, const std::vector<Lamp>& lamps,
                           float preExposure) {
    if (!ready_) return;
    exposureWas_ = exposureWas_ > 0.0f ? exposure_ : preExposure, exposure_ = preExposure;
    sunDir_ = sunDir, sunLight_ = sunLight;
    ++still_;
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
        still_ = 0;  // (a door opened: the light behind it comes through)
        for (bool& s : stale_) s = true;
    }
    int refilled[kMaxLevels], refills = 0;
    bool      kept = false;  // the one filled again was there before: only its new edge is filled and lit
    // (SE_GI_LIGHT_SHARE: every level whole each time, for checks.)
    static const bool everyTime = [] { const char* v = std::getenv("SE_GI_LIGHT_SHARE"); return v && v[0]; }();
    const int moved = std::max(2, static_cast<int>(std::ceil(config_.RefillMoved / config_.FinestVoxel)));
    for (int k = 0; k < config_.Levels; ++k) {
        const float      s  = VoxelSize(k);
        const glm::ivec3 at = 2 * glm::ivec3(glm::round(eye / (2.0f * s)));  // (whole blocks of the bounced light)
        if (filled_[k] && !stale_[k] && glm::all(glm::lessThanEqual(glm::abs(at - centre_[k]), glm::ivec3(moved)))) continue;
        if (filled_[k] && refills > 0) continue;  // (one an update: what it holds is good for the few that the others wait)
        const glm::ivec3 was = centre_[k];
        kept       = filled_[k] && !stale_[k] && !everyTime && ShiftLevel(k, at - was);
        stale_[k]  = false;
        centre_[k] = at;
        lowest_[k] = (glm::vec3(at) - static_cast<float>(config_.Resolution / 2)) * s;
        filled_[k] = true;
        if (kept) FillEdge(clusters, k);
        else Fill(clusters, k);
        BuildDistance(k);
        if (config_.Bounce) RunBounce(k, 1, bounceKnown_[k] ? was - config_.Resolution / 2 : glm::ivec3(1 << 24));
        bounceKnown_[k] = true;
        bounceFresh_[k] = 2;  // (its next two turns: the list may have had no room at the first)
        refilled[refills++] = k;
        lastRefilled_ |= 1 << k;
    }
    for (const Box& b : refresh_)
        for (int k = 0; k < config_.Levels; ++k)
            if (!(lastRefilled_ >> k & 1)) Fill(clusters, k, &b), glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    if (!refresh_.empty())
        for (int k = 0; k < config_.Levels; ++k)
            if (!(lastRefilled_ >> k & 1)) BuildDistance(k);
    if (!refresh_.empty()) MarkMixed(0);
    else if (refills > 0) MarkMixed(refilled[0]);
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
    // At rest one update in LightRest: a sixteenth of a level takes the GPU as long as a quarter, for it waits
    // for the slowest of its rays.
    const bool rests = still_ > config_.RestAfter && hurried_.empty() && !everyTime;
    // And the bounce half way between two of them, not in the same frame.
    const int  turns = std::max(config_.LightRest, 1), turn = static_cast<int>(restTurn_++ % static_cast<uint32_t>(turns));
    if (kept) restTurn_ = 1;
    if (rests && refills == 0 && relight_ == 0 && turn != 0) {
        if (turn == turns / 2) BounceTurn(first ? urgent : -1);
        return;
    }
    if (!kept) litFrom_ = glm::ivec3(0), litTo_ = glm::ivec3(config_.Resolution);
    if (refills == 0) {
        const int level = first ? urgent : nextLight_;
        Light(level, toSun, sunLight, lamps, false);
        lastLit_       = level;
        lastLitLevels_ = 1 << level;
        if (!first) nextLight_ = (nextLight_ + 1) % config_.Levels;
    } else {
        for (int i = 0; i < refills; ++i) Light(refilled[i], toSun, sunLight, lamps, !kept);
        litFrom_ = glm::ivec3(0), litTo_ = glm::ivec3(config_.Resolution);
        lastLitLevels_ = lastRefilled_;
    }
    for (int k = 0; k < config_.Levels; ++k)
        if ((relight_ >> k & 1) && !(lastLitLevels_ >> k & 1)) Light(k, toSun, sunLight, lamps, false), lastLitLevels_ |= 1 << k;
    relight_ = 0;
    if (marks_) marks_->Mark("voxels: lit");
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    if (config_.Mips) Coarser();
    if (marks_) marks_->Mark("voxels: coarser");
    if (!rests || turns < 2) BounceTurn(first ? urgent : -1);
}

// The light bounced once more in one level: `level`, or the next in turn (-1).
void VoxelLighting::BounceTurn(int level) {
    if (!config_.Bounce) return;
    const bool next = level < 0;
    if (next) level = nextBounce_;
    steadyFor_ = !hurried_.empty() && still_ < config_.HurryFresh ? steadyFor_ + 1 : 0;
    RunBounce(level, 0, glm::ivec3(0));
    bounceExposure_[level] = exposure_;
    if (next) nextBounce_ = (nextBounce_ + 1) % config_.Levels;
}

// The light of each level taken over by the ones coarser than it, where they overlap.
void VoxelLighting::Coarser() {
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

// What a level holds moved with it by `by` voxels, a side at a time through a copy: the part that is still in
// it is litFrom_ to litTo_. False: nothing of it is left.
bool VoxelLighting::ShiftLevel(int level, const glm::ivec3& by) {
    const int r = config_.Resolution;
    if (glm::any(glm::greaterThanEqual(glm::abs(by), glm::ivec3(r)))) return false;
    if (!shiftWork_) shiftWork_ = Make3D(GL_R32UI, r, r, r);
    const glm::ivec3 from = glm::max(by, glm::ivec3(0)), to = glm::max(-by, glm::ivec3(0)), size = r - glm::abs(by);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT);
    const std::pair<uint32_t, int> held[] = {{mask_, 1}, {glow_, 1}, {albedo_, 6}, {normal_, 6}, {light_, 6}};  // (and its sides)
    for (const auto& [texture, sides] : held)
        for (int side = 0; side < sides; ++side) {
            glCopyImageSubData(texture, GL_TEXTURE_3D, 0, side * r + from.x, from.y, level * r + from.z, shiftWork_, GL_TEXTURE_3D, 0, 0, 0, 0, size.x, size.y, size.z);
            glCopyImageSubData(shiftWork_, GL_TEXTURE_3D, 0, 0, 0, 0, texture, GL_TEXTURE_3D, 0, side * r + to.x, to.y, level * r + to.z, size.x, size.y, size.z);
        }
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    litFrom_ = to, litTo_ = to + size;
    return true;
}

// Of a level that ShiftLevel moved, what came into it: the slabs outside litFrom_ to litTo_, an axis at a time.
void VoxelLighting::FillEdge(ClusterRenderer& clusters, int level) {
    const float s = VoxelSize(level);
    glm::ivec3  from(0), to(config_.Resolution);
    for (int axis = 0; axis < 3; ++axis) {
        glm::ivec3 lo = from, hi = to;
        if (litFrom_[axis] > 0) hi[axis] = litFrom_[axis];
        else lo[axis] = litTo_[axis];
        from[axis] = litFrom_[axis], to[axis] = litTo_[axis];
        if (glm::any(glm::lessThanEqual(hi, lo))) continue;
        // (Half a voxel in from each end: Fill takes whole voxels.)
        const Box slab{lowest_[level] + (glm::vec3(lo) + 0.5f) * s, lowest_[level] + (glm::vec3(hi) - 0.5f) * s};
        Fill(clusters, level, &slab);
        glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    }
    ++fills_;
}

void VoxelLighting::BindMarch(ComputeShader& shader, int unit) const {
    shader.SetInt("uMoverCount", static_cast<int>(movers_.size() / 5));
    if (!movers_.empty()) glUniform4fv(glGetUniformLocation(shader.GetID(), "uMovers"), static_cast<GLsizei>(movers_.size()), &movers_[0].x), glUniform4fv(glGetUniformLocation(shader.GetID(), "uMoversWere"), static_cast<GLsizei>(moversWere_.size()), &moversWere_[0].x);
    shader.SetInt("uVoxRes", config_.Resolution);
    shader.SetInt("uVoxLevels", config_.Levels);
    for (int k = 0; k < config_.Levels; ++k) shader.SetVec4("uVoxLevel[" + std::to_string(k) + "]", glm::vec4(lowest_[k], VoxelSize(k)));
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_3D, mask_);
    shader.SetInt("uVoxMask", unit);
    // (On a unit of its own, past those the GI's shaders use. SE_GI_VOXEL_SKIP=0: voxel by voxel, for checks.)
    static const bool skip = [] { const char* v = std::getenv("SE_GI_VOXEL_SKIP"); return !(v && v[0] == '0'); }();
    static const bool skipNear = [] { const char* v = std::getenv("SE_GI_VOXEL_SKIP_NEAR"); return v && v[0] == '1'; }();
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

void VoxelLighting::Bind(ComputeShader& shader, int firstUnit) const {
    BindMarch(shader, firstUnit);
    glActiveTexture(GL_TEXTURE0 + firstUnit + 1);
    glBindTexture(GL_TEXTURE_3D, light_);
    shader.SetInt("uVoxLight", firstUnit + 1);
    glActiveTexture(GL_TEXTURE0);
}

}  // namespace se::gi
