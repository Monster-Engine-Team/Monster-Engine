#include "engine/renderer/gi/WorldCascades.h"

#include <glad/glad.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <vector>

#include "engine/Log.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/GpuMarks.h"

namespace se::gi {

namespace {

constexpr int kCascades = WorldCascades::kCascades;
constexpr int kPool[kCascades] = {262144, 65536, 20480, 6144};  // probes of each cascade
constexpr int kProbes = kPool[0] + kPool[1] + kPool[2] + kPool[3];
constexpr int kSlots = 1 << 20, kSide = 9, kAcross = 256;     // of the table; the nodes of a probe's light; probes a row of them
constexpr int kBook = 48;                                     // words before the lists

constexpr int Directions(int c) { return 16 << (2 * c); }
constexpr int BinFirst(int c) { return c == 0 ? 0 : BinFirst(c - 1) + kPool[c - 1] * Directions(c - 1); }
constexpr int JoinFirst(int c) { return c <= 1 ? 0 : JoinFirst(c - 1) + kPool[c - 1] * Directions(c - 1); }
constexpr int kBins = BinFirst(kCascades), kJoins = JoinFirst(kCascades);

std::string List(int (*of)(int)) {
    std::string s = "int[4](";
    for (int c = 0; c < kCascades; ++c) s += std::to_string(of(c)) + (c + 1 < kCascades ? ", " : ")");
    return s;
}

// The square to the sphere and back, equal areas (Clarberg 2008). The axes fall on corners of its 4 x 4 parts and on
// nodes of its 9 x 9.
const char* kSquare = R"(
vec2 worldSigns(vec2 v) { return vec2(v.x < 0.0 ? -1.0 : 1.0, v.y < 0.0 ? -1.0 : 1.0); }
vec2 worldSquare(vec3 d) {
    vec3  a = abs(d);
    float r = sqrt(max(1.0 - a.z, 0.0)), most = max(a.x, a.y);
    float turn = most > 0.0 ? atan(min(a.x, a.y), most) * 0.63661977 : 0.0;
    if (a.x < a.y) turn = 1.0 - turn;
    vec2 s = vec2(r - turn * r, turn * r);
    if (d.z < 0.0) s = 1.0 - s.yx;
    return s * worldSigns(d.xy) * 0.5 + 0.5;
}
vec3 worldSphere(vec2 s) {
    s = s * 2.0 - 1.0;
    float x = abs(s.x), y = abs(s.y), within = 1.0 - x - y, r = 1.0 - abs(within), turn = (r > 0.0 ? (y - x) / r + 1.0 : 1.0) * 0.78539816, f = r * sqrt(max(2.0 - r * r, 0.0));
    return vec3(vec2(f * cos(turn), f * sin(turn)) * worldSigns(s), within < 0.0 ? r * r - 1.0 : 1.0 - r * r);
}
)";

// How a surface finds its light: the cell for its distance, and the table.
const char* kFind = R"(
const float kWorldSky = 60000.0;
const float kWorldOver = 0.25, kWorldLift = 0.08;  // of a doubling, where two sizes of cell are mixed; of a cell, off the surface
const uint  kWorldTouched = 0x80000000u, kWorldAside = 0x40000000u, kWorldIndex = 0x3fffffffu;  // (aside: no ray has started there lately)
uniform vec3  uWorldEye;
uniform float uWorldGrow, uWorldCell, uWorldScale;
uniform int   uWorldSecond, uWorldTurn, uWorldApart, uWorldRepeats;
// Light on its way into a picture of 16 bits: half a step more, as what is stored there is cut and not rounded
// (packHalf2x16 rounds). It goes through three for each time it is thrown back, and lost a little in each.
vec4 worldHalf(vec4 v) { return v + sign(v) * exp2(floor(log2(max(abs(v), 6.2e-5))) - 11.0); }
uvec2 worldKey(ivec3 cell, int level, int cascade) {  // where to look, and what to look for (0: nobody); level: + 16 * which of the cell's probes, + 64 * the way it faces
    uvec3 v = uvec3(cell) * uvec3(0x8da6b343u, 0xd8163841u, 0xcb1ab31fu);
    uint  h = v.x ^ v.y ^ v.z ^ (uint(level * 4 + cascade) * 0x9e3779b9u), k = h;
    h ^= h >> 16, h *= 0x85ebca6bu, h ^= h >> 13, h *= 0xc2b2ae35u, h ^= h >> 16;
    k = (uint(cell.x) * 0x2c1b3c6du + uint(cell.y)) * 0x297a2d39u + uint(cell.z);
    k ^= k >> 15, k *= 0xd168aaadu, k ^= k >> 15, k += uint(level * 4 + cascade) * 0xaf723597u, k *= 0x4b9d7a5fu, k ^= k >> 14;
    return uvec2(h & uint(kWorldSlots - 1), max(k, 1u));
}
float worldLevel(vec3 p) { return log2(max(distance(p, uWorldEye) * uWorldGrow, 1.0)); }
float worldNext(float level) { return smoothstep(1.0 - kWorldOver, 1.0, fract(level)); }  // how much of the next size
float worldSize(int level) { return uWorldCell * float(1 << level); }
// A probe is for the surfaces of its cell that face one of six ways: where two walls meet, what one of them sends into
// the other is nothing that the other is lit by. How much of a surface goes with the way it
// faces along each axis, and one of the three by a number from 0 to 1.
vec3 worldFaces(vec3 n) { vec3 a = max(n * n - 0.15, 0.0); return a / (a.x + a.y + a.z); }
int worldFace(vec3 n, int axis) { return 64 * (2 * axis + (n[axis] > 0.0 ? 1 : 0)); }
int worldFacing(vec3 n, uint h) {
    vec3  a = worldFaces(n);
    float r = float(h >> 12u) / 1048576.0;
    return worldFace(n, r < a.x ? 0 : r < a.x + a.y || a.z == 0.0 ? 1 : 2);
}
ivec3 worldCell(vec3 p, vec3 n, float size) { return ivec3(floor(p / size + n * kWorldLift)); }
)";

const char* kRead = R"(
layout(std430, binding = 10) readonly buffer WorldTable { uvec2 worldSlots[]; };
uniform sampler2D uWorldAtlas;
// The same as the last frame's rays read it, for what a ray would have told then (uWorldThenOn 1): worldWas, by worldLight.
uniform sampler2D uWorldThen;
uniform int   uWorldThenOn;
uniform float uWorldThenScale;
vec4 worldWas = vec4(0.0);
float worldCounts;  // of the cell worldProbe found
float worldFresh;   // of what worldLight found, how much is of cells that rays start in now
int worldProbe(ivec3 cell, int level) {
    uvec2 k = worldKey(cell, level, 0);
    for (int i = 0; i < 24; ++i, k.x = (k.x + 1u) & uint(kWorldSlots - 1)) {
        uvec2 s = worldSlots[k.x];
        if (s.x == k.y) { worldCounts = (s.y & kWorldAside) != 0u ? 1e-4 : 1.0; return int(s.y & kWorldIndex) - 1; }
        if (s.x == 0u) return -1;
    }
    return -1;
}
void worldSum(vec3 p, vec3 n, vec2 node, vec2 other, int level, float share, inout vec4 sum, inout vec4 along) {
    vec3  faces = worldFaces(n);
    vec3  q = p / worldSize(level) + n * kWorldLift - 0.5, base = floor(q), w = q - base;
    vec2  texel = 1.0 / vec2(textureSize(uWorldAtlas, 0));
    vec4  here = vec4(0.0), was = vec4(0.0), there = vec4(0.0);
    vec3  all = vec3(0.0);
    for (int j = 0; j < 8; ++j) {
        ivec3 o = ivec3(j & 1, (j >> 1) & 1, j >> 2);
        vec3  part = mix(1.0 - w, w, vec3(o));
        float k = part.x * part.y * part.z * share;
        if (k < 1e-4) continue;
        for (int a = 0; a < 3; ++a) {
            if (faces[a] < 0.01) continue;
            int i = worldProbe(ivec3(base) + o, level + worldFace(n, a));
            if (i < 0) continue;
            vec2 corner = vec2(i % kWorldAcross, i / kWorldAcross) * float(kWorldSide);
            vec4 v = k * faces[a] * textureLod(uWorldAtlas, (corner + node) * texel, 0.0);
            here += v * worldCounts, all.x += v.a;
            if (uWorldThenOn == 1) v = k * faces[a] * textureLod(uWorldThen, (corner + node) * texel, 0.0), was += v * worldCounts, all.y += v.a;
            if (other.x >= 0.0) v = k * faces[a] * textureLod(uWorldAtlas, (corner + other) * texel, 0.0), there += v * worldCounts, all.z += v.a;
        }
    }
    // (One that no ray starts in now, behind who stands before it, has the light of when it was last seen: beside others it
    // counts for next to nothing; where there are no others, it is what is known.)
    worldFresh += here.a;
    sum += here * (all.x / max(here.a, 1e-12)), worldWas += was * (all.y / max(was.a, 1e-12)), along += there * (all.z / max(there.a, 1e-12));
}
vec2 worldNode(vec3 n) { return worldSquare(n) * float(kWorldSide - 1) + 0.5; }
vec4 worldKnown(vec4 v) { return v.a > 1e-4 ? vec4(max(v.rgb, 0.0) / v.a * uWorldScale, min(v.a, 1.0)) : vec4(0.0); }
vec4 worldLight(vec3 p, vec3 n, int more) {
    float level = worldLevel(p), next = more > 0 ? 0.0 : worldNext(level);
    vec4  v = vec4(0.0), none = vec4(0.0);
    vec2  node = worldNode(n);
    worldWas = vec4(0.0), worldFresh = 0.0;
    if (next < 1.0) worldSum(p, n, node, vec2(-1.0), int(level) + more, 1.0 - next, v, none);
    if (next > 0.0) worldSum(p, n, node, vec2(-1.0), int(level) + 1 + more, next, v, none);
    worldWas = worldWas.a > 1e-4 ? vec4(max(worldWas.rgb, 0.0) / worldWas.a * uWorldThenScale, min(worldWas.a, 1.0)) : vec4(0.0);
    return worldKnown(v);
}
void worldLights(vec3 p, vec3 n, vec3 way, out vec4 light, out vec4 along) {
    float level = worldLevel(p), next = worldNext(level);
    vec2  node = worldNode(n), other = worldNode(way);
    light = along = vec4(0.0);
    if (next < 1.0) worldSum(p, n, node, other, int(level), 1.0 - next, light, along);
    if (next > 0.0) worldSum(p, n, node, other, int(level) + 1, next, light, along);
    light = worldKnown(light), along = worldKnown(along);
}
)";

// Rays: each 32 x 32 of them a (0, 2) sequence in the order that keeps neighbours together, so that any 2 x 2, 4 x 4 or
// 8 x 8 side by side cover the half sphere evenly; shifted as a whole from frame to frame.
const char* kWay = R"(
uint worldSpread(uint x) { x &= 0xffffu, x = (x | (x << 8)) & 0x00ff00ffu, x = (x | (x << 4)) & 0x0f0f0f0fu, x = (x | (x << 2)) & 0x33333333u; return (x | (x << 1)) & 0x55555555u; }
uint worldOrder(uvec2 p) { return worldSpread(p.x) | worldSpread(p.y) << 1; }
uint worldHash(uint v) { v = v * 747796405u + 2891336453u; v = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u; return (v >> 22u) ^ v; }
int   worldCorner(int of) { return (uWorldTurn ^ (uWorldTurn >> 1) << 1) & (of - 1); }
ivec2 worldPixel(ivec2 ray) { return ray * uWorldApart + (uWorldApart > 1 ? ivec2(uWorldTurn & 1, ((uWorldTurn >> 1) ^ uWorldTurn) & 1) * (uWorldApart / 2) : ivec2(0)); }
bool  worldGoesOn(ivec2 ray) { return (ray & 1) == ivec2((uWorldTurn >> 2) & 1, ((uWorldTurn >> 3) ^ (uWorldTurn >> 2)) & 1); }
bool  worldWanders(ivec2 ray) { return ((worldHash(uint(ray.x) + 4099u * uint(ray.y)) + uint(uWorldTurn)) & 3u) == 0u; }
// Every other ray is one of the last frame's again, while the light changes.
bool  worldRepeats(ivec2 ray) { return uWorldRepeats == 1 && ((ray.x ^ ray.y ^ uWorldTurn) & 1) == 0; }
// Where a ray goes and how much it counts for (0: not at all), of what Way holds of it.
vec4  worldAimed(uvec2 way) { return vec4(worldSphere(unpackUnorm2x16(way.x)), uintBitsToFloat(way.y)); }
)";

// The book: how many probes each cascade has in use and to spare, the groups to run for them, and the two lists.
const char* kBuffers = R"(
layout(std430, binding = 0) buffer Table { uvec2 slots[]; };
layout(std430, binding = 1) buffer Cells { ivec4 cells[]; };
layout(std430, binding = 8) buffer Starts { vec4 starts[]; };  // of a new cell: the place it is made for; the way the surface there faces
// links: for each of the eight of the next cascade round it which of the cell's probes it sees + 1 (0: none yet, 7: none
// of them), 3 bits each; then which one of its own cell's it belongs to, 2 bits.
// rays, again: how many of this frame's rays count in it, and of those that repeat, in 256ths. told: how many rays its light
// stands for, and how many were counted over a longer time (kJoin), in 64s, by the frame's number (even or odd).
struct Probe { ivec4 cell; uint key, seen, age, parent; vec3 at; uint links; vec3 faces; uint again; uint told[2]; uint rays, asked; };  // faces: the way of the surface it was made for
layout(std430, binding = 2) buffer Probes { Probe probes[]; };
layout(std430, binding = 3) buffer Book { uvec4 run[8]; int used[4]; int spare[4]; int before[4]; int none[4]; int lists[]; };
uniform uint uFrame;
uint rayHash(ivec2 ray) { return worldHash(uint(ray.x) + 8192u * uint(ray.y) + 40503u * (uFrame - (worldRepeats(ray) ? 1u : 0u))); }
int cascadeOf(int i) { return i < kFirst[1] ? 0 : i < kFirst[2] ? 1 : i < kFirst[3] ? 2 : 3; }
)";

const char* kTouch = R"(
bool touchAsks = true;  // (false: for one that no ray has started in lately, and what is touched for it has not either)
int touch(ivec3 cell, int level, int c, vec3 at, vec3 n) {  // the cell's slot, now in the list of those in use
    uvec2 k = worldKey(cell, level, c);
    for (int i = 0; i < 24; ++i, k.x = (k.x + 1u) & uint(kWorldSlots - 1)) {
        uint had = slots[k.x].x;
        if (had == 0u) {
            had = atomicCompSwap(slots[k.x].x, 0u, k.y);
            if (had == 0u) cells[k.x] = ivec4(cell, level), starts[k.x] = vec4(at, uintBitsToFloat(packSnorm2x16(worldSquare(n) * 2.0 - 1.0) & 0xfeffffffu)), had = k.y;
        }
        if (had != k.y) continue;
        uint known = slots[k.x].y & kWorldIndex;
        if (known != 0u && touchAsks) probes[known - 1u].asked = uFrame;
        if (touchAsks && (slots[k.x].y & kWorldAside) != 0u) atomicAnd(slots[k.x].y, ~kWorldAside);
        if ((slots[k.x].y & kWorldTouched) == 0u && (atomicOr(slots[k.x].y, kWorldTouched) & kWorldTouched) == 0u) {
            int n = atomicAdd(used[c], 1);
            if (n < kPool[c]) lists[kFirst[c] + n] = int(k.x);
        }
        return int(k.x);
    }
    return -1;
}
)";

const char* kClear = R"(
layout(local_size_x = 256) in;
void main() {
    uint i = gl_GlobalInvocationID.x;
    slots[i] = uvec2(0u);
    if (i < 4u) before[i] = spare[i], used[i] = 0, spare[i] = 0;
}
)";

// Those seen lately keep their place; the rest are free. When a cascade runs short, only those of the last frames stay.
const char* kTurns = R"(
// Of the rays that repeat, all those of a last cascade's probe together, in each of 16 directions: the light now, and then
// (kChange: by how much it has changed); and after those of all probes, what a frame's rays bring there.
layout(std430, binding = 11) buffer Turns { uint turns[]; };
int turnAt(int probe, int way) { return 6 * (16 * (probe - kFirst[3]) + way); }
int bringsAt(int probe, int way) { return 96 * kPool[3] + 3 * (16 * (probe - kFirst[3]) + way); }
// The same of each third cascade's probe, a quarter as wide: now, then, what a frame brings, how many rays. It counts as
// far as it has rays (uFiner: how many make half), the wider one for the rest.
uniform float uFiner;
int finerAt(int probe, int way) { return 144 * kPool[3] + 10 * (16 * (probe - kFirst[2]) + way); }
int doubtAt(int probe) { return 144 * kPool[3] + 160 * kPool[2] + probe - kFirst[3]; }
// Of all rays that start in a last cascade's probe, by direction and by the cascade they end in: the light now and in the
// frame before, the squares of both and their product, how many. From that (kChange) how the light went on, now = a + b
// times then, and how much rays differ; and kept from frame to frame, how much they did (noiseAt).
int tellsAt(int probe, int c, int way) { return 144 * kPool[3] + 160 * kPool[2] + kPool[3] + 10 * (64 * (probe - kFirst[3]) + 16 * c + way); }
int noiseAt(int probe, int c, int way) { return 144 * kPool[3] + 160 * kPool[2] + 641 * kPool[3] + 64 * (probe - kFirst[3]) + 16 * c + way; }
float bright(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
)";

const char* kKeep = R"(
layout(local_size_x = 64) in;
uniform int uLife, uReset, uAside;
void main() {
    int i = int(gl_GlobalInvocationID.x);
    if (i >= kProbes) return;
    int  c = cascadeOf(i), life = before[c] < kPool[c] / 8 ? min(uLife, 2) : uLife;
    bool stays = uReset == 0 && probes[i].key != 0u && int(uFrame - probes[i].asked) <= life;
    if (stays) {
        uvec2 k = worldKey(probes[i].cell.xyz, probes[i].cell.w, c);
        stays = false;
        for (int j = 0; j < 24 && !stays; ++j, k.x = (k.x + 1u) & uint(kWorldSlots - 1))
            if (atomicCompSwap(slots[k.x].x, 0u, k.y) == 0u) {
                slots[k.x].y = uint(i + 1) | (int(uFrame - probes[i].asked) > uAside ? kWorldAside : 0u), stays = true;
                // (While the light changes all of them go with it. One that no ray came to in a frame would else keep the
                // light it had, and with small cells that is one in eight.)
                if (uWorldRepeats > 0) {
                    int n = atomicAdd(used[c], 1);
                    if (n < kPool[c]) lists[kFirst[c] + n] = int(k.x);
                    slots[k.x].y |= kWorldTouched;
                }
            }
    }
    if (c == 3 && uWorldRepeats > 0) for (int k = 0; k < 96; ++k) turns[turnAt(i, 0) + k] = 0u;
    if (c == 3 && uWorldRepeats > 0) for (int k = 0; k < 640; ++k) turns[tellsAt(i, 0, 0) + k] = 0u;
    if (c == 2 && uWorldRepeats > 0) for (int k = 0; k < 160; ++k) if (k % 10 < 6 || k % 10 == 9) turns[finerAt(i, 0) + k] = 0u;
    if (!stays) probes[i].key = 0u, lists[kProbes + kFirst[c] + atomicAdd(spare[c], 1)] = i;
}
)";

const char* kPlace = R"(
layout(local_size_x = 8, local_size_y = 8) in;
uniform sampler2D uOrigins, uFacing;
uniform int uSet;
void main() {
    ivec2 at = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(at, textureSize(uOrigins, 0)))) return;
    vec4 p = texelFetch(uOrigins, at, 0);
    if (p.w == 0.0) return;
    vec3  n = texelFetch(uFacing, at, 0).xyz;
    float level = worldLevel(p.xyz);
    int   l = int(level) + (uSet == 1 ? uWorldSecond : 0), f = worldFacing(n, rayHash(at));
    touch(worldCell(p.xyz, n, worldSize(l)), l + f, 0, p.xyz + n * worldSize(l) * 0.15, n);
    if (uSet == 0 && worldNext(level) > 0.0) touch(worldCell(p.xyz, n, worldSize(l + 1)), l + 1 + f, 0, p.xyz + n * worldSize(l) * 0.15, n);
}
)";

// Each cell in use gets a probe's number, if it has none, and the cell twice its size round it comes into use.
const char* kNumber = R"(
layout(local_size_x = 64) in;
uniform float uKept;
void main() {
    int n = int(gl_GlobalInvocationID.x);
    if (n >= min(used[kC], kPool[kC])) return;
    int  s = lists[kFirst[kC] + n], i = int(slots[s].y & kWorldIndex) - 1;
    if (i < 0) {
        int at = atomicAdd(spare[kC], -1) - 1;
        if (at < 0) { lists[kFirst[kC] + n] = -1; return; }
        i = lists[kProbes + kFirst[kC] + at];
        slots[s].y = kWorldTouched | uint(i + 1);
        probes[i].cell = cells[s], probes[i].at = starts[s].xyz, probes[i].faces = worldSphere(unpackSnorm2x16(floatBitsToUint(starts[s].w)) * 0.5 + 0.5), probes[i].links = 0u, probes[i].key = slots[s].x, probes[i].age = 0u, probes[i].asked = uFrame;
    } else {
        uint away = uFrame - probes[i].seen;  // (out of sight its light grew old)
        probes[i].age = away > 1u ? max(min(probes[i].age, uint(uKept)) / (1u + away / 8u), 1u) : min(probes[i].age + 1u, 1000u);
    }
    probes[i].told[(uFrame + 1u) & 1u] = probes[i].told[probes[i].seen & 1u], probes[i].told[uFrame & 1u] = 0u, probes[i].again = probes[i].rays = 0u;
    probes[i].seen = uFrame;
    lists[kFirst[kC] + n] = i;
    probes[i].parent = 0xffffffffu;
    if (kC == 3) return;
    // Its place among the probes of the cell round it: the first whose place it sees. (Those made this frame are not
    // known yet: it looks again.)
    ivec3 up = probes[i].cell.xyz >> 1;
    int   level = probes[i].cell.w & ~48, side = int(probes[i].links >> 24) & 3;
    uint  age = probes[i].age;
    if (age < 4u || ((uFrame + uint(i)) & 3u) == 0u)
        for (; side < 3; ++side) {
            int u = known(up, level + 16 * side, min(kC + 1, 3));
            if (u < 0 || !worldBlocked(probes[i].at, probes[u].at)) break;
        }
    probes[i].links = (probes[i].links & 0xffffffu) | uint(side) << 24;
    touchAsks = (slots[s].y & kWorldAside) == 0u;
    probes[i].parent = uint(touch(up, level + 16 * side, min(kC + 1, 3), probes[i].at, probes[i].faces));
}
)";

const char* kKnown = R"(
int known(ivec3 cell, int level, int c) {
    uvec2 k = worldKey(cell, level, c);
    for (int i = 0; i < 24; ++i, k.x = (k.x + 1u) & uint(kWorldSlots - 1)) {
        if (slots[k.x].x == k.y) return int(slots[k.x].y & kWorldIndex) - 1;
        if (slots[k.x].x == 0u) return -1;
    }
    return -1;
}
)";

const char* kLink = R"(
layout(local_size_x = 64) in;
void main() {
    int n = int(gl_GlobalInvocationID.x);
    if (n >= min(used[kC], kPool[kC])) return;
    int i = lists[kFirst[kC] + n];
    if (i < 0) return;
    ivec3 cell = probes[i].cell.xyz, own = cell >> 1, from = (cell - 1) >> 1;
    int   level = probes[i].cell.w & ~48, side = int(probes[i].links >> 24) & 3;
    uint  links = probes[i].links;
    vec3  at = probes[i].at;
    for (int j = 0; j < 8; ++j) {
        uint had = (links >> (3 * j)) & 7u, now = 0u;
        bool turn = int((uFrame + uint(i)) & 7u) == j || probes[i].age == 0u;
        if (had != 0u && !turn) continue;
        ivec3 to = from + ivec3(j & 1, (j >> 1) & 1, j >> 2);
        if (to == own) now = uint(side + 1);
        else for (int v = 0; v < (turn ? 4 : 1); ++v) {
            int u = known(to, level + 16 * v, kC + 1);
            if (u < 0) continue;
            now = 7u;
            if (!worldBlocked(at, probes[u].at)) { now = uint(v + 1); break; }
        }
        links = (links & ~(7u << (3 * j))) | now << (3 * j);
    }
    probes[i].links = links;
}
)";

const char* kSize = R"(
layout(local_size_x = 1) in;
void main() {
    for (int c = 0; c < 4; ++c) {
        uint n = uint(min(used[c], kPool[c]));
        run[c] = uvec4((n + 63u) / 64u, 1u, 1u, 0u);
        run[4 + c] = uvec4(c == 0 ? n : n << (2 * c - 2), 1u, 1u, 0u);
    }
}
)";

// The light there is past the second cascade, as the third has it with the last joined to it: for each of its probes the
// 256 directions, then their sums by fours (64, 16), two halves a word. A direction has a part of its neighbours' as
// well: seen from a ray's own start and not from the probe what it holds lies a little aside.
const char* kGuideGlsl = R"(
layout(std430, binding = 9) buffer Guides { uint guides[]; };
const int kGuideWords = 168;
int guideAt(int of) { return of == 256 ? 0 : of == 64 ? 256 : 320; }  // where the sums over `of` parts of the sphere are
)";

const char* kGuide = R"(
layout(local_size_x = 64) in;
layout(std430, binding = 6) buffer Joined { uvec2 joined[]; };
shared float sLeaf[64], sFours[16];
uint evens(uint x) { x &= 0x55555555u, x = (x | (x >> 1)) & 0x33333333u, x = (x | (x >> 2)) & 0x0f0f0f0fu; return (x | (x >> 4)) & 0x00ff00ffu; }
float lightOf(int i, ivec2 c, vec3 faces) {
    c = clamp(c, ivec2(0), ivec2(15));
    uvec2 v = joined[kJoinFirst[2] + (i - kFirst[2]) * 256 + int(worldOrder(uvec2(c)))];
    vec2  z = unpackHalf2x16(v.y);
    return z.y > 0.0 ? max(dot(vec3(unpackHalf2x16(v.x), z.x), vec3(0.2126, 0.7152, 0.0722)), 0.0) * max(dot(faces, worldSphere((vec2(c) + 0.5) / 16.0)), 0.02) : 0.0;
}
void main() {
    int n = int(gl_WorkGroupID.x), i = lists[kFirst[2] + n / 4], part = n % 4, me = int(gl_LocalInvocationIndex), base = kGuideWords * (i - kFirst[2]);
    float sum = 0.0;
    if (i >= 0) {
        uint  way = uint(part * 64 + me);
        ivec2 c = ivec2(evens(way), evens(way >> 1));
        for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) sum += lightOf(i, c + ivec2(x, y), probes[i].faces) * (x == 0 && y == 0 ? 0.36 : 0.08);
    }
    sLeaf[me] = sum;
    barrier();
    if (me < 16) sFours[me] = sLeaf[4 * me] + sLeaf[4 * me + 1] + sLeaf[4 * me + 2] + sLeaf[4 * me + 3];
    barrier();
    if (i < 0) return;
    if (me < 32) guides[base + part * 32 + me] = packHalf2x16(vec2(sLeaf[2 * me], sLeaf[2 * me + 1]));
    if (me < 8) guides[base + (256 + part * 16) / 2 + me] = packHalf2x16(vec2(sFours[2 * me], sFours[2 * me + 1]));
    if (me < 2) guides[base + (320 + part * 4) / 2 + me] = packHalf2x16(vec2(sFours[8 * me] + sFours[8 * me + 1] + sFours[8 * me + 2] + sFours[8 * me + 3], sFours[8 * me + 4] + sFours[8 * me + 5] + sFours[8 * me + 6] + sFours[8 * me + 7]));
}
)";

// Where each ray goes: by the cosine; or where the grid has light from afar; or to one of the boxes that glow, picked by
// what it would give with nothing between. Each counts for as much as the first way alone would have sent there over
// what the three of them do. So what is small and bright (a lit window, sun through a crack, a lamp) is met by many rays
// that count for little, not by one in a thousand; and a glow that moves is looked for where it is, not where it was.
const char* kAim = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rg32ui, binding = 0) uniform writeonly uimage2D uWayOut;
uniform sampler2D uOrigins, uFacing, uThen;
uniform int  uSet, uGuided, uGlowCount;
uniform vec4 uGlows[4 * 16];  // (kMaxGlows) three rows of the world to its frame, where it goes from -1 to 1; then how bright
float guideOf(int base, int of, int k) { vec2 v = unpackHalf2x16(guides[base + (guideAt(of) + k) / 2]); return (k & 1) == 0 ? v.x : v.y; }
// Down the sums, a quarter at a time: to where x falls (find), x then the place in that part; or to the part `to`.
// Its share of the whole, over that of an even spread. Below 0: all of it is dark. whole: the light, over pi.
float descend(int base, bool find, inout vec2 x, inout int to, out float whole) {
    float top[16];
    for (int k = 0; k < 16; ++k) top[k] = guideOf(base, 16, k);
    int   at = 0;
    float share = 1.0;
    whole = 0.0;
    for (int of = 4; of <= 256; of *= 4) {
        float v[4];
        for (int k = 0; k < 4; ++k) v[k] = of == 4 ? top[4 * k] + top[4 * k + 1] + top[4 * k + 2] + top[4 * k + 3] : of == 16 ? top[4 * at + k] : guideOf(base, of, 4 * at + k);
        float all = v[0] + v[1] + v[2] + v[3], left = v[0] + v[2];
        if (of == 4) whole = all / 64.0;
        if (all <= 0.0) return of == 4 ? -1.0 : 0.0;
        int k = 0;
        if (find) {
            float a = left / all;
            if (x.x < a) x.x /= a; else x.x = (x.x - a) / max(1.0 - a, 1e-6), k = 1;
            float low = v[k] / max(v[k] + v[k + 2], 1e-20);
            if (x.y < low) x.y /= low; else x.y = (x.y - low) / max(1.0 - low, 1e-6), k += 2;
            x = clamp(x, vec2(0.0), vec2(0.999999));
        } else {
            k = (to >> (of == 4 ? 6 : of == 16 ? 4 : of == 64 ? 2 : 0)) & 3;
        }
        share *= 4.0 * v[k] / all, at = 4 * at + k;
    }
    to = at;
    return share;
}
uint evens(uint x) { x &= 0x55555555u, x = (x | (x >> 1)) & 0x33333333u, x = (x | (x >> 2)) & 0x0f0f0f0fu; return (x | (x >> 4)) & 0x00ff00ffu; }

// The boxes that glow, from o facing n: how much each would give (over pi), and of it each of its three faces that look here.
float gGives[16], gAll;
vec3  gFaces[16];
vec3  halfOf(int j) { return 1.0 / sqrt(vec3(dot(uGlows[4 * j].xyz, uGlows[4 * j].xyz), dot(uGlows[4 * j + 1].xyz, uGlows[4 * j + 1].xyz), dot(uGlows[4 * j + 2].xyz, uGlows[4 * j + 2].xyz))); }
vec3  inBox(int j, vec4 v) { return vec3(dot(uGlows[4 * j], v), dot(uGlows[4 * j + 1], v), dot(uGlows[4 * j + 2], v)); }
vec3  outOf(int j, vec3 h, vec3 v) { return uGlows[4 * j].xyz * (h.x * h.x * v.x) + uGlows[4 * j + 1].xyz * (h.y * h.y * v.y) + uGlows[4 * j + 2].xyz * (h.z * h.z * v.z); }
void glowsFrom(vec3 o, vec3 n) {
    gAll = 0.0;
    for (int j = 0; j < uGlowCount; ++j) {
        vec3  h = halfOf(j), at = inBox(j, vec4(o, 1.0)), off = max(abs(at) - 1.0, 0.0) * h, to = outOf(j, h, -at);
        float r2 = max(dot(to, to) - 0.5 * dot(h, h), dot(off, off));
        float top = dot(n, to) + dot(abs(vec3(dot(n, uGlows[4 * j].xyz), dot(n, uGlows[4 * j + 1].xyz), dot(n, uGlows[4 * j + 2].xyz))), h * h);
        gFaces[j] = 4.0 * vec3(h.y * h.z, h.z * h.x, h.x * h.y) * off;
        float sees = gFaces[j].x + gFaces[j].y + gFaces[j].z;
        gGives[j] = top <= 0.0 || sees <= 0.0 ? 0.0 : uGlows[4 * j + 3].x * min(sees / (r2 * sqrt(r2)), 6.0) * clamp(top / sqrt(max(dot(to, to), 1e-6)), 0.05, 1.0) / 3.14159265;
        gAll += gGives[j];
    }
}
// How likely picking a glow, a face of it and a place on that is to go the way d, over an even spread.
float glowOdds(vec3 o, vec3 d) {
    float odds = 0.0;
    for (int j = 0; j < uGlowCount; ++j) {
        if (gGives[j] <= 0.0) continue;
        vec3 h = halfOf(j), lo = inBox(j, vec4(o, 1.0)), ld = inBox(j, vec4(d, 0.0));
        ld = mix(ld, vec3(1e-7), lessThan(abs(ld), vec3(1e-7)));
        vec3  a = (vec3(-1.0) - lo) / ld, b = (vec3(1.0) - lo) / ld, near = min(a, b), far = max(a, b);
        float t = max(near.x, max(near.y, near.z));
        if (t <= 0.0 || t >= min(far.x, min(far.y, far.z))) continue;
        int  k = near.x == t ? 0 : near.y == t ? 1 : 2;
        vec3 area = 4.0 * vec3(h.y * h.z, h.z * h.x, h.x * h.y);
        odds += gGives[j] / gAll * gFaces[j][k] / (gFaces[j].x + gFaces[j].y + gFaces[j].z) / area[k] * t * t / max(abs(ld[k]) * h[k], 1e-4);
    }
    return odds * 12.5663706;
}
vec3 toGlow(vec3 o, float z, vec2 x) {
    int j = 0;
    z *= gAll;
    for (; j < uGlowCount - 1 && z >= gGives[j]; ++j) z -= gGives[j];
    while (j > 0 && gGives[j] <= 0.0) --j;
    vec3  h = halfOf(j), at = inBox(j, vec4(o, 1.0)), f = gFaces[j];
    float s = clamp(z / max(gGives[j], 1e-20), 0.0, 0.999999) * (f.x + f.y + f.z);
    int   k = s < f.x ? 0 : s < f.x + f.y ? 1 : 2;
    vec3  q = k == 0 ? vec3(0.0, 2.0 * x - 1.0) : k == 1 ? vec3(2.0 * x.x - 1.0, 0.0, 2.0 * x.y - 1.0) : vec3(2.0 * x - 1.0, 0.0);
    q[k] = at[k] < 0.0 ? -1.0 : 1.0;
    return normalize(outOf(j, h, q - at));
}
uniform int uTry;
uniform float uLearned;  // of the rays not sent to what glows, the share that goes where the light was found
float unit(uint h) { return float(h >> 8u) / 16777216.0; }
void main() {
    ivec2 ray = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(ray, textureSize(uOrigins, 0)))) return;
    vec4 p = texelFetch(uOrigins, ray, 0);
    if (p.w == 0.0 || (worldRepeats(ray) && texelFetch(uThen, ray, 0).w > 0.0)) return;  // (one that repeats goes as it went)
    vec3 n = texelFetch(uFacing, ray, 0).xyz;
    // (Where every other ray repeats, those that do not are numbered by themselves: as they lie among all of them they
    // have one half of the sequence, frame after frame.)
    uvec2 seat = uvec2(uWorldRepeats == 1 ? ray.x >> 1 : ray.x, ray.y);
    uint  i = worldOrder(seat & 31u), a = bitfieldReverse(i), b = 0u, h = worldHash((seat.x >> 5) + 211u * (seat.y >> 5) + 77777u * uint(uSet));
    for (uint g = 1u << 31; i != 0u; i >>= 1, g ^= g >> 1) if ((i & 1u) != 0u) b ^= g;
    int   turn = (uWorldTurn - (worldRepeats(ray) ? 1 : 0)) & 1023;
    vec2  x = vec2(uvec2(a ^ h, b ^ worldHash(h)) >> 8u) / 16777216.0;
    // (The first set moves on by even steps from frame to frame. Where a ray of the second starts is by the way one of
    // the first, or one of its own, went the frame before: by steps of any kind it would leave a place by a way that goes
    // with the one it came by, and what is out of sight would only be looked from a few ways. So those are drawn anew.)
    uint  drawn = worldHash(uint(uWorldTurn - (worldRepeats(ray) ? 1 : 0)) * 3u + 31337u), drawn1 = worldHash(drawn + 1u), drawn2 = worldHash(drawn1 + 1u);
    bool  steps = uSet == 0 || uTry == 2;
    x = fract(x + (steps ? float(turn) * (uSet == 0 ? vec2(0.7548776662, 0.5698402910) : vec2(0.4142135624, 0.7320508076)) : vec2(unit(drawn), unit(drawn1))));
    vec3  u = normalize(cross(abs(n.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0), n)), v = cross(n, u);
    vec2  q = 2.0 * x - 1.0;  // the square to the disc (Shirley and Chiu)
    float r = 0.0, t = 0.0;
    if (abs(q.x) > abs(q.y)) r = q.x, t = 0.78539816 * q.y / q.x;
    else if (q.y != 0.0) r = q.y, t = 1.57079633 - 0.78539816 * q.x / q.y;
    vec3  d = normalize((u * cos(t) + v * sin(t)) * r + n * sqrt(max(1.0 - r * r, 1e-4)));
    int   guide = -1;
    if (uGuided == 1) {
        int l = int(worldLevel(p.xyz)) + (uSet == 1 ? uWorldSecond : 0), k = known(worldCell(p.xyz, n, worldSize(l)), l + worldFacing(n, rayHash(ray)), 0);
        for (int c = 0; c < 2 && k >= 0; ++c) k = probes[k].parent == 0xffffffffu ? -1 : int(slots[probes[k].parent].y & kWorldIndex) - 1;
        if (k >= kFirst[2]) guide = kGuideWords * (k - kFirst[2]);
    }
    // Which of the three: evenly among any 4 x 4 rays side by side.
    uint  four = uTry == 1 ? bitfieldReverse(worldOrder(seat & 3u)) >> 28u : worldOrder(seat & 3u);  // (not the bits of x: a net in the three)
    float z = fract((float(four) + unit(worldHash(seat.x + 8191u * seat.y))) / 16.0 + unit(worldHash((seat.x >> 2) + 4099u * (seat.y >> 2) + 99u)) + (steps ? float(turn) * (uSet == 0 ? 0.6180339887 : 0.2360679775) : unit(drawn2)));
    vec2  none = vec2(0.0);
    float afar = 0.0, share;
    int   any = 0;
    if (guide >= 0 && descend(guide, false, none, any, afar) < 0.0) guide = -1;
    glowsFrom(p.xyz, n);
    float ofGlow = gAll > 0.0 && uTry != 3 ? 0.45 * gAll / (gAll + 0.5 * afar) : 0.0, ofGuide = guide >= 0 ? uLearned * (1.0 - ofGlow) : 0.0;
    if (z < ofGlow) d = toGlow(p.xyz, z / ofGlow, x);
    else if (z < ofGlow + ofGuide) {
        int to = 0;
        vec2 y = x;
        if (descend(guide, true, y, to, afar) > 0.0) d = worldSphere((vec2(evens(uint(to)), evens(uint(to) >> 1)) + y) / 16.0);
    }
    vec2  s = worldSquare(d);
    int   to = int(worldOrder(uvec2(min(ivec2(s * 16.0), 15))));
    float even = 4.0 * max(dot(n, d), 0.0), odds = (1.0 - ofGlow - ofGuide) * even;  // (over an even spread too: the cosine over pi is four times it)
    if (ofGuide > 0.0) odds += ofGuide * max(descend(guide, false, none, to, afar), 0.0);
    if (ofGlow > 0.0) odds += ofGlow * glowOdds(p.xyz, d);
    imageStore(uWayOut, ray, uvec4(packUnorm2x16(s), floatBitsToUint(even / max(odds, 1e-6)), 0u, 0u));
}
)";

// What a ray that repeats had the last frame.
const char* kHad = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uThenOut;
uniform sampler2D uLight;
void main() {
    ivec2 at = ivec2(gl_GlobalInvocationID.xy);
    if (all(lessThan(at, textureSize(uLight, 0)))) imageStore(uThenOut, at, worldRepeats(at) ? texelFetch(uLight, at, 0) : vec4(0.0));
}
)";

const char* kBinsGlsl = R"(
// This frame's rays, twelve words a direction: light in fixed point, then of each of the four parts that the next
// cascade has of it how many went on and how many ended (16 bits each). Then of those that are the last frame's again:
// by how much the light they bring has changed, and how many more of each part go on now.
layout(std430, binding = 4) buffer Bins { uint bins[]; };
const int kWords = 12;
const float kFixed = 16384.0, kOne = 256.0;

int directions(int c) { return 16 << (2 * c); }
)";

// Of what falls on a surface by one of side x side directions, by the cosine, the share of each of its four parts.
const char* kShares = R"(
vec4 worldShares(vec3 faces, int way, int side) {
    vec2 corner = vec2(0.0);
    vec4 share = vec4(1e-5);
    for (int k = 0; (1 << k) < side; ++k) corner += vec2((way >> (2 * k)) & 1, (way >> (2 * k + 1)) & 1) * float(1 << k);
    for (int k = 0; k < 4; ++k)
        for (int t = 0; t < 4; ++t) share[k] += max(dot(faces, worldSphere((corner + 0.5 * vec2(k & 1, k >> 1) + 0.125 + 0.25 * vec2(t & 1, t >> 1)) / float(side))), 0.0);
    return share / dot(share, vec4(1.0));
}
)";

const char* kDeposit = R"(
layout(local_size_x = 8, local_size_y = 8) in;
uniform sampler2D uOrigins, uFacing, uLight, uThen;
uniform usampler2D uWay;
uniform int uSet;
uniform float uFirst, uMaxRay, uScale;
uniform int uWhole;
uniform int uDrop, uWeigh, uSince;
int probeAt(ivec3 cell, int level) {
    uvec2 k = worldKey(cell, level, 0);
    for (int i = 0; i < 24; ++i, k.x = (k.x + 1u) & uint(kWorldSlots - 1)) {
        if (slots[k.x].x == k.y) return int(slots[k.x].y & kWorldIndex) - 1;
        if (slots[k.x].x == 0u) return -1;
    }
    return -1;
}
// light: times what the ray counts for; counts: that, in 256ths.
void count(vec3 p, vec3 n, int level, int facing, vec2 square, uvec3 light, float far, uint counts) {
    float size = worldSize(level);
    int   i = probeAt(worldCell(p, n, size), level + facing);
    for (int c = 0; c < 4 && i >= 0; ++c) {
        int  side = 4 << c;
        uint way = worldOrder(uvec2(min(ivec2(square * float(side)), side - 1)));
        int  a = kWords * (kBinFirst[c] + (i - kFirst[c]) * directions(c) + int(way));
        uvec2 part = min(uvec2(square * float(2 * side)), uvec2(2 * side - 1)) & 1u;
        uint  one  = counts << (16u * part.x);
        atomicAdd(probes[i].rays, uWhole == 1 ? uint(kOne) : counts);
        if (c == 3 || far <= uFirst * size * float(1 << (2 * c))) {
            if (light.x != 0u) atomicAdd(bins[a], light.x);
            if (light.y != 0u) atomicAdd(bins[a + 1], light.y);
            if (light.z != 0u) atomicAdd(bins[a + 2], light.z);
            atomicAdd(bins[a + 5 + int(part.y)], one);
            return;
        }
        atomicAdd(bins[a + 3 + int(part.y)], one);
        uint s = probes[i].parent;
        i = s == 0xffffffffu ? -1 : int(slots[s].y & kWorldIndex) - 1;
    }
}
float max3(uvec3 v) { return float(max(v.x, max(v.y, v.z))); }
// A ray of the last frame again: what it tells now, and what it told then.
void differs(vec3 p, vec3 n, int level, int facing, vec2 square, uvec3 now, float far, uvec3 then, float wasFar, uint counts) {
    float size = worldSize(level);
    int   i = probeAt(worldCell(p, n, size), level + facing);
    bool  over = false;  // (it ended before: only the last cascade's sums are still to come)
    int   endNow = -1, endThen = -1;
    for (int c = 0; c < 4 && i >= 0; ++c) {
        int  side = 4 << c;
        uint way = worldOrder(uvec2(min(ivec2(square * float(side)), side - 1)));
        int  a = kWords * (kBinFirst[c] + (i - kFirst[c]) * directions(c) + int(way));
        uvec2 part = min(uvec2(square * float(2 * side)), uvec2(2 * side - 1)) & 1u;
        float reach = uFirst * size * float(1 << (2 * c));
        bool  ends = c == 3 || far <= reach, ended = c == 3 || wasFar <= reach;
        ivec3 more = (ends ? ivec3(now) : ivec3(0)) - (ended ? ivec3(then) : ivec3(0));
        if (ends && endNow < 0) endNow = c;
        if (ended && endThen < 0) endThen = c;
        if (c == 3 && uWeigh == 1) {
            int   w = int(worldOrder(uvec2(min(ivec2(square * 4.0), 3)))), a = tellsAt(i, endNow, w), b = tellsAt(i, endThen, w);
            float grain = float(worldHash(now.x + 31u * then.y + 977u * uint(way)) & 1023u) / 1024.0;
            for (int k = 0; k < 3; ++k) { if (now[k] != 0u) atomicAdd(turns[a + k], now[k]); if (then[k] != 0u) atomicAdd(turns[b + 3 + k], then[k]); }
            bool  fresh = uSince == 0 || probes[i].age == 0u;  // (what it says there is of another time)
            float x = min(bright(vec3(now)) / kFixed / (fresh ? 1.0 : sqrt(max(uintBitsToFloat(turns[noiseAt(i, endNow, w)]), 1e-10))), 64.0);
            float y = min(bright(vec3(then)) / kFixed / (fresh ? 1.0 : sqrt(max(uintBitsToFloat(turns[noiseAt(i, endThen, w)]), 1e-10))), 64.0);
            atomicAdd(turns[a + 6], uint(x * x * 256.0 + grain)), atomicAdd(turns[b + 7], uint(y * y * 256.0 + grain));
            if (endNow == endThen) atomicAdd(turns[a + 8], uint(x * y * 256.0 + grain));
            atomicAdd(turns[tellsAt(i, max(endNow, endThen), w) + 9], counts);
        }
        if (ends != ended && !over) atomicAdd(bins[a + 10 + int(part.y)], uint((ends ? -int(counts) : int(counts)) * (part.x == 1u ? 65536 : 1)));
        if (!over) atomicAdd(probes[i].again, uWhole == 1 ? uint(kOne) : counts);
        if (!over) for (int k = 0; k < 3; ++k) if (more[k] != 0) atomicAdd(bins[a + 7 + k], uint(more[k]));
        if (c == 3 && ((uDrop & 8) == 0 || (max3(now) < 1.5 * max3(then) + 64.0 && max3(then) < 1.5 * max3(now) + 64.0))) {
            int  r = turnAt(i, int(worldOrder(uvec2(min(ivec2(square * 4.0), 3)))));
            uvec3 a16 = now >> 4u, b16 = then >> 4u;
            for (int k = 0; k < 3; ++k) atomicAdd(turns[r + k], a16[k]), atomicAdd(turns[r + 3 + k], b16[k]);
        }
        if (c == 2 && uFiner > 0.0) {
            int  r = finerAt(i, int(worldOrder(uvec2(min(ivec2(square * 4.0), 3)))));
            uvec3 a16 = now >> 4u, b16 = then >> 4u;
            for (int k = 0; k < 3; ++k) atomicAdd(turns[r + k], a16[k]), atomicAdd(turns[r + 3 + k], b16[k]);
            atomicAdd(turns[r + 9], counts);
        }
        over = over || ends || ended;
        uint s = probes[i].parent;
        i = s == 0xffffffffu ? -1 : int(slots[s].y & kWorldIndex) - 1;
    }
}
void main() {
    ivec2 at = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(at, textureSize(uOrigins, 0)))) return;
    vec4 p = texelFetch(uOrigins, at, 0), found = texelFetch(uLight, at, 0);
    if (uDrop == 16 && worldRepeats(at)) {
        vec4 w = texelFetch(uThen, at, 0);
        atomicAdd(none[0], w.w > 0.0 && found.w > 0.0 ? 1 : 0), atomicAdd(none[1], w.w > 0.0 && (found.w <= 0.0 || p.w == 0.0) ? 1 : 0), atomicAdd(none[2], w.w <= 0.0 && found.w > 0.0 ? 1 : 0);
        atomicAdd(none[3], w.w > 0.0 && found.w > 0.0 && max(w.r, max(w.g, w.b)) * uintBitsToFloat(texelFetch(uWay, at, 0).y) > uMaxRay ? 1 : 0);
    }
    if (p.w == 0.0 || found.w <= 0.0 || any(isnan(found))) return;
    uvec2 way = texelFetch(uWay, at, 0).xy;
    float weight = uintBitsToFloat(way.y);
    if (weight <= 0.0) return;
    vec3  n = texelFetch(uFacing, at, 0).xyz;
    found.rgb *= weight;
    float most = max(found.r, max(found.g, found.b)), level = worldLevel(p.xyz);
    if (most > uMaxRay) found.rgb *= uMaxRay / most;
    uint  h = rayHash(at);
    int   f = worldFacing(n, h);
    uvec3 light = uvec3(max(found.rgb, 0.0) * kFixed + vec3(h & 1023u, (h >> 10u) & 1023u, (h >> 20u) & 1023u) / 1024.0);
    vec2  square = unpackUnorm2x16(way.x);
    uint  counts = uint(weight * kOne + float(worldHash(h) & 1023u) / 1024.0);
    int   l = int(level) + (uSet == 1 ? uWorldSecond : 0);
    if (uDrop == 18) atomicAdd(none[2 * uSet], int(dot(found.rgb, vec3(1.0)) * 16.0 + float(h & 1023u) / 1024.0)), atomicAdd(none[2 * uSet + 1], int(counts));
    vec4 was = texelFetch(uThen, at, 0);
    // (One that repeats has been counted: once more, and what is kept would go by how many of the same rays it was made of.)
    if (uDrop == 4 && ((at.x ^ at.y ^ uWorldTurn) & 1) == 0) return;
    if (uDrop == 5 && (worldHash(uint(at.x) + 8191u * uint(at.y) + 131071u * uint(uWorldTurn)) & 1u) == 0u) return;
    if (uDrop == 1 && worldRepeats(at) && was.w <= 0.0) return;
    if (uDrop == 2 && uSet == 1 && worldRepeats(at)) return;
    if (uDrop == 3 && uSet == 0 && worldRepeats(at)) return;
    bool told = uWorldRepeats > 0 && was.w > 0.0 && !any(isnan(was));
    if (!worldRepeats(at) || !told) {
        count(p.xyz, n, l, f, square, light, found.w, counts);
        if (uSet == 0 && worldNext(level) > 0.0) count(p.xyz, n, l + 1, f, square, light, found.w, counts);
        if (uWorldRepeats != 2 || !told) return;
    }
    was.rgb *= (uWorldRepeats == 2 ? 1.0 : uScale) * weight, most = max(was.r, max(was.g, was.b));
    if (most > uMaxRay) was.rgb *= uMaxRay / most;
    if (uDrop == 17) atomicAdd(none[2 * uSet], int(dot(found.rgb, vec3(1.0)) * 16.0 + float(h & 1023u) / 1024.0)), atomicAdd(none[2 * uSet + 1], int(dot(was.rgb, vec3(1.0)) * 16.0 + float(h & 1023u) / 1024.0));
    uvec3 then = uvec3(max(was.rgb, 0.0) * kFixed + vec3(h & 1023u, (h >> 10u) & 1023u, (h >> 20u) & 1023u) / 1024.0);
    differs(p.xyz, n, l, f, square, light, found.w, then, was.w, counts);
    if (uSet == 0 && worldNext(level) > 0.0) differs(p.xyz, n, l + 1, f, square, light, found.w, then, was.w, counts);
}
)";

// One cascade: its rays of this frame with those kept, and past them the next cascade, in each of the four parts it has
// of a direction by how open that part is: what stands near hides some of them and not the others, and past a ball on
// the floor all that was open was towards the lit roof, where the direction as a whole had the dark wall too. How much
// each part counts for is known (the cosine): counted, it would be noise where all is open.
//
// What was kept is of the last frames' light. The rays that are the last frame's again tell by how much that has changed
// since, and it is moved on by it, without the noise of rays that differ: so it can be kept long and does not lag.
// What stands near a pixel is not what stands near its cell as a whole, nor near the cells round it that it reads: in a
// corner, under an edge, on a face as narrow as a cell. Each ray of a pixel tells by how much: what it met if that is
// where the first cascade ends, else what lies past there, less what the cell has for that part of the direction. Where
// nothing is near that is nothing, whatever light there is far off: so it takes few rays to know.
const char* kNear = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) uniform writeonly image2D uNearOut;
layout(std430, binding = 5) readonly buffer Kept { uint kept[]; };
layout(std430, binding = 6) readonly buffer Joined { uvec2 joined[]; };
uniform sampler2D uOrigins, uFacing, uLight, uThen;
uniform usampler2D uWay;
uniform float uFirst, uMaxRay;
uniform int uDeep;
float unit(uint h) { return float(h >> 8u) / 16777216.0; }
void main() {
    ivec2 at = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(at, textureSize(uOrigins, 0)))) return;
    imageStore(uNearOut, at, vec4(0.0));
    vec4  p = texelFetch(uOrigins, at, 0), found = texelFetch(uLight, at, 0);
    uvec2 aim = texelFetch(uWay, at, 0).xy;
    float weight = uintBitsToFloat(aim.y);
    if (p.w == 0.0 || found.w <= 0.0 || any(isnan(found)) || weight <= 0.0 || (worldRepeats(at) && texelFetch(uThen, at, 0).w > 0.0)) return;
    found.rgb *= min(uMaxRay / max(weight * max(found.r, max(found.g, found.b)), 1e-6), 1.0);
    vec3  n = texelFetch(uFacing, at, 0).xyz;
    // One of the cells the pixel reads, as often as it counts there.
    uint  h = worldHash(rayHash(at) + 7919u), h1 = worldHash(h), h2 = worldHash(h1), h3 = worldHash(h2);
    float level = worldLevel(p.xyz), size;
    int   l = int(level) + (unit(h) < worldNext(level) ? 1 : 0), f = worldFacing(n, h1);
    size = worldSize(l);
    int   i = known(ivec3(floor(p.xyz / size + n * kWorldLift - 0.5 + vec3(unit(h1 * 31u), unit(h2), unit(h3)))), l + f, 0);
    if (i < 0) i = known(worldCell(p.xyz, n, size), l + f, 0);
    if (i < 0) return;
    vec2 square = unpackUnorm2x16(aim.x);
    vec3 more = vec3(0.0);
    for (int c = 0; c <= uDeep; ++c) {
        int  side = 4 << c, ways = side * side;
        int  way = int(worldOrder(uvec2(min(ivec2(square * float(side)), side - 1)))), b = kBinFirst[c] + (i - kFirst[c]) * ways + way;
        vec2 rg = unpackHalf2x16(kept[4 * b]), z = unpackHalf2x16(kept[4 * b + 1]);
        vec3 ends = max(vec3(rg, z.x), 0.0);
        if (z.y <= 0.0) return;
        if (c == 3) { more += found.rgb - ends; break; }
        uint s = probes[i].parent;
        int  up = s == 0xffffffffu ? -1 : int(slots[s].y & kWorldIndex) - 1, fine = int(worldOrder(uvec2(min(ivec2(square * float(2 * side)), 2 * side - 1))));
        if (up < 0) return;
        vec4  open = clamp(vec4(unpackHalf2x16(kept[4 * b + 2]), unpackHalf2x16(kept[4 * b + 3])), 0.0, 1.0);
        // (Against the light the cell has for that direction, put together as kJoin does, and not what its closed part would have by itself: that
        // was a division by how much is closed for one way the surface faces, and where two walls meet a cell has rays
        // of both. Of the four parts past there the ray is in one: less how that one differs from their mean, as far as
        // the direction is open. That is nothing on the mean, and all there is where nothing is near.)
        vec4 part = worldShares(probes[i].faces, way, side), all = vec4(0.0), past_ = part * open;
        vec3 mine = vec3(0.0), own = ends;
        int  first = kJoinFirst[c + 1] + (up - kFirst[c + 1]) * 4 * ways + 4 * way;
        for (int k = 0; k < 4; ++k) {
            uvec2 v = joined[first + k];
            vec2  l = unpackHalf2x16(v.y);
            vec3  light = max(vec3(unpackHalf2x16(v.x), l.x), 0.0);
            if (l.y > 0.0) all += part[k] * vec4(light, 1.0);
            own += past_[k] * light;
            if (k == (fine & 3)) { if (l.y <= 0.0) return; mine = light; }
        }
        bool stops = found.w <= uFirst * size * float(1 << (2 * c));
        more += (stops ? found.rgb : mine) - own - dot(past_, vec4(1.0)) * (mine - all.rgb / max(all.a, 1e-4));
        if (stops) break;
        i = up;
    }
    imageStore(uNearOut, at, worldHalf(vec4(more, weight)));
}
)";

const char* kChange = R"(
layout(local_size_x = 64) in;
uniform int uSince;  // frames, that rays have repeated for
uniform float uDoubt, uScale;
uniform int uWeigh;
// How the light of the rays that end in cascade c, in one direction, went on: the line now = a + b * then that lies nearest
// to all of them. And how much rays differ, as the frames before told it: what is made of it says how far this frame's
// rays are to be believed, and may not know which of them came.
void tells(int i, int way, bool made) {
    float rays = 0.0;
    for (int c = 3; c >= 0; --c) {
        int   t = tellsAt(i, c, way), s = noiseAt(i, c, way);
        float unit = made || uSince == 0 ? 1.0 : max(uintBitsToFloat(turns[s]), 1e-10), was = unit * uScale * uScale;
        vec3  now = vec3(turns[t], turns[t + 1], turns[t + 2]) / 16384.0, then = vec3(turns[t + 3], turns[t + 4], turns[t + 5]) / 16384.0;
        vec3  two = vec3(turns[t + 6], turns[t + 7], turns[t + 8]) / 256.0 * unit;  // now * now, then * then, now * then
        rays += float(turns[t + 9]) / 256.0;
        vec3  a = vec3(0.0);
        float b = 1.0, both = 1.0, square = 1.0, rest = 0.0;
        if (rays > 0.5) {
            now /= rays, then /= rays, two /= rays;
            float n = bright(now), o = bright(then), spread = max(two.y - o * o, 1e-3 * two.y);
            // (Where few rays or an even wall do not tell the line, all goes by the same share; and none by more than that,
            // or what is far over the mean by chance would grow from frame to frame.)
            float share = o > 1e-6 ? clamp(n / o, 0.0, 4.0) : 1.0;
            if (spread > 1e-20) b = clamp((two.z - o * n + 0.1 * two.y * share) / (spread + 0.1 * two.y), 0.0, max(share, 1.0)), both = clamp(two.z / two.y, 0.0, 4.0), square = clamp(two.x / two.y, 0.0, 64.0);
            else if (two.x > 1e-20) both = 0.0, square = 64.0;
            a = now - b * then;
            rest = max(two.x - n * n - 2.0 * b * (two.z - n * o) + b * b * (two.y - o * o), 0.0);  // (what the line leaves over, a ray)
            if (made || uSince == 0) was = max(two.y, two.x);
            turns[s] = floatBitsToUint(max(mix(was * square, two.x, 0.3), 1e-10));
        } else turns[s] = floatBitsToUint(was);
        turns[t] = floatBitsToUint(b), turns[t + 4] = floatBitsToUint(both), turns[t + 5] = floatBitsToUint(square), turns[t + 6] = floatBitsToUint(max(was, 1e-10));
        for (int k = 0; k < 3; ++k) turns[t + 1 + k] = floatBitsToUint(a[k]);
        turns[t + 8] = floatBitsToUint(rest), turns[t + 7] = floatBitsToUint(rays > 0.5 ? bright(now) - bright(then) : 0.0);
    }
}
void main() {
    int n = int(gl_GlobalInvocationID.x);
    if (n >= min(used[3], kPool[3])) return;
    int i = lists[kFirst[3] + n];
    if (i < 0) return;
    if (uWeigh == 1) for (int w = 0; w < 16; ++w) tells(i, w, probes[i].age == 0u);
    float age = min(float(probes[i].age), float(uSince));  // (what it had when the light last changed says nothing of now)
    float all = 0.0, went = 0.0;
    for (int w = 0; w < 16; ++w) {
        int  r = turnAt(i, w), b = bringsAt(i, w);
        vec3 now = vec3(turns[r], turns[r + 1], turns[r + 2]), then = vec3(turns[r + 3], turns[r + 4], turns[r + 5]);
        vec3 brings = age > 0.0 ? uintBitsToFloat(uvec3(turns[b], turns[b + 1], turns[b + 2])) : 0.5 * (now + then);
        // (Now and then have to count alike. Over what there was then, or with a fall cut at all there is and a rise not,
        // what goes up and down by chance comes out as a rise, and thrown back and forth it has no end.)
        vec3 change = (now - then) / max(max(brings, abs(now - then)), vec3(1.0));
        all += dot(max(brings, abs(now - then)), vec3(1.0)), went += dot(now - then, vec3(1.0));
        brings *= 1.0 + change, brings += (now - brings) / min(age + 1.0, 16.0);
        for (int k = 0; k < 3; ++k) turns[r + k] = floatBitsToUint(change[k]), turns[b + k] = floatBitsToUint(brings[k]);
    }
    // How many rays the light kept is worth goes by how far off it may be over how much rays differ now. What it is moved
    // on by is off by a share of the change, and all of it was off by a share of the light there was: where that has
    // fallen to a tenth, what a hundred rays told then is worth one of now.
    float left = 1.0 + went / max(all, 1.0), off = uDoubt * (left - 1.0);
    turns[doubtAt(i)] = packHalf2x16(vec2(left * left, off * off));
}
)";
const char* kFiner = R"(
layout(local_size_x = 64) in;
uniform int uSince;
void main() {
    int n = int(gl_GlobalInvocationID.x);
    if (n >= min(used[2], kPool[2])) return;
    int i = lists[kFirst[2] + n];
    if (i < 0) return;
    float age = min(float(probes[i].age), float(uSince));
    for (int w = 0; w < 16; ++w) {
        int  r = finerAt(i, w);
        vec3 now = vec3(turns[r], turns[r + 1], turns[r + 2]), then = vec3(turns[r + 3], turns[r + 4], turns[r + 5]);
        float rays = float(turns[r + 9]) / kOne;
        vec3 brings = age > 0.0 ? uintBitsToFloat(uvec3(turns[r + 6], turns[r + 7], turns[r + 8])) : 0.5 * (now + then);
        vec3 change = (now - then) / max(max(brings, abs(now - then)), vec3(1.0));
        brings *= 1.0 + change, brings += (now - brings) / min(age + 1.0, 16.0);
        for (int k = 0; k < 3; ++k) turns[r + k] = floatBitsToUint(change[k]), turns[r + 6 + k] = floatBitsToUint(brings[k]);
        turns[r + 9] = floatBitsToUint(rays / (rays + uFiner));
    }
}
)";

const char* kJoin = R"(
#if kC == 0
layout(local_size_x = 16) in;
layout(rgba16f, binding = 0) uniform image2D uAtlasOut;
layout(rgba16f, binding = 1) writeonly uniform image2D uAheadOut;
layout(rgba16f, binding = 2) writeonly uniform image2D uAheadWas;
uniform float uAhead;
layout(std430, binding = 7) readonly buffer Weights { float weights[]; };
#else
layout(local_size_x = 64) in;
#endif
layout(std430, binding = 5) buffer Kept { uint kept[]; };       // a direction: the light its rays brought, over all of them; how many; how open each part is
layout(std430, binding = 6) buffer Joined { uvec2 joined[]; };  // light, and how sure
uniform float uStays, uScale, uTrust, uRegion, uDoubt;
uniform int   uTurns, uTest, uAside, uWeigh, uSince, uPiece;
uniform float uApart;
const int kOff = 4 * (kBinFirst[3] + kPool[3] * 1024);  // past the rest of what is kept: how far off the light of a direction may be
uniform float uCap, uLow;
shared int   sUp[8];
shared float sPart[8], sCounts[8];
float upperCounts = 1.0;
shared vec4  sOwn[gl_WorkGroupSize.x];
#if kC == 0
shared vec3  sChange[16];
#endif
int upper(ivec3 cell, int level) {
    uvec2 k = worldKey(cell, level, kC + 1);
    for (int i = 0; i < 24; ++i, k.x = (k.x + 1u) & uint(kWorldSlots - 1)) {
        if (slots[k.x].x == k.y) { upperCounts = (slots[k.x].y & kWorldAside) != 0u ? 1e-4 : 1.0; return (slots[k.x].y & kWorldTouched) != 0u ? int(slots[k.x].y & kWorldIndex) - 1 : -1; }
        if (slots[k.x].x == 0u) return -1;
    }
    return -1;
}
void main() {
    const int kWays = 16 << (2 * kC), kParts = max(kWays / 64, 1);
    int me = int(gl_LocalInvocationIndex), group = int(gl_WorkGroupID.x), i = lists[kFirst[kC] + group / kParts], way = (group % kParts) * 64 + me;
    if (kC < 3 && me < 8) {
        sUp[me] = -1;
        if (i >= 0) {
            ivec3 cell = probes[i].cell.xyz, o = ivec3(me & 1, (me >> 1) & 1, me >> 2);
            vec3  w = mix(vec3(0.75), vec3(0.25), equal(cell & 1, ivec3(1))), part = mix(1.0 - w, w, vec3(o));
            uint  link = (probes[i].links >> (3 * me)) & 7u;
            int   u = link == 0u || link == 7u ? -1 : upper(((cell - 1) >> 1) + o, (probes[i].cell.w & ~48) + 16 * int(link - 1u));
            sUp[me] = u < 0 ? -1 : u - kFirst[min(kC + 1, 3)], sPart[me] = part.x * part.y * part.z, sCounts[me] = upperCounts;
            if ((uTest & 2) != 0) { ivec3 to = ((cell - 1) >> 1) + o; if (to != (cell >> 1)) sUp[me] = -1; }
        }
    }
    barrier();
    vec4 own = vec4(0.0);  // light, and how many rays it stands for
#if kC == 0
    sChange[me] = vec3(0.0);
#endif
    int  region = i;
    int  finer = kC == 2 ? i : -1;
    for (int c = kC; c < 3 && region >= 0; ++c) region = probes[region].parent == 0xffffffffu ? -1 : int(slots[probes[region].parent].y & kWorldIndex) - 1, finer = c == 1 ? region : finer;
    if (i >= 0) {
        int   b = kBinFirst[kC] + (i - kFirst[kC]) * kWays + way, a = kWords * b;
        uvec4 n = uvec4(bins[a + 3], bins[a + 4], bins[a + 5], bins[a + 6]);
        vec4  on = vec4(n.x & 0xffffu, n.x >> 16, n.y & 0xffffu, n.y >> 16) / kOne, ended = vec4(n.z & 0xffffu, n.z >> 16, n.w & 0xffffu, n.w >> 16) / kOne;
        vec4  open = vec4(1.0), share = vec4(0.25);
        vec3  sum = vec3(bins[a], bins[a + 1], bins[a + 2]) / kFixed, more = vec3(ivec3(bins[a + 7], bins[a + 8], bins[a + 9])) / kFixed;
        ivec2 low = (ivec2(bins[a + 10], bins[a + 11]) << 16) >> 16, high = (ivec2(bins[a + 10], bins[a + 11]) - low) >> 16;
        uint any = n.x | n.y | n.z | n.w;  // (of rays that repeat there may be a change alone)
        for (int k = 7; k < kWords; ++k) any |= bins[a + k];
        if (any != 0u) for (int k = 0; k < kWords; ++k) bins[a + k] = 0u;
        share = worldShares(probes[i].faces, way, 4 << kC);
        vec3  light = vec3(0.0);
        vec4  counted = on + ended;
        // The probe's rays: this frame's; those kept with the light; those kept long, for how many of them a direction
        // can expect (`mine`, a share): that is of the place, not of the light, and changes slowly.
        vec2  had = unpackHalf2x16(probes[i].told[(uFrame + 1u) & 1u]) * 64.0;
        float came = float(probes[i].rays) / kOne, these = dot(counted, vec4(1.0)), mine = 0.0, lost = 0.0, falls = 0.0;
        float held = 1.0 / (float(probes[i].age) + 1.0);
        vec2  stay = had * (1.0 - vec2(max(held, 1.0 / uStays), max(held, 1.0 / 64.0))), have;
        if (came <= 0.0) stay.x = (uTest & 512) != 0 ? stay.x : had.x, stay.y = (uTest & 128) != 0 ? stay.y : had.y;  // (nothing new to make up for)
        // (Where no ray starts any more it lets go of what it was told: seen again, it goes by what it is told then.)
        if (int(uFrame - probes[i].asked) > uAside) stay *= 0.8;
        if (uDoubt > 0.0 && uTurns == 1 && region >= 0) { vec2 d = unpackHalf2x16(turns[doubtAt(region)]); falls = clamp((1.0 - d.x) * 5.0 - 0.2, 0.0, 1.0), d.x /= 1.0 + d.y * stay.x; lost = 1.0 - min(d.x, 1.0); stay.x *= min(d.x, 1.0); }
        have = stay + came;
        vec3 step3 = vec3(0.0);
        vec4 stepOpen = vec4(0.0);
        if (probes[i].age > 0u) {
            vec2 rg = unpackHalf2x16(kept[4 * b]), z = unpackHalf2x16(kept[4 * b + 1]);
            light = vec3(rg, z.x) * uScale, mine = z.y, open = vec4(unpackHalf2x16(kept[4 * b + 2]), unpackHalf2x16(kept[4 * b + 3]));
            if (uTurns == 1) {
                // What the few rays of one direction tell of its change is mostly noise, and what is kept is thrown back
                // and forth: so it counts by how many they are, and for the rest the change of the region as a whole.
                float again = float(probes[i].again) / kOne * mine, sure = again / (again + uTrust);
                if ((uTest & 128) != 0) {
                    float old = float(probes[i].age), frames = old < 64.0 ? 0.5 * (old + 1.0) : 64.0 - 31.5 * pow(63.0 / 64.0, old - 63.0);
                    again = had.y / max(frames, 1.0) * mine, sure = again / (again + uTrust);
                }
                vec3  change = vec3(0.0);
                if (region >= 0) {
                    int r = turnAt(region, way >> (2 * kC));
                    change = clamp(uintBitsToFloat(uvec3(turns[r], turns[r + 1], turns[r + 2])), -uLow, uCap);
#if kC < 3
                    if (uFiner > 0.0 && finer >= 0) {
                        int f = finerAt(finer, way >> (2 * kC));
                        change = mix(change, clamp(uintBitsToFloat(uvec3(turns[f], turns[f + 1], turns[f + 2])), -uLow, uCap), uintBitsToFloat(turns[f + 9]));
                    }
#endif
                }
#if kC == 0
                sChange[me] = change;
#endif
                step3    = (1.0 - sure) * uRegion * change * light + sure * more / max(again, 1e-3);
                if ((uTest & 32) != 0) step3 = step3 * 0.0 + (1.0 - sure) * uRegion * change * light + sure * more / max(again + uTrust, 1e-3);
                stepOpen = ((uTest & 64) != 0 ? 0.0 : 1.0) * sure * vec4(low.x, high.x, low.y, high.y) / kOne / (max(again, 1e-3) * max(share, vec4(0.02)));
                if (uWorldRepeats == 1) light += step3, open += stepOpen;
                // (Where the rays that tell the change are those counted too, what is kept is brought by what they told
                // then nearer to the light of then, and moved on after: the other way round the directions that by chance
                // had many of them took back a part of the change they had just made.)
                else sum -= more, on -= vec4(low.x, high.x, low.y, high.y) / kOne;
            }
        }
)"
// (In two pieces: a string may only be so long.)
R"(
        bool  first = mine <= 0.0;  // (no ray has told of it before)
        bool  weigh = uWeigh == 1 && uTurns == 1 && uWorldRepeats == 2 && region >= 0 && uSince > 2 && probes[region].age > 2u;
        if (uWeigh == 1 && !weigh) kept[kOff + b] = 0u;
        vec3  weighed = vec3(0.0);
        if (weigh) {
            // What was kept goes on as the light of all rays of the region did, and may be off by how unevenly that went.
            // Then this frame's rays of the direction itself, as they were and as they are: each counts by how far off it
            // may be, and that both are of the same rays (least squares: a Kalman filter of two readings).
            int   r = tellsAt(region, kC, way >> (2 * kC));
            float b1 = uintBitsToFloat(turns[r]), both = uintBitsToFloat(turns[r + 4]), square = uintBitsToFloat(turns[r + 5]), unit = uintBitsToFloat(turns[r + 6]), rose = uintBitsToFloat(turns[r + 7]);
            vec3  a1 = uintBitsToFloat(uvec3(turns[r + 1], turns[r + 2], turns[r + 3])), now = first || probes[i].age == 0u ? sum : sum + more;
            float v = uintBitsToFloat(kept[kOff + b]) * uScale;
            v = v <= 0.0 ? 1.0 / max(mine * had.x, 0.05) : v * v / unit;
            if (first) v = 1.0 / max(these, 0.05);
            else {
                float had1 = bright(light), rays = max(mine, these / max(have.x, 1e-3)) * came;
                vec3  goes = a1 + b1 * light;
                if ((uPiece & 8) != 0) {
                    // First what the rays told of the light as it was, by how far off what was kept may be; then all of it
                    // moved on, by the direction's own rays as far as they are many and by the region's line for the rest.
                    float s = 1.0 / max(rays, 1e-3), k = v / (v + s), again = float(probes[i].again) / kOne * mine, sure = again / (again + uTrust), over = uintBitsToFloat(turns[r + 8]) / unit;
                    float long8 = max(rays, k * these) / max(k, 1e-6);
                    if ((uPiece & 32) != 0) long8 = max(min(long8, mine * have.x), these), k = clamp(rays / max(long8, 1e-3), 0.0, 1.0);  // (never kept longer than it was)
                    vec3  known = light + (now - more - light * these) / max(long8, 1e-3), on1 = a1 + b1 * known;
                    if ((uPiece & 128) != 0 || ((uPiece & 64) != 0 && rose > 0.0)) {
                        int  q = turnAt(region, way >> (2 * kC));
                        vec3 by = clamp(uintBitsToFloat(uvec3(turns[q], turns[q + 1], turns[q + 2])), -uLow, uCap);
                        on1 = known * (1.0 + by), b1 = 1.0 + bright(by);
                    }
                    if ((uPiece & 16) == 0 && (bright(on1) - bright(known)) * rose < 0.0) on1 = known;
                    float goesBy = (1.0 - sure) * b1 + sure;
                    weighed = known + (1.0 - sure) * (on1 - known) + sure * more / max(again, 1e-3);
                    v = max((1.0 - k) * v * goesBy * goesBy + over * (uApart * (1.0 - sure) * (1.0 - sure) + sure * sure / max(again, 1e-3)), s * square / 32.0);
                    rays = 0.0;
                } else {
                if ((uPiece & 1) != 0) goes = light, b1 = 1.0;
                if ((uPiece & 16) == 0 && (bright(goes) - had1) * rose < 0.0) goes = light;  // (none grows darker while the region grows lighter)
                float q = uApart * (abs(b1 * (1.0 - b1)) * had1 * had1 + min(abs(1.0 - b1), 1.0) * pow(min(abs(had1), abs(bright(a1))), 2.0)) + 1e-3 * had1 * had1;
                float c0 = v, c1 = b1 * v, c2 = b1 * b1 * v + q / unit;
                weighed = goes, v = c2;
                if (rays > 1e-3 && (uPiece & 2) == 0) {
                    float s = 1.0 / rays, m0 = c0 + s * 1.005, m1 = c1 + s * both, m2 = c2 + s * square * 1.005 + 1e-6 * s, det = max(m0 * m2 - m1 * m1, 1e-6 * m0 * m2);
                    float k0 = (c1 * m2 - c2 * m1) / det, k1 = (c2 * m0 - c1 * m1) / det;
                    if ((uPiece & 4) != 0) k0 = 0.0, k1 = c2 / m2;
                    weighed += k0 * ((now - more) / rays - light) + k1 * (now / rays - goes);
                    v = max(c2 - k0 * c1 - k1 * c2, s * square / 32.0);
                }
                }
            }
            kept[kOff + b] = floatBitsToUint(sqrt(max(v, 0.0) * unit));
        }
        if (these > 1e-4 && !first) {
            // What this frame's rays found over what was known, spread over the rays kept and those expected. A mean over
            // the rays that came would be too high: where the few that count for much stayed away, those sent to the light
            // have it alone.
            float over = max(mine * have.x, these);
            light += (sum - light * these) / over;
            float stands = uDoubt > 0.0 ? max(over, 0.5 * mine * have.y) : over;  // (how open it is does not go with the light)
            open  += (on - open * counted) / max(max(stands * share, counted), vec4(1e-3));
        } else if (these > 1e-4) {
            if (uTurns == 1 && uWorldRepeats == 2 && probes[i].age > 0u) sum += more, on += vec4(low.x, high.x, low.y, high.y) / kOne;
            light = sum / these;
            open  = mix(vec4(dot(on, vec4(1.0)) / these), on / max(counted, vec4(1e-3)), clamp(counted * 4.0, 0.0, 1.0));  // (a part that no ray was in: as the direction as a whole)
        }
        if (!first && uTurns == 1 && uWorldRepeats == 2) light += step3, open += stepOpen;
        if (weigh && !first) light = weighed;
        mine = (mine * stay.y + these) / max(have.y, 1e-3);
        float all = mine * have.y;  // how many rays have told of it
        if (all <= 1e-3) all = 0.0;
        vec4 past = all > 0.0 ? open * share : vec4(0.0);
        // (Nothing here may be scaled by a factor of its own each frame, as light by the share that ended over the one
        // counted: a thousandth too much, over 256 frames and thrown back and forth, and the room lit itself.)
        if (way == 0) probes[i].told[uFrame & 1u] = packHalf2x16(min(have / 64.0, vec2(60000.0)));
        // (Kept as they come out, a little under nothing or over all of it too: cut there, what is by chance would only
        // ever add. These are for what has gone wrong.)
        if ((uTest & 8) == 0) light = clamp(light, -6e4, 6e4), open = clamp(open, -1.0, 2.0);
        else light = clamp(light, 0.0, 6e4), open = clamp(open, 0.0, 1.0);
        vec3 near = light;
        kept[4 * b + 2] = packHalf2x16(open.xy), kept[4 * b + 3] = packHalf2x16(open.zw);
        float known = all > 0.0 ? 1.0 : 0.0;
#if kC < 3
        // (A direction no ray has told of yet has what the next cascade knows of it. Left out, the others stood for
        // it, and those are the ones near the normal: a probe just made was as if it saw only what is in front of it.)
        float told = min(all, 1.0);
        vec4 mean = vec4(0.0);  // of the four parts
        for (int k = 0; k < 4; ++k) {
            if (abs(past[k]) < 1e-6 && told >= 1.0) continue;
            vec4 next = vec4(0.0);
            float all8 = 0.0;
            for (int j = 0; j < 8; ++j) {
                if (sUp[j] < 0) continue;
                uvec2 v = joined[kJoinFirst[kC + 1] + (sUp[j] * kWays + way) * 4 + k];
                vec2  z = unpackHalf2x16(v.y);
                next += sPart[j] * sCounts[j] * z.y * vec4(unpackHalf2x16(v.x), z.x, 1.0), all8 += sPart[j] * z.y;
            }
            next *= all8 / max(next.w, 1e-12);  // (those that no ray starts in now: worldSum)
            if (next.w > 1e-6) light += past[k] * next.rgb / next.w, mean += vec4(next.rgb / next.w, 1.0) * min(next.w, 1.0);
            else known -= past[k];
        }
        if (all > 0.0 && known < 1.0) known = max(known, 0.0), light /= max(known, 1e-3);
        known = min(known, 1.0);
        told *= known;
        if ((uTest & 256) == 0 && falls > 0.0 && all > 0.0 && mean.w > 1e-3) {
            // (A direction that few rays go to now would keep what it had. What stands near is lit no more than by what is
            // further on: it has no more than that, by how much of it is hidden, as far as what it was told no longer counts.)
            vec3  as = min(max(1.0 - dot(past, vec4(1.0)), 0.0) * mean.rgb / mean.w - near, 0.0);
            float tells = mine * have.x, told0 = clamp(min(tells, 1.0) / max(min(0.5 * mine * have.y, 1.0), 1e-3), 0.0, 1.0);
            light += as * falls * (1.0 - told0), near += as * falls * lost / (1.0 + tells);
        }
        float rest = (1.0 - told) * mean.w * 0.25;
        if (rest > 0.0) light = (light * told + mean.rgb / mean.w * rest) / (told + rest), all = max(all * known, told + rest), known = 1.0;
#endif
        kept[4 * b] = packHalf2x16(near.rg), kept[4 * b + 1] = packHalf2x16(vec2(near.b, mine));
        own = vec4(light, all * known);
    }
    sOwn[me] = own;
    barrier();
    if (i < 0) return;
#if kC == 0
    for (int node = me; node < kWorldSide * kWorldSide; node += 16) {
        vec4 sum = vec4(0.0);
        vec3 on = vec3(0.0);
        for (int w = 0; w < 16; ++w) sum += weights[16 * node + w] * min(sOwn[w].w, 1.0) * vec4(sOwn[w].rgb, 1.0), on += weights[16 * node + w] * min(sOwn[w].w, 1.0) * sOwn[w].rgb * sChange[w];
        // The rays of the next frame read here what lights the places they meet: a frame late for each time the light is
        // thrown back, and most of it has been several times. So they get it as it will be then, as much further on as it
        // came since the last frame; but not where it jumps, or it would swing about.
        ivec2 at = ivec2(i % kWorldAcross, i / kWorldAcross) * kWorldSide + ivec2(node % kWorldSide, node / kWorldSide);
        vec4 was = imageLoad(uAtlasOut, at), ahead = sum;
        if ((uTest & 1) != 0) { if (uAhead > 0.0 && uTurns == 1) ahead.rgb = max(sum.rgb + uAhead * on, 0.0); }
        else if (uAhead > 0.0 && probes[i].age > 2u && was.a > 1e-3 && sum.a > 1e-3) {
            vec3  now = sum.rgb / sum.a, more = now - was.rgb / was.a * uScale;
            float most = max(max(abs(more.r), max(abs(more.g), abs(more.b))) / max(max(now.r, max(now.g, now.b)), 1e-6), 1e-6);
            ahead.rgb = max(now + more * uAhead * min(0.1 / most, 1.0) * clamp(2.0 - most / 0.2, 0.0, 1.0), 0.0) * sum.a;
        }
        imageStore(uAheadOut, at, worldHalf(ahead));
        if (probes[i].age < 1u) imageStore(uAheadWas, at, ahead);  // (what was there was another's)
        imageStore(uAtlasOut, at, worldHalf(sum));
    }
#else
    joined[kJoinFirst[kC] + (i - kFirst[kC]) * kWays + way] = uvec2(packHalf2x16(own.rg), packHalf2x16(vec2(own.b, own.w / (own.w + 0.5))));
#endif
}
)";

const std::string& Constants() {
    static const std::string s = "const int kWorldSlots = " + std::to_string(kSlots) + ", kWorldSide = " + std::to_string(kSide) + ", kWorldAcross = " + std::to_string(kAcross) + ";\n";
    return s;
}

const std::string& Pools() {
    static const std::string s = [] {
        std::string t = "const int kProbes = " + std::to_string(kProbes) + ";\n";
        t += "const int kPool[4] = " + List([](int c) { return kPool[c]; }) + ";\n";
        t += "const int kFirst[4] = " + List([](int c) { int n = 0; for (int i = 0; i < c; ++i) n += kPool[i]; return n; }) + ";\n";
        t += "const int kBinFirst[4] = " + List([](int c) { return BinFirst(c); }) + ";\n";
        t += "const int kJoinFirst[4] = " + List([](int c) { return JoinFirst(c); }) + ";\n";
        return t;
    }();
    return s;
}

void Buffer(uint32_t& b, size_t bytes, const void* data) {
    glGenBuffers(1, &b);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, b);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), data, GL_DYNAMIC_COPY);
}

void Texture(uint32_t& t, uint32_t format, int width, int height, uint32_t filter) {
    if (t) glDeleteTextures(1, &t);
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexStorage2D(GL_TEXTURE_2D, 1, format, width, height);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(filter)), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(filter));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

// The square to the sphere, as worldSquare goes back.
glm::vec3 Direction(glm::vec2 s) {
    s = s * 2.0f - 1.0f;
    const float x = std::abs(s.x), y = std::abs(s.y), in = 1.0f - x - y, r = 1.0f - std::abs(in);
    const float turn = (r > 0.0f ? (y - x) / r + 1.0f : 1.0f) * 0.785398163f, f = r * std::sqrt(std::max(2.0f - r * r, 0.0f));
    return {std::copysign(f * std::cos(turn), s.x), std::copysign(f * std::sin(turn), s.y), std::copysign(1.0f - r * r, in)};
}

// How much of what falls on a surface, by the cosine, comes from each of the first cascade's 16 directions: for the
// normals at the 9 x 9 nodes.
std::vector<float> Weights() {
    constexpr int kFine = 24;
    std::vector<float> w(kSide * kSide * 16, 0.0f);
    for (int node = 0; node < kSide * kSide; ++node) {
        const glm::vec3 n = glm::normalize(Direction(glm::vec2(node % kSide, node / kSide) / static_cast<float>(kSide - 1)));
        float all = 0.0f;
        for (int y = 0; y < 4 * kFine; ++y)
            for (int x = 0; x < 4 * kFine; ++x) {
                const int   cx = x / kFine, cy = y / kFine, way = (cx & 1) | (cy & 1) << 1 | (cx >> 1) << 2 | (cy >> 1) << 3;
                const float c = std::max(glm::dot(n, Direction((glm::vec2(x, y) + 0.5f) / (4.0f * kFine))), 0.0f);
                w[16 * node + way] += c, all += c;
            }
        for (int i = 0; i < 16; ++i) w[16 * node + i] /= all;
    }
    return w;
}

constexpr uint32_t kBetween = GL_SHADER_STORAGE_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT | GL_COMMAND_BARRIER_BIT;

}  // namespace

WorldCascades::WorldCascades() = default;
WorldCascades::~WorldCascades() { Shutdown(); }

const std::string& WorldCascades::Glsl() {
    static const std::string s = Constants() + kSquare + kFind + kRead + kWay;
    return s;
}

double WorldCascades::Megabytes() {
    return (kSlots * 40.0 + kProbes * 88.0 + kPool[2] * 672.0 + kPool[3] * 576.0 + kPool[2] * 640.0 + kBins * 64.0 + kJoins * 8.0 + kAcross * kSide * (kPool[0] / kAcross) * kSide * 16.0) / 1048576.0;
}

void WorldCascades::Mark(const char* name) const {
    if (Marks) Marks->Mark(name);
}

bool WorldCascades::Init() {
    if (ready_ || failed_) return ready_;
    const auto make = [&](std::shared_ptr<ComputeShader>& to, const std::string& defines, std::initializer_list<const char*> parts) {
        std::string source = "#version 430 core\n" + defines + Constants() + Pools() + kSquare + kFind + kWay + kBuffers;
        for (const char* p : parts) source += p;
        to = std::make_shared<ComputeShader>();
        if (to->LoadFromSource(source) && to->IsValid()) return;
        SE_LOG_ERROR("WorldCascades: a shader failed to build");
        failed_ = true;
    };
    const std::string tells = blocked_.empty() ? "bool worldBlocked(vec3 a, vec3 b) { return false; }\n" : blocked_;
    make(clear_, "", {kClear}), make(keep_, "", {kTurns, kKeep}), make(change_, "", {kTurns, kChange}), make(finer_, "", {kBinsGlsl, kTurns, kFiner}), make(size_, "", {kSize});
    make(place_, "", {kTouch, kPlace}), make(deposit_, "", {kBinsGlsl, kTurns, kDeposit});
    make(guide_, "", {kGuideGlsl, kGuide}), make(aim_, "", {kGuideGlsl, kKnown, kAim}), make(had_, "", {kHad}), make(near_, "", {kShares, kKnown, kNear});
    for (int c = 0; c < kCascades; ++c) {
        const std::string own = "#define kC " + std::to_string(c) + "\n";
        make(number_[c], own, {tells.c_str(), kTouch, kKnown, kNumber}), make(join_[c], own, {kBinsGlsl, kShares, kTurns, kJoin});
        if (c < kCascades - 1) make(link_[c], own, {tells.c_str(), kKnown, kLink});
    }
    if (failed_) return false;

    const std::vector<uint32_t> empty(std::max<size_t>(static_cast<size_t>(kBins) * 12, 1u), 0u);
    Buffer(slots_, kSlots * 8u, empty.data()), Buffer(cells_, kSlots * 16u, empty.data()), Buffer(starts_, kSlots * 16u, empty.data()), Buffer(probes_, kProbes * 80u, empty.data());
    Buffer(book_, (kBook + 2u * kProbes) * 4u, empty.data()), Buffer(bins_, kBins * 48u, empty.data()), Buffer(kept_, kBins * 20u, empty.data());
    Buffer(joined_, kJoins * 8u, empty.data());
    const std::vector<float> w = Weights();
    Buffer(weights_, w.size() * 4, w.data());
    Buffer(guides_, kPool[2] * 672u, empty.data()), Buffer(turns_, kPool[3] * 3396u + kPool[2] * 640u, empty.data());
    for (uint32_t* t : {&atlas_, &aheads_[0], &aheads_[1]}) Texture(*t, GL_RGBA16F, kAcross * kSide, kPool[0] / kAcross * kSide, GL_LINEAR);
    return ready_ = true;
}

void WorldCascades::Shutdown() {
    for (uint32_t* b : {&slots_, &cells_, &starts_, &probes_, &book_, &bins_, &kept_, &joined_, &weights_, &guides_, &turns_})
        if (*b) glDeleteBuffers(1, b), *b = 0;
    for (uint32_t* t : {&atlas_, &aheads_[0], &aheads_[1], &origins_[0], &origins_[1], &facing_[0], &facing_[1], &light_[0], &light_[1], &landed_[0], &landed_[1], &then_[0], &then_[1], &way_[0], &way_[1], &nearOut_})
        if (*t) glDeleteTextures(1, t), *t = 0;
    clear_ = keep_ = place_ = size_ = deposit_ = guide_ = aim_ = had_ = near_ = change_ = finer_ = nullptr;
    for (int c = 0; c < kCascades; ++c) number_[c] = join_[c] = nullptr;
    for (auto& l : link_) l = nullptr;
    ready_ = false, reset_ = true, width_ = height_ = 0;
}

void WorldCascades::Resize(int width, int height) {
    if (width == width_ && height == height_) return;
    width_ = width, height_ = height;
    for (int s = 0; s < kSets; ++s) {
        Texture(origins_[s], GL_RGBA32F, RayWidth(s), RayHeight(s), GL_NEAREST);
        Texture(facing_[s], GL_RGBA16F, RayWidth(s), RayHeight(s), GL_NEAREST);
        Texture(light_[s], GL_RGBA16F, RayWidth(s), RayHeight(s), GL_NEAREST);
    }
    for (int s = 0; s < kSets; ++s) Texture(then_[s], GL_RGBA16F, RayWidth(s), RayHeight(s), GL_NEAREST), Texture(way_[s], GL_RG32UI, RayWidth(s), RayHeight(s), GL_NEAREST);
    Texture(nearOut_, GL_RGBA16F, RayWidth(0), RayHeight(0), GL_NEAREST);
    traced_ = false;
    Texture(landed_[0], GL_RGBA32F, RayWidth(1), RayHeight(1), GL_NEAREST), Texture(landed_[1], GL_RGBA16F, RayWidth(1), RayHeight(1), GL_NEAREST);
    const std::vector<float> none(static_cast<size_t>(RayWidth(1)) * RayHeight(1) * 4, 0.0f);
    glBindTexture(GL_TEXTURE_2D, landed_[0]), glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, RayWidth(1), RayHeight(1), GL_RGBA, GL_FLOAT, none.data());
}

bool WorldCascades::Begin(const Frame& in) {
    if (turn_ == 0 && std::getenv("XS")) turn_ = static_cast<uint32_t>(std::atoi(std::getenv("XS")));
    if (!Init() || in.Width <= 0 || in.Height <= 0) return false;
    config_.Apart = std::clamp(config_.Apart, 1, 4);
    Resize((in.Width + config_.Apart - 1) / config_.Apart, (in.Height + config_.Apart - 1) / config_.Apart);
    frame_ = in, fresh_ = false, ++turn_;
    repeats_ = config_.Repeats && in.Turning && traced_ && !reset_, both_ = repeats_ && std::getenv("XB");
    Use(*had_), had_->SetInt("uLight", 0); if (std::getenv("XR") && (std::atoi(std::getenv("XR")) & 1)) had_->SetInt("uWorldRepeats", 0);
    for (int s = 0; s < kSets && !both_; ++s) {
        glActiveTexture(GL_TEXTURE0), glBindTexture(GL_TEXTURE_2D, light_[s]);
        glBindImageTexture(0, then_[s], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        had_->Dispatch(static_cast<uint32_t>(RayWidth(s) + 7) / 8, static_cast<uint32_t>(RayHeight(s) + 7) / 8, 1);
    }
    glMemoryBarrier(kBetween);
    if (reset_) tableEye_ = in.Eye, tableGrow_ = config_.CellPixels * in.PixelScale / config_.Smallest;
    return true;
}

void WorldCascades::SetGlows(const std::vector<Glow>& glows) {
    glows_.clear();
    for (const Glow& g : glows) {
        if (glows_.size() >= 4 * kMaxGlows) break;
        const glm::mat4 in = glm::inverse(g.Box);
        for (int r = 0; r < 3; ++r) glows_.push_back({in[0][r], in[1][r], in[2][r], in[3][r]});
        glows_.push_back(glm::vec4(glm::dot(g.Light, glm::vec3(0.2126f, 0.7152f, 0.0722f)), 0.0f, 0.0f, 0.0f));
    }
}

void WorldCascades::Aim(int set) {
    Use(*aim_), aim_->SetInt("uSet", set), aim_->SetInt("uGuided", config_.Guided && traced_ && !reset_ ? 1 : 0);
    aim_->SetInt("uGlowCount", config_.Guided ? static_cast<int>(glows_.size() / 4) : 0);
    if (std::getenv("XR") && (std::atoi(std::getenv("XR")) & 4)) aim_->SetInt("uWorldRepeats", 0);
    aim_->SetFloat("uLearned", std::getenv("XI") ? static_cast<float>(std::atof(std::getenv("XI"))) : 0.5f);
    aim_->SetInt("uTry", std::getenv("XA") ? std::atoi(std::getenv("XA")) : 0);
    if (!glows_.empty()) glUniform4fv(glGetUniformLocation(aim_->GetID(), "uGlows"), static_cast<GLsizei>(glows_.size()), &glows_[0].x);
    int unit = 0;
    for (const auto& [name, texture] : {std::pair{"uOrigins", origins_[set]}, std::pair{"uFacing", facing_[set]}, std::pair{"uThen", then_[set]}}) {
        aim_->SetInt(name, unit);
        glActiveTexture(GL_TEXTURE0 + unit++), glBindTexture(GL_TEXTURE_2D, texture);
    }
    glActiveTexture(GL_TEXTURE0);
    glBindImageTexture(0, way_[set], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RG32UI);
    aim_->Dispatch(static_cast<uint32_t>(RayWidth(set) + 7) / 8, static_cast<uint32_t>(RayHeight(set) + 7) / 8, 1);
    glMemoryBarrier(kBetween);
    Mark("world: ways");
}

// Until Finish the table is the last frame's, and so is the eye that its cells were sized by.
void WorldCascades::Bind(const ComputeShader& shader, int unit, bool ahead, int then) const {
    shader.Bind();
    shader.SetVec3("uWorldEye", tableEye_), shader.SetFloat("uWorldGrow", tableGrow_), shader.SetFloat("uWorldCell", config_.Smallest);
    shader.SetFloat("uWorldScale", fresh_ ? 1.0f : frame_.HistoryScale);
    shader.SetInt("uWorldSecond", config_.Second), shader.SetInt("uWorldTurn", static_cast<int>(turn_ & 0xffffff)), shader.SetInt("uWorldApart", config_.Apart), shader.SetInt("uWorldRepeats", both_ ? 2 : repeats_ ? 1 : 0);
    shader.SetInt("uWorldAtlas", unit);
    glActiveTexture(GL_TEXTURE0 + unit), glBindTexture(GL_TEXTURE_2D, ahead ? aheads_[aheadNow_] : atlas_), glActiveTexture(GL_TEXTURE0);
    shader.SetInt("uWorldThenOn", both_ && then >= 0 ? 1 : 0), shader.SetInt("uWorldThen", then >= 0 ? then : unit), shader.SetFloat("uWorldThenScale", frame_.HistoryScale * scaleWas_);
    if (then >= 0) glActiveTexture(GL_TEXTURE0 + then), glBindTexture(GL_TEXTURE_2D, aheads_[aheadNow_ ^ 1]), glActiveTexture(GL_TEXTURE0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, slots_);
}

void WorldCascades::Use(const ComputeShader& shader) const {
    shader.Bind();
    shader.SetVec3("uWorldEye", tableEye_), shader.SetFloat("uWorldGrow", tableGrow_), shader.SetFloat("uWorldCell", config_.Smallest);
    shader.SetInt("uWorldSecond", config_.Second), shader.SetInt("uWorldTurn", static_cast<int>(turn_ & 0xffffff)), shader.SetInt("uWorldApart", config_.Apart), shader.SetInt("uWorldRepeats", both_ ? 2 : repeats_ ? 1 : 0);
    glUniform1ui(glGetUniformLocation(shader.GetID(), "uFrame"), turn_);
    const uint32_t all[] = {slots_, cells_, probes_, book_, bins_, kept_, joined_, weights_, starts_, guides_};
    for (uint32_t i = 0; i < 10; ++i) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i, all[i]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, turns_);
}

void WorldCascades::Lists(const ComputeShader&, int run) const {
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, book_);
    glDispatchComputeIndirect(static_cast<GLintptr>(run) * 16);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
    glMemoryBarrier(kBetween);
}

void WorldCascades::Finish() {
    tableEye_ = frame_.Eye, tableGrow_ = config_.CellPixels * frame_.PixelScale / config_.Smallest, fresh_ = true;
    const auto rays = [&](const ComputeShader& shader, int set) {
        shader.SetInt("uSet", set);
        int unit = 0;
        for (const auto& [name, texture] : {std::pair{"uOrigins", origins_[set]}, std::pair{"uFacing", facing_[set]}, std::pair{"uLight", light_[set]}, std::pair{"uThen", then_[set]}, std::pair{"uWay", way_[set]}}) {
            shader.SetInt(name, unit);
            glActiveTexture(GL_TEXTURE0 + unit++), glBindTexture(GL_TEXTURE_2D, texture);
        }
        glActiveTexture(GL_TEXTURE0);
        shader.Dispatch(static_cast<uint32_t>(RayWidth(set) + 7) / 8, static_cast<uint32_t>(RayHeight(set) + 7) / 8, 1);
    };
    Use(*clear_), clear_->Dispatch(kSlots / 256, 1, 1), glMemoryBarrier(kBetween);
    Use(*keep_), keep_->SetInt("uLife", config_.Life), keep_->SetInt("uAside", std::getenv("XO") ? std::atoi(std::getenv("XO")) : 100000); if (std::getenv("XR") && (std::atoi(std::getenv("XR")) & 32)) keep_->SetInt("uWorldRepeats", 0);  keep_->SetInt("uReset", reset_ ? 1 : 0), keep_->Dispatch((kProbes + 63) / 64, 1, 1), glMemoryBarrier(kBetween);
    Mark("world: table");
    Use(*place_);
    for (int s = 0; s < kSets; ++s) rays(*place_, s);
    glMemoryBarrier(kBetween);
    for (int c = 0; c < kCascades; ++c) {
        Use(*size_), size_->Dispatch(1, 1, 1), glMemoryBarrier(kBetween);
        Use(*number_[c]), number_[c]->SetFloat("uKept", config_.Kept);
        if (bindBlocked_) bindBlocked_(*number_[c]);
        Lists(*number_[c], c);
    }
    for (int c = 0; c < kCascades - 1; ++c) {
        Use(*link_[c]);
        if (bindBlocked_) bindBlocked_(*link_[c]);
        Lists(*link_[c], c);
    }
    Mark("world: cells");
    Use(*deposit_), deposit_->SetInt("uWeigh", std::getenv("XZ") ? 1 : 0), deposit_->SetInt("uSince", repeats_ ? since_ + 1 : 0), deposit_->SetFloat("uFiner", std::getenv("XY") ? static_cast<float>(std::atof(std::getenv("XY"))) : 0.0f), deposit_->SetFloat("uFirst", config_.First), deposit_->SetFloat("uMaxRay", config_.MaxRay), deposit_->SetFloat("uScale", frame_.HistoryScale); if (std::getenv("XR") && (std::atoi(std::getenv("XR")) & 64)) deposit_->SetInt("uWorldRepeats", 0); deposit_->SetInt("uWhole", std::getenv("XU") ? 1 : 0), deposit_->SetInt("uDrop", std::getenv("XD") ? std::atoi(std::getenv("XD")) : 0);
    for (int s = 0; s < kSets; ++s) rays(*deposit_, s);
    glMemoryBarrier(kBetween), Mark("world: rays counted");
    since_ = repeats_ ? since_ + 1 : -1;
    static const int weigh = std::getenv("XZ") ? 1 : 0;
    if (repeats_) Use(*change_), change_->SetInt("uWeigh", weigh), change_->SetFloat("uScale", frame_.HistoryScale), change_->SetInt("uSince", since_), change_->SetFloat("uDoubt", std::getenv("XP") ? static_cast<float>(std::atof(std::getenv("XP"))) : 0.0f), Lists(*change_, 3);
    if (repeats_ && std::getenv("XY")) Use(*finer_), finer_->SetInt("uSince", since_), finer_->SetFloat("uFiner", std::getenv("XY") ? static_cast<float>(std::atof(std::getenv("XY"))) : 0.0f), Lists(*finer_, 2);
    for (int c = kCascades - 1; c >= 0; --c) {
        Use(*join_[c]), join_[c]->SetInt("uWeigh", weigh), join_[c]->SetInt("uPiece", std::getenv("XQ") ? std::atoi(std::getenv("XQ")) : 0), join_[c]->SetInt("uSince", since_), join_[c]->SetFloat("uApart", weigh ? static_cast<float>(std::atof(std::getenv("XZ"))) : 1.0f), join_[c]->SetInt("uAside", std::getenv("XO") ? std::atoi(std::getenv("XO")) : 100000), join_[c]->SetFloat("uLow", std::getenv("XU") ? static_cast<float>(std::atof(std::getenv("XU"))) : std::getenv("XL") ? static_cast<float>(std::atof(std::getenv("XL"))) : 0.3f), join_[c]->SetFloat("uDoubt", std::getenv("XP") ? static_cast<float>(std::atof(std::getenv("XP"))) : 0.0f), join_[c]->SetFloat("uFiner", std::getenv("XY") ? static_cast<float>(std::atof(std::getenv("XY"))) : 0.0f), join_[c]->SetFloat("uStays", std::max(frame_.Turning ? std::min(config_.Turning, config_.Kept) : config_.Kept, 1.0f)), join_[c]->SetFloat("uCap", std::getenv("XL") ? static_cast<float>(std::atof(std::getenv("XL"))) : 1.0f), join_[c]->SetInt("uTest", std::getenv("XJ") ? std::atoi(std::getenv("XJ")) : 0), join_[c]->SetFloat("uScale", frame_.HistoryScale), join_[c]->SetFloat("uTrust", std::getenv("XT") ? static_cast<float>(std::atof(std::getenv("XT"))) : 4.0f), join_[c]->SetFloat("uRegion", std::getenv("XG") ? static_cast<float>(std::atof(std::getenv("XG"))) : 1.0f), join_[c]->SetInt("uTurns", repeats_ && !(std::getenv("XR") && (std::atoi(std::getenv("XR")) & 128)) ? 1 : 0);
        if (c == 0) glBindImageTexture(0, atlas_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16F), glBindImageTexture(1, aheads_[aheadNow_ ^ 1], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F), glBindImageTexture(2, aheads_[aheadNow_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F), join_[0]->SetFloat("uAhead", frame_.Turning ? config_.Ahead : 0.0f);
        Lists(*join_[c], 4 + c);
        if (c == 2 && config_.Guided) Use(*guide_), Lists(*guide_, 4 + c);
    }
    Mark("world: joining");
    Use(*near_), near_->SetFloat("uFirst", config_.First), near_->SetFloat("uMaxRay", config_.MaxRay), near_->SetInt("uDeep", std::getenv("XK") ? std::atoi(std::getenv("XK")) : 1);
    glBindImageTexture(0, nearOut_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    rays(*near_, 0);
    glMemoryBarrier(kBetween), Mark("world: what is near");
    reset_ = false, traced_ = true, aheadNow_ ^= 1, scaleWas_ = frame_.HistoryScale;
    if (std::getenv("XC") && (turn_ % 60 == 0 || std::atoi(std::getenv("XC")) == 2)) { int c[16]; glBindBuffer(GL_SHADER_STORAGE_BUFFER, book_), glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 128, sizeof(c), c); std::printf("## probes %u:", turn_); for (int v : c) std::printf(" %d", v); std::printf("\n"), std::fflush(stdout); const int z[4]{}; glBufferSubData(GL_SHADER_STORAGE_BUFFER, 128 + 48, 16, z); }
    if (!Count) return;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, book_);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 128, sizeof(counts_), &counts_);
}

}  // namespace se::gi
