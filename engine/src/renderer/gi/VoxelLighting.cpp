#include "engine/renderer/gi/VoxelLighting.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

#include "engine/Log.h"
#include "engine/renderer/ClusterRenderer.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/Texture.h"
#include "engine/renderer/TextureMaterial.h"

namespace se::gi {

namespace {

// The levels, the mask and the march: a voxel's sides are bits 0..5 (-x +x -y +y -z +z) of its
// mask texel; level k is the mask's slab z in [k res, (k + 1) res). The light of side s is at
// x + s res of the light texture, in the same slab. Light is packed as RGB9E5 (three 9-bit
// mantissas, a shared exponent): what a 32-bit image can hold without losing the bright lamps.
const char* kMarchGlsl = R"(
uniform int  uVoxRes;
uniform int  uVoxLevels;
uniform vec4 uVoxLevel[4];  // xyz: the level's lowest corner (m), w: its voxel's size (m)
uniform usampler3D uVoxMask;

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
float voxSize(int k) { return uVoxLevel[k].w; }
// The finest level that holds p a voxel inside its sides (-1: none).
int voxLevelAt(vec3 p) {
    for (int k = 0; k < uVoxLevels; ++k) {
        vec3 g = (p - uVoxLevel[k].xyz) / uVoxLevel[k].w;
        if (all(greaterThanEqual(g, vec3(1.0))) && all(lessThan(g, vec3(float(uVoxRes) - 1.0)))) return k;
    }
    return -1;
}
// The first voxel the ray o + d t meets for t from tMin to tMax, in the finest level that holds
// where it is, then in each coarser one as it leaves the last: its level, cell and distance.
bool voxMarch(vec3 o, vec3 d, float tMin, float tMax, out int level, out ivec3 cell, out float tHit) {
    level = -1;
    cell  = ivec3(0);
    tHit  = tMax;
    float t = tMin;
    for (int k = 0; k < uVoxLevels; ++k) {
        float s  = uVoxLevel[k].w;
        vec3  lo = uVoxLevel[k].xyz;
        vec3  g  = (o + d * t - lo) / s;
        if (any(lessThan(g, vec3(0.0))) || any(greaterThanEqual(g, vec3(float(uVoxRes))))) continue;
        ivec3 c      = clamp(ivec3(floor(g)), ivec3(0), ivec3(uVoxRes - 1));
        ivec3 stepI  = ivec3(sign(d));
        vec3  bound  = lo + (vec3(c) + vec3(greaterThan(d, vec3(0.0)))) * s;
        vec3  tNext  = vec3(abs(d.x) > 1e-7 ? (bound.x - o.x) / d.x : 1e30,
                            abs(d.y) > 1e-7 ? (bound.y - o.y) / d.y : 1e30,
                            abs(d.z) > 1e-7 ? (bound.z - o.z) / d.z : 1e30);
        vec3  tDelta = vec3(abs(d.x) > 1e-7 ? s / abs(d.x) : 1e30, abs(d.y) > 1e-7 ? s / abs(d.y) : 1e30, abs(d.z) > 1e-7 ? s / abs(d.z) : 1e30);
        int   zOff   = k * uVoxRes;
        for (int i = 0; i < 3 * uVoxRes; ++i) {
            if (texelFetch(uVoxMask, ivec3(c.x, c.y, c.z + zOff), 0).r != 0u) {
                level = k, cell = c, tHit = t;
                return true;
            }
            if (tNext.x < tNext.y && tNext.x < tNext.z) { t = tNext.x; tNext.x += tDelta.x; c.x += stepI.x; }
            else if (tNext.y < tNext.z)                 { t = tNext.y; tNext.y += tDelta.y; c.y += stepI.y; }
            else                                        { t = tNext.z; tNext.z += tDelta.z; c.z += stepI.z; }
            if (t > tMax) return false;
            if (any(lessThan(c, ivec3(0))) || any(greaterThanEqual(c, ivec3(uVoxRes)))) break;
        }
    }
    return false;
}
)";

const char* kRadianceGlsl = R"(
uniform usampler3D uVoxLight;
vec3 voxSide(int k, ivec3 c, int side) {
    return voxUnpack(texelFetch(uVoxLight, ivec3(c.x + side * uVoxRes, c.y, c.z + k * uVoxRes), 0).r);
}
// The light a voxel sends back along -d: its sides that face the ray, each by how squarely; if
// none does (the ray grazes it, or meets a back), the mean of the sides it has.
vec3 voxRadiance(int k, ivec3 c, vec3 d) {
    uint  m   = texelFetch(uVoxMask, ivec3(c.x, c.y, c.z + k * uVoxRes), 0).r;
    vec3  w   = d * d, sum = vec3(0.0);
    float ws  = 0.0;
    for (int a = 0; a < 3; ++a) {
        int side = 2 * a + (d[a] > 0.0 ? 0 : 1);
        if ((m & (1u << uint(side))) != 0u) { sum += w[a] * voxSide(k, c, side); ws += w[a]; }
    }
    if (ws < 1e-3) {
        for (int side = 0; side < 6; ++side)
            if ((m & (1u << uint(side))) != 0u) { sum += voxSide(k, c, side); ws += 1.0; }
    }
    return sum / max(ws, 1e-6);
}
// The light about p on level k from the eight voxels round it, each by how near (trilinear: as
// Lumen reads its surface cache between texels) and by how squarely its sides face the ray; a voxel
// with no side facing the ray (a wall's back, past the hit) gives nothing. If none gives, fallback.
vec3 voxLightAt(int k, vec3 p, vec3 d, vec3 fallback) {
    vec3  g   = (p - uVoxLevel[k].xyz) / uVoxLevel[k].w - 0.5;
    ivec3 b   = ivec3(floor(g));
    vec3  f   = g - vec3(b);
    vec3  w2  = d * d, sum = vec3(0.0);
    float all = 0.0;
    for (int n = 0; n < 8; ++n) {
        ivec3 o = ivec3(n & 1, (n >> 1) & 1, n >> 2);
        ivec3 c = b + o;
        if (any(lessThan(c, ivec3(0))) || any(greaterThanEqual(c, ivec3(uVoxRes)))) continue;
        uint m = texelFetch(uVoxMask, ivec3(c.x, c.y, c.z + k * uVoxRes), 0).r;
        if (m == 0u) continue;
        vec3  t  = mix(vec3(1.0) - f, f, vec3(o));
        float tw = t.x * t.y * t.z;
        for (int a = 0; a < 3; ++a) {
            int side = 2 * a + (d[a] > 0.0 ? 0 : 1);
            if ((m & (1u << uint(side))) != 0u) { sum += tw * w2[a] * voxSide(k, c, side); all += tw * w2[a]; }
        }
    }
    return all > 1e-4 ? sum / all : fallback;
}
// The light a cone of this radius picks up where it meets the voxels (found in level k, cell c, at
// p just inside it): read from the levels whose voxels are as wide as the cone there (each coarser
// level holds the mean of the finer one where they overlap: a mip chain), blended by how far between
// two it falls; as Lumen reads its surface cache at the cone's footprint. p: where the ray enters
// the voxel it meets.
vec3 voxRadianceCone(int k, ivec3 c, vec3 p, vec3 d, float radius) {
    vec3  fine = voxLightAt(k, p, d, voxRadiance(k, c, d));
    float lf   = log2(max(radius, 1e-4) / voxSize(k));
    if (lf <= 0.0) return fine;
    int l0 = k + int(floor(lf));
    if (l0 >= uVoxLevels - 1) return voxLightAt(uVoxLevels - 1, p, d, fine);
    vec3 a = l0 == k ? fine : voxLightAt(l0, p, d, fine);
    return mix(a, voxLightAt(l0 + 1, p, d, a), fract(lf));
}
)";

const std::string& TraceSource() {
    static const std::string s = std::string(kMarchGlsl) + kRadianceGlsl;
    return s;
}

const char* kClearSource = R"(
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(r32ui, binding = 0) uniform writeonly uimage3D uMask;
layout(r32ui, binding = 3) uniform writeonly uimage3D uGlow;
uniform int uRes, uLevel;
void main() {
    ivec3 c = ivec3(gl_GlobalInvocationID);
    if (any(greaterThanEqual(c, ivec3(uRes)))) return;
    ivec3 at = ivec3(c.x, c.y, c.z + uLevel * uRes);
    imageStore(uMask, at, uvec4(0u));
    imageStore(uGlow, at, uvec4(0u));
}
)";

// The triangles into the voxels. One thread a triangle: each voxel of the level its triangle overlaps
// (the separating axis test of Akenine-Moller) gets the sides the triangle faces (each axis its
// normal leans along by more than 0.2), its colour and normal on those sides, and its glow (the
// brightest a voxel is given). voxWrite: p0 to p2 in the world, nv a normal on the triangle's outer
// side.
const char* kVoxelWriteGlsl = R"(
layout(r32ui, binding = 0) uniform uimage3D uMask;
layout(rgba8, binding = 1) uniform writeonly image3D uAlbedo;
layout(rgba8, binding = 2) uniform writeonly image3D uNormal;
layout(r32ui, binding = 3) uniform uimage3D uGlow;
uniform int  uRes, uLevel;
uniform vec4 uBox;  // the level's lowest corner (m), its voxel's size (m)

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
    vec3  g0 = (p0 - uBox.xyz) / uBox.w, g1 = (p1 - uBox.xyz) / uBox.w, g2 = (p2 - uBox.xyz) / uBox.w;
    ivec3 lo = max(ivec3(floor(min(min(g0, g1), g2))), ivec3(0));
    ivec3 hi = min(ivec3(floor(max(max(g0, g1), g2))), ivec3(uRes - 1));
    if (any(greaterThan(lo, hi))) return;
    uint glowBits = dot(glow, glow) > 0.0 ? voxPack(glow) : 0u;
    int  zOff     = uLevel * uRes;
    for (int z = lo.z; z <= hi.z; ++z)
        for (int y = lo.y; y <= hi.y; ++y)
            for (int x = lo.x; x <= hi.x; ++x) {
                vec3 cc = vec3(x, y, z) + 0.5;
                if (!overlaps(g0 - cc, g1 - cc, g2 - cc)) continue;
                ivec3 at = ivec3(x, y, z + zOff);
                // (alpha: how far the triangle's plane is from the voxel's centre along the normal, in
                // voxels, -1..1 as 0..1: where the surface is, for its light to be worked out there)
                vec4  nOut = vec4(nf * 0.5 + 0.5, clamp(dot(nf, g0 - cc) * 0.5 + 0.5, 0.0, 1.0));
                imageAtomicOr(uMask, at, sides);
                for (int side = 0; side < 6; ++side) {
                    if ((sides & (1u << uint(side))) == 0u) continue;
                    ivec3 as = ivec3(x + side * uRes, y, z + zOff);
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

// Each side of each voxel of a level: the sun and the lamps on it (as point_lights.glsl falls
// them off), each seen or not by a ray through the voxels from a voxel out along its normal, sent
// back by a matt surface (colour / pi), plus the voxel's glow.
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

float cone(int i, vec3 fromLight) {
    float w = lamps[i].dirCone.w;
    if (w < 0.5) return 1.0;
    float c        = dot(lamps[i].dirCone.xyz, fromLight);
    float cosOuter = w - 2.0;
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
void main() {
    ivec3 c = ivec3(gl_GlobalInvocationID);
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
        if (sun && nl > 0.0 && !voxMarch(from, uSunDir, 0.0, 1.0e4, lv, hc, th)) e += uSunLight * nl;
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
            if (dist > 1e-3 && voxMarch(from, ray / dist, 0.0, dist - (0.3 + 1.75 * s), lv, hc, th)) continue;
            e += add;
        }
        imageStore(uOut, at, uvec4(voxPack(albedo * (1.0 / 3.14159265) * e + glow)));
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
void main() {
    if (uHasMap == 1) mats[2 * uIndex].rgb = pow(max(textureLod(uMap, vec2(0.5), 20.0).rgb, vec3(0.0)), vec3(2.2));
    if (uHasGlowMap == 1) mats[2 * uIndex + 1].rgb *= pow(max(textureLod(uGlowMap, vec2(0.5), 20.0).rgb, vec3(0.0)), vec3(2.2));
}
)";

std::shared_ptr<ComputeShader> Make(const std::string& body, const char* name) {
    auto shader = std::make_shared<ComputeShader>();
    if (!shader->LoadFromSource("#version 430 core\n" + body)) {
        SE_LOG_ERROR("[voxel lighting] the {} shader did not build", name);
        return nullptr;
    }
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

VoxelLighting::VoxelLighting() = default;
VoxelLighting::~VoxelLighting() { Shutdown(); }

bool VoxelLighting::Init(const VoxelLightingConfig& config) {
    Shutdown();
    config_        = config;
    config_.Levels = std::clamp(config_.Levels, 1, kMaxLevels);
    config_.Resolution = std::max(8, config_.Resolution / 4 * 4);
    clear_    = Make(kClearSource, "clear");
    voxelize_ = Make(std::string(kMarchGlsl) + kVoxelizeHead + kVoxelWriteGlsl + kVoxelizeMain, "voxelize");
    voxelizePlain_ = Make(std::string(kMarchGlsl) + kVoxelizePlainHead + kVoxelWriteGlsl + kVoxelizePlainMain, "voxelize plain meshes");
    shade_    = Make(std::string(kMarchGlsl) + kShadeSource, "light");
    down_     = Make(std::string(kMarchGlsl) + kDownSource, "light mips");
    mean_     = Make(kMeanSource, "material");
    if (!clear_ || !voxelize_ || !shade_ || !down_ || !mean_) return false;
    const int r = config_.Resolution, l = config_.Levels;
    mask_   = Make3D(GL_R32UI, r, r, r * l);
    glow_   = Make3D(GL_R32UI, r, r, r * l);
    albedo_ = Make3D(GL_RGBA8, r * 6, r, r * l);
    normal_ = Make3D(GL_RGBA8, r * 6, r, r * l);
    light_  = Make3D(GL_R32UI, r * 6, r, r * l);
    for (bool& f : filled_) f = false;
    plainSignature_ = 0, plainAge_ = 1000;
    nextLight_ = fills_ = 0;
    ready_     = true;
    return true;
}

void VoxelLighting::Shutdown() {
    for (uint32_t* t : {&mask_, &glow_, &albedo_, &normal_, &light_})
        if (*t) glDeleteTextures(1, t), *t = 0;
    for (uint32_t* b : {&workBuf_, &matBuf_, &lampBuf_, &meanBuf_})
        if (*b) glDeleteBuffers(1, b), *b = 0;
    workCapacity_ = lampCapacity_ = matCount_ = 0;
    clear_.reset(), voxelize_.reset(), voxelizePlain_.reset(), shade_.reset(), down_.reset(), mean_.reset();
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
        mean_->SetInt("uHasMap", map ? 1 : 0);
        mean_->SetInt("uHasGlowMap", glowMap ? 1 : 0);
        mean_->Dispatch(1, 1, 1);
    }
    glActiveTexture(GL_TEXTURE0);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    matCount_ = count;
}

void VoxelLighting::Fill(ClusterRenderer& clusters, int level) {
    const int   r = config_.Resolution;
    const float s = VoxelSize(level);
    clear_->Bind();
    glBindImageTexture(0, mask_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R32UI);
    glBindImageTexture(3, glow_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R32UI);
    clear_->SetInt("uRes", r);
    clear_->SetInt("uLevel", level);
    clear_->Dispatch(r / 4, r / 4, r / 4);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);

    const glm::vec3 lo = lowest_[level], hi = lo + glm::vec3(static_cast<float>(r) * s);
    clusters.LeafClustersIn(lo, hi, work_);
    lastClusters_ += work_.size();
    ++fills_;
    if (work_.empty()) {
        FillPlain(level);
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
    glBindImageTexture(0, mask_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
    glBindImageTexture(1, albedo_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(2, normal_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(3, glow_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
    voxelize_->SetInt("uRes", r);
    voxelize_->SetInt("uLevel", level);
    voxelize_->SetInt("uWorkCount", static_cast<int>(work_.size()));
    voxelize_->SetVec4("uBox", glm::vec4(lo, s));
    constexpr size_t kGroups = 65535;
    for (size_t first = 0; first < work_.size(); first += kGroups) {
        voxelize_->SetInt("uWorkFirst", static_cast<int>(first));
        voxelize_->Dispatch(static_cast<uint32_t>(std::min(kGroups, work_.size() - first)), 1, 1);
    }
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    FillPlain(level);
}

void VoxelLighting::FillPlain(int level) {
    if (!plain_ || plain_->empty() || !voxelizePlain_) return;
    const int       r  = config_.Resolution;
    const float     s  = VoxelSize(level);
    const glm::vec3 lo = lowest_[level], hi = lo + glm::vec3(static_cast<float>(r) * s);
    voxelizePlain_->Bind();
    glBindImageTexture(0, mask_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
    glBindImageTexture(1, albedo_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(2, normal_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(3, glow_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
    voxelizePlain_->SetInt("uRes", r);
    voxelizePlain_->SetInt("uLevel", level);
    voxelizePlain_->SetVec4("uBox", glm::vec4(lo, s));
    constexpr uint32_t kGroups = 65535, kThreads = 128;
    for (const PlainMesh& m : *plain_) {
        if (!m.Vertices || !m.Indices || m.IndexCount < 3 || m.Stride < 6) continue;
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

void VoxelLighting::Light(int level, const glm::vec3& sunDir, const glm::vec3& sunLight, int lampCount) {
    const int r = config_.Resolution;
    shade_->Bind();
    BindMarch(*shade_, 8);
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
    shade_->SetVec3("uSunDir", sunDir);
    shade_->SetVec3("uSunLight", sunLight);
    shade_->Dispatch(r / 4, r / 4, r / 4);
}

void VoxelLighting::Update(ClusterRenderer& clusters, const glm::vec3& eye, const glm::vec3& sunDir, const glm::vec3& sunLight, const std::vector<Lamp>& lamps,
                           float preExposure) {
    if (!ready_) return;
    if (clusters.BucketCount() != matCount_) Materials(clusters);
    lastClusters_ = 0;
    lastRefilled_ = 0, lastLit_ = -1;
    lastPlain_ = 0;
    if (frozen_) {
        bool all = true;
        for (int k = 0; k < config_.Levels; ++k) all = all && filled_[k];
        if (all) return;
    }
    // The plain meshes that stand still are others than at the last fill: every level again, no more
    // often than every 30 updates (a door swinging does not fill them each frame).
    if (++plainAge_ >= 30 && plainWanted_ != plainSignature_) {
        plainSignature_ = plainWanted_, plainAge_ = 0;
        for (bool& f : filled_) f = false;
    }
    int refilled[kMaxLevels], refills = 0;
    for (int k = 0; k < config_.Levels; ++k) {
        const float      s  = VoxelSize(k);
        const glm::ivec3 at = glm::ivec3(glm::round(eye / s));
        if (filled_[k] && glm::all(glm::lessThanEqual(glm::abs(at - centre_[k]), glm::ivec3(config_.RefillMoved)))) continue;
        centre_[k] = at;
        lowest_[k] = (glm::vec3(at) - static_cast<float>(config_.Resolution / 2)) * s;
        filled_[k] = true;
        Fill(clusters, k);
        refilled[refills++] = k;
        lastRefilled_ |= 1 << k;
    }
    Store(lampBuf_, lampCapacity_, lamps.data(), lamps.size() * sizeof(Lamp));
    shade_->Bind();
    shade_->SetFloat("uPre", glowOn_ ? preExposure : 0.0f);
    const glm::vec3 toSun = glm::length(sunDir) > 1e-6f ? glm::normalize(sunDir) : glm::vec3(0.0f, 1.0f, 0.0f);
    if (refills == 0) {
        Light(nextLight_, toSun, sunLight, static_cast<int>(lamps.size()));
        lastLit_   = nextLight_;
        nextLight_ = (nextLight_ + 1) % config_.Levels;
    } else {
        for (int i = 0; i < refills; ++i) Light(refilled[i], toSun, sunLight, static_cast<int>(lamps.size()));
    }
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    if (config_.Mips) {
        const int r = config_.Resolution;
        down_->Bind();
        BindMarch(*down_, 8);
        glBindImageTexture(4, light_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_R32UI);
        for (int k = 1; k < config_.Levels; ++k) {
            down_->SetInt("uLevel", k);
            down_->Dispatch(r / 4, r / 4, r / 4);
            glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
        }
    }
}

void VoxelLighting::BindMarch(ComputeShader& shader, int unit) const {
    shader.SetInt("uVoxRes", config_.Resolution);
    shader.SetInt("uVoxLevels", config_.Levels);
    for (int k = 0; k < config_.Levels; ++k) shader.SetVec4("uVoxLevel[" + std::to_string(k) + "]", glm::vec4(lowest_[k], VoxelSize(k)));
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_3D, mask_);
    shader.SetInt("uVoxMask", unit);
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
