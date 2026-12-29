#pragma once
// The lab's shaders. A texel is 1 wide, the cube uN; light is one number (grey). A texel's index is
// face * uN * uN + row * uN + column; the box's follow the room's, its faces an eighth of the room's a side.
// What is found for each is the light that arrives (irradiance / pi).

namespace lab {

inline const char* const kCommon = R"(#version 430 core
#define PI 3.14159265
uniform int uN;
// Face: the axis it stands across, its side, the axes of its columns and rows.
// 0 ceiling, 1 floor, 2 left, 3 right, 4 back, 5 front; 6 to 11 the box's, 6 its top and 7 its underside.
const ivec4 kFace[12] = ivec4[12](ivec4(1, 1, 0, 2), ivec4(1, 0, 0, 2), ivec4(0, 0, 2, 1), ivec4(0, 1, 2, 1), ivec4(2, 0, 0, 1), ivec4(2, 1, 0, 1),
                                  ivec4(1, 1, 0, 2), ivec4(1, 0, 0, 2), ivec4(0, 0, 2, 1), ivec4(0, 1, 2, 1), ivec4(2, 0, 0, 1), ivec4(2, 1, 0, 1));
uniform vec3 uBoxLo, uBoxHi;  // the box that stands in the room (none: uBoxLo == uBoxHi)
bool hasBox() { return uBoxHi.x > uBoxLo.x; }
bool dead(int f) { return f == 7 || (f >= 6 && !hasBox()); }  // no light gets there
int  sideOf(int f) { return f < 6 ? uN : uN / 8; }
vec3 faceAxis(int a) { return vec3(a == 0, a == 1, a == 2); }
vec3 faceNormal(int f) { return faceAxis(kFace[f].x) * float(f < 6 ? 1 - 2 * kFace[f].y : 2 * kFace[f].y - 1); }
vec3 facePoint(int f, vec2 at) {  // at: column, row, in texels
    vec3 p = faceAxis(kFace[f].z) * at.x + faceAxis(kFace[f].w) * at.y;
    if (f >= 6) p += uBoxLo;
    p[kFace[f].x] = f < 6 ? float(kFace[f].y * uN) : kFace[f].y == 1 ? uBoxHi[kFace[f].x] : uBoxLo[kFace[f].x];
    return p;
}
// The cells of a grid of k a side on the room's faces, then kb a side on the box's.
int cellId(int f, ivec2 c, int k, int kb) { return f < 6 ? (f * k + c.y) * k + c.x : 6 * k * k + ((f - 6) * kb + c.y) * kb + c.x; }
bool cellAt(int id, int k, int kb, out int f, out ivec2 c) {
    f = 0, c = ivec2(0);
    if (id >= 6 * k * k) {
        id -= 6 * k * k;
        if (id >= 6 * kb * kb) return false;
        k = kb, f = 6;
    }
    f += id / (k * k), c = ivec2(id % k, (id / k) % k);
    return true;
}
int texelId(int f, ivec2 c) { return cellId(f, c, uN, uN / 8); }
// The texels of the ceiling that glow: a square, from its column and row, so many a side.
uniform vec3 uLit;
bool isLit(int id) {
    ivec2 t = ivec2(id % uN, (id / uN) % uN) - ivec2(uLit.xy);
    return id < uN * uN && min(t.x, t.y) >= 0 && max(t.x, t.y) < int(uLit.z);
}
bool hitBox, inBox;  // the last traceCube ended on the box; it began inside it
bool boxHit(vec3 o, vec3 d, out float t) {  // (from inside it: at once)
    t = 0.0;
    if (!hasBox()) return false;
    vec3  safe = mix(d, vec3(1e-9), lessThan(abs(d), vec3(1e-9)));
    vec3  a = (uBoxLo - o) / safe, b = (uBoxHi - o) / safe, lo = min(a, b), hi = max(a, b);
    float near = max(max(lo.x, lo.y), lo.z), far = min(min(hi.x, hi.y), hi.z);
    if (near > far || far < 1e-4) return false;  // (a ray that leaves its face has not met it)
    t = max(near, 0.0);
    return true;
}
// The whole sphere in cells of equal area, 8 * 2^c by 4 * 2^c of them (Split Radiance Cascades).
vec2 sphereAt(vec3 d) { return vec2(fract(atan(d.y, d.x) / (2.0 * PI)), clamp(d.z * 0.5 + 0.5, 0.0, 1.0)); }
vec3 sphereDir(vec2 s) {
    float z = s.y * 2.0 - 1.0, r = sqrt(max(1.0 - z * z, 0.0));
    return vec3(r * cos(2.0 * PI * s.x), r * sin(2.0 * PI * s.x), z);
}
int   sphereCount(int c) { return 32 << (2 * c); }
int   sphereCell(int c, vec3 d) {
    ivec2 g = ivec2(8 << c, 4 << c), i = min(ivec2(sphereAt(d) * vec2(g)), g - 1);
    return i.y * g.x + i.x;
}
vec3  sphereMid(int c, int i) { ivec2 g = ivec2(8 << c, 4 << c); return sphereDir((vec2(i % g.x, i / g.x) + 0.5) / vec2(g)); }

// The balls: centre and radius. How many is a constant that Lab::Use puts here: with none, nothing of them is left.
const int kBalls = 0;
const int kBallLevel = 2;  // each receives light in sphereCount(kBallLevel) cells: as a hit's face, 12 and up, and its sphereAt
uniform vec4 uBall[10];
uniform vec3 uBallLo, uBallHi;  // all of them lie in here
int ballHit(vec3 o, vec3 d, float most, out float t) {  // the first nearer than most, or -1
    int  which = -1;
    vec3 safe = mix(d, vec3(1e-9), lessThan(abs(d), vec3(1e-9))), a = (uBallLo - o) / safe, b = (uBallHi - o) / safe, lo = min(a, b), hi = max(a, b);
    t = most;
    if (max(max(lo.x, lo.y), max(lo.z, 0.0)) >= min(min(hi.x, hi.y), min(hi.z, most))) return -1;
    for (int i = 0; i < kBalls; ++i) {
        vec3  c = o - uBall[i].xyz;
        float e = dot(c, d), q = dot(c, c) - uBall[i].w * uBall[i].w, r = e * e - q;
        if (e >= 0.0 || r <= 0.0) {
            if (q < -1e-3 * uBall[i].w * uBall[i].w) t = 0.0, which = i;  // (it begins inside)
            continue;
        }
        float s = max(-e - sqrt(r), 0.0);
        if (s < t) t = s, which = i;
    }
    return which;
}
bool blocked(vec3 a, vec3 b) {
    vec3  d = b - a;
    float l = length(d), t;
    if (boxHit(a, d / max(l, 1e-9), t) && t < l - 1e-4) return true;
    return kBalls > 0 && ballHit(a, d / max(l, 1e-9), l, t) >= 0;
}
float ballsAway(vec3 p) {
    float t = 1e9;
    for (int i = 0; i < kBalls; ++i) t = min(t, max(distance(p, uBall[i].xyz) - uBall[i].w, 0.0));
    return t;
}
// Where a face's texels halved `level` times begin: the room's chain, down to one texel a face, then the box's.
int  chainAt(int level, int f) {
    int n = uN * uN, b = (uN / 8) * (uN / 8), k = sideOf(f) >> level;
    return f < 6 ? 8 * (n - k * k) + f * k * k : 8 * n - 2 + 8 * (b - k * k) + (f - 6) * k * k;
}
int  topsOf(int f) { return findMSB(sideOf(f)); }
// From inside the cube along d: how far to its wall (or the box), which, and where on it.
float traceCube(vec3 p, vec3 d, out int face, out vec2 at) {
    float t = 1e9;
    face = 0;
    for (int f = 0; f < 6; ++f) {
        int   a = kFace[f].x;
        float v = d[a] * float(2 * kFace[f].y - 1);
        if (v <= 1e-7) continue;
        float s = max((float(kFace[f].y * uN) - p[a]) / d[a], 0.0);
        if (s < t) t = s, face = f;
    }
    vec3 h = p + d * t;
    at = clamp(vec2(h[kFace[face].z], h[kFace[face].w]), vec2(0.0), vec2(float(uN)));
    float box;
    hitBox = boxHit(p, d, box) && box < t, inBox = hitBox && box <= 0.0;
    if (kBalls > 0) {
        float near;
        int   b = ballHit(p, d, hitBox ? box : t, near);
        if (b >= 0) {
            hitBox = false, inBox = near <= 0.0, face = 12 + b, at = sphereAt(normalize(p + d * near - uBall[b].xyz));
            return near;
        }
    }
    if (!hitBox) return t;
    vec3 safe = mix(d, vec3(1e-9), lessThan(abs(d), vec3(1e-9))), lo = min((uBoxLo - p) / safe, (uBoxHi - p) / safe);
    int  a = lo.x >= lo.y && lo.x >= lo.z ? 0 : lo.y >= lo.z ? 1 : 2, side = d[a] > 0.0 ? 0 : 1;
    face = 6 + (a == 1 ? 1 - side : (a == 0 ? 2 : 4) + side);
    h  = p + d * box - uBoxLo;
    at = clamp(vec2(h[kFace[face].z], h[kFace[face].w]), vec2(0.0), vec2(float(uN / 8)));
    return box;
}
)";

inline const char* const kBuffers = R"(
layout(local_size_x = 64) in;
// The light that leaves each texel, then that of each face halved, and halved again: mean, least, most.
layout(std430, binding = 0) buffer Leaves  { vec4 leaves[]; };
layout(std430, binding = 1) buffer Arrives { float arrives[]; };
layout(std430, binding = 2) buffer Kept    { float kept[]; };
layout(std430, binding = 7) buffer Cache   { float cache[]; };  // the radiance cache's probes
layout(std430, binding = 8) buffer Bright  { vec4 bright[]; };  // as leaves: the light taken out of it for being far brighter than the rest
uniform float uBright, uBallAlbedo;
uniform int uFrame, uSide;  // uSide: rays a side (uSide * uSide a texel)
// (a row of work groups holds 65535 at the most: the threads are counted along rows)
int  threadId() { return int(gl_GlobalInvocationID.x + gl_GlobalInvocationID.y * gl_NumWorkGroups.x * 64u); }
float ballLight(int f, vec2 at) {  // what a ball gives back, between its cells
    ivec2 k = ivec2(8 << kBallLevel, 4 << kBallLevel);
    vec2  g = at * vec2(k) - 0.5, b = floor(g), w = g - b;
    int   s = 6 * (uN * uN + (uN / 8) * (uN / 8)) + (f - 12) * sphereCount(kBallLevel);
    int   x0 = (int(b.x) + k.x) % k.x, x1 = (int(b.x) + 1) % k.x, y0 = clamp(int(b.y), 0, k.y - 1) * k.x, y1 = clamp(int(b.y) + 1, 0, k.y - 1) * k.x;
    return uBallAlbedo * mix(mix(arrives[s + y0 + x0], arrives[s + y0 + x1], w.x), mix(arrives[s + y1 + x0], arrives[s + y1 + x1], w.x), w.y);
}
float leaveAt(int f, vec2 at) {
    if (inBox) return 0.0;
    if (kBalls > 0 && f >= 12) return ballLight(f, at);
    int   k = sideOf(f);
    ivec2 c = clamp(ivec2(at), ivec2(0), ivec2(k - 1));
    return leaves[chainAt(0, f) + c.y * k + c.x].x;
}
float leaveLevel(int level, int f, vec2 at) {
#ifdef STRESS_MATERIALS
    roomFootprint(f, level, at);
#endif
    int   k = sideOf(f) >> level, s = chainAt(level, f);
    vec2  g = at / float(1 << level) - 0.5, b = floor(g), w = g - b;
    ivec2 lo = clamp(ivec2(b), ivec2(0), ivec2(k - 1)), hi = clamp(ivec2(b) + 1, ivec2(0), ivec2(k - 1));
    float v = mix(mix(leaves[s + lo.y * k + lo.x].x, leaves[s + lo.y * k + hi.x].x, w.x),
                  mix(leaves[s + hi.y * k + lo.x].x, leaves[s + hi.y * k + hi.x].x, w.x), w.y);
    if (uWhole == 1 && uBright > 0.0) v += mix(mix(bright[s + lo.y * k + lo.x].x, bright[s + lo.y * k + hi.x].x, w.x),
                                               mix(bright[s + hi.y * k + lo.x].x, bright[s + hi.y * k + hi.x].x, w.x), w.y);
    return v;
}
// The mean light over what a ray of `solid` angle stands for where it lands, t away.
float leaveWide(int f, vec2 at, vec3 d, float t, float solid) {
    if (inBox) return 0.0;
    if (kBalls > 0 && f >= 12) return ballLight(f, at);
    float width = t * sqrt(solid / max(abs(dot(d, faceNormal(f))), 0.05));
    float l = clamp(log2(max(width, 1.0)), 0.0, float(topsOf(f)));
    int   a = min(int(l), topsOf(f) - 1);
    return mix(leaveLevel(a, f, at), leaveLevel(a + 1, f, at), l - float(a));
}
// The unit square to the half sphere over face f: equal squares each as much of the light that
// falls (Shirley and Chiu), so that the arriving light is the plain mean over the square.
vec3 squareDir(int f, vec2 s) {
    vec2  q = 2.0 * s - 1.0;
    float r = 0.0, a = 0.0;
    if (abs(q.x) > abs(q.y)) r = q.x, a = PI / 4.0 * q.y / q.x;
    else if (q.y != 0.0) r = q.y, a = PI / 2.0 - PI / 4.0 * q.x / q.y;
    vec2 d = r * vec2(cos(a), sin(a));
    return faceAxis(kFace[f].z) * d.x + faceAxis(kFace[f].w) * d.y + faceNormal(f) * sqrt(max(1.0 - r * r, 1e-9));
}
float squareSolid(int from, vec3 d, int k) { return PI / float(k * k) / max(dot(d, faceNormal(from)), 0.05); }

// The radiance cache: probes in the room, one every uCacheStep texels, 32 x 16 directions each.
uniform int uCacheStep;
const int kCacheLevel = 2;
vec2 cacheCell(ivec3 p, int i) {  // the light and how far it comes from
    int m = uN / uCacheStep;
    p = clamp(p, ivec3(0), ivec3(m - 1));
    int a = (((p.z * m + p.y) * m + p.x) * sphereCount(kCacheLevel) + i) * 2;
    return vec2(cache[a], cache[a + 1]);
}
)";

// What leaves each texel: its glow and its share of what arrives. Then level by level of the chain.
inline const char* const kLeave = R"(
uniform int uLevel;
uniform float uGlow, uAlbedo, uBoxAlbedo;
void main() {
    int   id = threadId(), k = uN >> uLevel, f;
    ivec2 at;
    if (!cellAt(id, k, (uN / 8) >> uLevel, f, at)) return;
    if (f >= 6) k = (uN / 8) >> uLevel;
    int to = chainAt(uLevel, f) + at.y * k + at.x;
    if (uLevel == 0) {
        float v = (isLit(id) ? uGlow : 0.0) + (f < 6 ? uAlbedo : uBoxAlbedo) * arrives[id], s = uBright > 0.0 ? min(v, uBright * usualLight()) : v;
        leaves[to] = vec4(s, s, s, 0.0);
        if (uBright > 0.0) bright[to] = vec4(v - s, v - s, v - s, 0.0);
        return;
    }
    int  s = chainAt(uLevel - 1, f) + 4 * k * at.y + 2 * at.x;
    vec4 a = leaves[s], b = leaves[s + 1], d = leaves[s + 2 * k], e = leaves[s + 2 * k + 1];
    leaves[to] = vec4((a.x + b.x + d.x + e.x) / 4.0, min(min(a.y, b.y), min(d.y, e.y)), max(max(a.z, b.z), max(d.z, e.z)), 0.0);
    if (uBright <= 0.0) return;
    a = bright[s], b = bright[s + 1], d = bright[s + 2 * k], e = bright[s + 2 * k + 1];
    bright[to] = vec4((a.x + b.x + d.x + e.x) / 4.0, min(min(a.y, b.y), min(d.y, e.y)), max(max(a.z, b.z), max(d.z, e.z)), 0.0);
}
)";

// The cache's light towards d as seen from p: between the eight probes round p. uParallax 1: each probe
// is asked for the direction in which it sees what p sees along d, by the distances it holds.
inline const char* const kCacheRead = R"(
uniform int uParallax;
float cacheSmooth(ivec3 q, vec3 d) {  // between the four directions round d
    ivec2 grid = ivec2(8 << kCacheLevel, 4 << kCacheLevel);
    vec2  g = sphereAt(d) * vec2(grid) - 0.5, b = floor(g), w = g - b;
    int   x0 = (int(b.x) + grid.x) % grid.x, x1 = (int(b.x) + 1) % grid.x, y0 = clamp(int(b.y), 0, grid.y - 1), y1 = clamp(int(b.y) + 1, 0, grid.y - 1);
    return mix(mix(cacheCell(q, y0 * grid.x + x0).x, cacheCell(q, y0 * grid.x + x1).x, w.x),
               mix(cacheCell(q, y1 * grid.x + x0).x, cacheCell(q, y1 * grid.x + x1).x, w.x), w.y);
}
float cacheAt(vec3 p, vec3 d) {
    vec3  g = p / float(uCacheStep) - 0.5, b = floor(g), w = g - b;
    int   m = uN / uCacheStep;
    float s = 0.0, all8 = 0.0;
    // Clamped corners coincide on walls. Combine their weights before parallax correction.
    ivec3 lo = clamp(ivec3(b), ivec3(0), ivec3(m - 1)), hi = clamp(ivec3(b) + 1, ivec3(0), ivec3(m - 1));
    w = mix(w, vec3(0.0), equal(lo, hi));
    for (int z = lo.z; z <= hi.z; ++z)
    for (int y = lo.y; y <= hi.y; ++y)
    for (int x = lo.x; x <= hi.x; ++x) {
        ivec3 q = ivec3(x, y, z);
        vec3  ww = mix(1.0 - w, w, notEqual(q, lo)), mid = (vec3(q) + 0.5) * float(uCacheStep), to = d;
        if (cacheCell(q, 0).y < 0.0) continue;  // inside the box
        for (int i = 0; i < 2 * uParallax; ++i) {
            vec3 there = mid + to * cacheCell(q, sphereCell(kCacheLevel, to)).y;
            to = normalize(p + d * max(dot(there - p, d), 0.1) - mid);
        }
        s += ww.x * ww.y * ww.z * cacheSmooth(q, to), all8 += ww.x * ww.y * ww.z;
    }
    return all8 > 1e-4 ? s / all8 : 0.0;
}
)";

// The mean light through a square of directions, refined where it counts: a direction whose landing place
// holds very different lights (the chain's least and most) is split in four, up to three times, until what
// it could be wrong by is under `allowed`. from: the face whose half sphere the square maps to, or -1 for
// the whole sphere. uRefine 0: the square's middle ray alone.
// (uRefine, and uPass of the shaders below that say so, are constants that Lab::Use puts before them: a
// pass is a program of its own, and does not hold the stacks and arrays of the others.)
inline const char* const kRefine = R"(
uniform float uSlack, uUsual;  // uUsual: the light a texel of this room receives, all alike
// The error allowed at a texel: a share of its light, and of no less than a tenth of the usual. (From
// its light alone, a room not yet lit allowed none, and everything was split down to single texels.)
float allowedAt(int id) { return uSlack * max(arrives[id], 0.1 * uUsual); }
float rangeWide(int f, vec2 at, vec3 d, float t, float solid) {
    if (inBox || f >= 12) return 0.0;
    float width = t * sqrt(solid / max(abs(dot(d, faceNormal(f))), 0.05));
    int   level = min(int(clamp(log2(max(width, 1.0)), 0.0, float(topsOf(f)))), topsOf(f) - 1) + 1, k = sideOf(f) >> level, s = chainAt(level, f);
    vec2  g = at / float(1 << level) - 0.5;
    ivec2 lo = clamp(ivec2(floor(g)), ivec2(0), ivec2(k - 1)), hi = clamp(ivec2(floor(g)) + 1, ivec2(0), ivec2(k - 1));
    vec4  a = leaves[s + lo.y * k + lo.x], b = leaves[s + lo.y * k + hi.x], c = leaves[s + hi.y * k + lo.x], e = leaves[s + hi.y * k + hi.x];
    return max(max(a.z, b.z), max(c.z, e.z)) - min(min(a.y, b.y), min(c.y, e.y));
}
float cellLight(vec3 p, int from, vec2 lo, vec2 size, float allowed) {
    vec3  stack[16];  // corner, and its side as a share of the square's
    int   top = 0;
    float sum = 0.0;
    stack[top++] = vec3(lo, 1.0);
    while (top > 0) {
        vec3  e = stack[--top];
        vec2  sz = size * e.z;
        vec3  d = from < 0 ? sphereDir(e.xy + 0.5 * sz) : squareDir(from, e.xy + 0.5 * sz);
        float solid = from < 0 ? 4.0 * PI * sz.x * sz.y : PI * sz.x * sz.y / max(dot(d, faceNormal(from)), 0.05);
        int   hit;
        vec2  at;
        float t = traceCube(p, d, hit, at);
        if (uRefine == 1 && e.z > 0.2 && e.z * e.z * rangeWide(hit, at, d, t, solid) > allowed) {
            for (int i = 0; i < 4; ++i) stack[top++] = vec3(e.xy + 0.5 * sz * vec2(i & 1, i >> 1), 0.5 * e.z);
            continue;
        }
        sum += e.z * e.z * leaveWide(hit, at, d, t, solid);
    }
    return sum;
}
)";

// Rays at random: a probe a block of 2 x 2 texels, from one of its texels; one block in 4 an update,
// the mean of its last 4 turns. uPass 1: each texel between the four blocks round it.
inline const char* const kRandom = R"(
uniform int uPass;
uint seed;
float rnd() {
    seed = seed * 747796405u + 2891336453u;
    uint w = ((seed >> ((seed >> 28u) + 4u)) ^ seed) * 277803737u;
    return float((w >> 22u) ^ w) / 4294967296.0;
}
void main() {
    int   id = threadId(), h = uN / 2, f;
    ivec2 cell;
    if (uPass == 0) {
        if (!cellAt(id, h, h / 8, f, cell) || dead(f)) return;
        int r = cell.y, c = cell.x;
        if (((r & 1) * 2 + (c & 1) + uFrame) % 4 != 0) return;
        seed = uint(id) * 1640531527u + uint(uFrame) * 2654435769u;
        rnd();
        float aside = floor(rnd() * 2.0), along = floor(rnd() * 2.0);
        vec3  p = facePoint(f, vec2(2 * c, 2 * r) + 0.5 + vec2(aside, along));
        float sum = 0.0;
        for (int i = 0; i < uSide * uSide; ++i) {
            float a = rnd(), b = rnd();
            vec3  d = squareDir(f, (vec2(i % uSide, i / uSide) + vec2(a, b)) / float(uSide));
            int   hit;
            vec2  at;
            traceCube(p, d, hit, at);
            sum += leaveAt(hit, at);
        }
        float had = min(kept[2 * id + 1], 3.0);
        kept[2 * id]     = mix(kept[2 * id], sum / float(uSide * uSide), 1.0 / (had + 1.0));
        kept[2 * id + 1] = had + 1.0;
        return;
    }
    if (!cellAt(id, uN, uN / 8, f, cell)) return;
    int   s = cellId(f, ivec2(0), h, h / 8);
    if (f >= 6) h /= 8;
    vec2  g = (vec2(cell) + 0.5) / 2.0 - 0.5, b = floor(g), w = g - b;
    ivec2 lo = clamp(ivec2(b), ivec2(0), ivec2(h - 1)), hi = clamp(ivec2(b) + 1, ivec2(0), ivec2(h - 1));
    arrives[id] = mix(mix(kept[2 * (s + lo.y * h + lo.x)], kept[2 * (s + lo.y * h + hi.x)], w.x),
                      mix(kept[2 * (s + hi.y * h + lo.x)], kept[2 * (s + hi.y * h + hi.x)], w.x), w.y);
}
)";

// The same rays each time, uSide * uSide a texel. uWide 1: each reads all that it covers where it lands
// (as Lumen reads its surface cache), 0: the one texel it meets.
// uPass 0 fills the radiance cache (Lumen's world probes: every direction of every probe, each time);
// uHand > 0: a ray that goes further than that takes the cache's light instead of the wall's.
inline const char* const kFixed = R"(
uniform int uWide;
uniform float uHand;
void main() {
    int id = threadId();
    if (uPass == 0) {
        int m = uN / uCacheStep, dirs = sphereCount(kCacheLevel);
        if (id >= m * m * m * dirs) return;
        int   probe = id / dirs, hit;
        vec3  p = (vec3(probe % m, (probe / m) % m, probe / (m * m)) + 0.5) * float(uCacheStep), d = sphereMid(kCacheLevel, id % dirs);
        vec2  at;
        float t = traceCube(p, d, hit, at);
        ivec2 grid = ivec2(8 << kCacheLevel, 4 << kCacheLevel);
        // (a direction of the cache is about 1 / 128 of what a texel receives)
        if (uRefine == 0) cache[2 * id] = leaveWide(hit, at, d, t, 4.0 * PI / float(dirs));
        else cache[2 * id] = cellLight(p, -1, vec2((id % dirs) % grid.x, (id % dirs) / grid.x) / vec2(grid), 1.0 / vec2(grid), 128.0 * uSlack * uUsual);
        cache[2 * id + 1] = t;
        // A probe inside the box sees nothing: it is marked, and left out where the cache is read.
        if (hasBox() && all(greaterThan(p, uBoxLo + 1e-3)) && all(lessThan(p, uBoxHi - 1e-3))) cache[2 * id] = 0.0, cache[2 * id + 1] = -1.0;
        if (kBalls > 0 && ballsAway(p) <= 0.0) cache[2 * id] = 0.0, cache[2 * id + 1] = -1.0;
        return;
    }
    int   f;
    ivec2 texel;
    if (!cellAt(id, uN, uN / 8, f, texel) || dead(f)) return;
    vec3  p = facePoint(f, vec2(texel) + 0.5);
    float sum = 0.0;
    for (int i = 0; i < uSide * uSide; ++i) {
        vec3  d = squareDir(f, (vec2(i % uSide, i / uSide) + 0.5) / float(uSide));
        int   hit;
        vec2  at;
        float t = traceCube(p, d, hit, at);
        if (uHand > 0.0 && t > uHand) sum += cacheAt(p, d);
        else sum += uWide == 1 ? leaveWide(hit, at, d, t, squareSolid(f, d, uSide)) : leaveAt(hit, at);
    }
    arrives[id] = sum / float(uSide * uSide);
}
)";

// Radiance cascades on the walls, fed as Split Radiance Cascades are (Freeman, Sannikov, Pitt-Francis
// 2026): a ray from the surface, and where it lands decides the cascade that takes its light.
// Cascade 0 has a probe every uGap texels, so that the room's size does not set how many there are.
// Cascade c: a probe a block of 2^c of those, (4 * 2^c)^2 directions over the half sphere its wall faces
// (each as much of the light that falls), the stretch of distance up to kT0 * uGap * 4^c.
//   uPass 0: 16 rays from each probe, always the same: one in each of its cascade 0 directions, in the
//            part of it that the probe's place in the last cascade's block chooses, so that every
//            direction of every probe of every cascade has exactly one ray. They leave from 16 places
//            spread over the probe's texels.
//   uPass 1: cascade uLevel, from the last down: what it met, plus, where the ray passed, what the four
//            probes round it of the next cascade hold. uFar 1: the last cascade ends at its stretch
//            and takes the rest from the radiance cache. Each four directions that make one of the
//            cascade below are left as their mean too: it reads one value a probe, not four.
//   uPass 2: each probe, the mean of its cascade 0 directions.
//   uPass 3: the light of the grid of uStep texels, between the four cells round it of the next coarser.
//   uPass 4: that grid's cells near another surface, 64 rays each: what a ray meets within the first
//            stretch is taken from there, and the rest from the probes. Shadows smaller than a probe.
//   uPass 5: the lights (uBright), each texel.
// An octree over the surfaces, a quadtree on each face: a cell is split in four where another surface is
// nearer than kNear of its children's side, from the probes' grid down to one texel. The GPU makes the list
// of each level's cells and the size of its dispatch.
// The box is smaller than the last cascade's block may be: it has uBoxProbes probes a side, however close.
inline const char* const kSplit = R"(
layout(std430, binding = 5) buffer Todo { uint todo[]; };  // each level's dispatch (x, y, z) and count, then the lists
uniform int uLevel, uCascades, uFar, uGap, uBoxProbes, uStep, uContact;
#ifdef LIVE_SPLIT
uniform float kT0, kNear;
uniform int contactGrid, uProbeGrid;
#else
const int contactGrid = 2;
const float kT0 = 1.5958;  // (a direction holds: its light, or -1 the ray passed, or -2 no ray)
const float kNear = 3.0;
#endif
int dirs(int c) { return 16 << (2 * c); }
int probes() { return uN / uGap; }  // a side of a face, of cascade 0
int allProbes() { return 6 * (probes() * probes() + uBoxProbes * uBoxProbes); }
int block() { return allProbes() * 16; }
int means(int c) { return uCascades * block() + c * (block() / 4); }  // where the means of cascade c begin
int lights() { return means(uCascades); }                            // what each probe receives
int nears() { return lights() + allProbes(); }                       // and which of its rays ended in the first stretch, a bit each
float gapOf(int f) { return f < 6 ? float(uGap) : float(uN / 8) / float(uBoxProbes); }
int rev(int o, int n) { int s = 0; for (int b = 0; b < n; ++b) s |= ((o >> b) & 1) << (n - 1 - b); return s; }
// The grids between the probes' and the texels', of 2, 4, ... uGap / 2 texels a cell.
int cells(int s) { return 6 * ((uN / s) * (uN / s) + (uN / 8 / s) * (uN / 8 / s)); }
int gridAt(int s) { int a = nears() + allProbes(); for (int u = 2; u < s; u *= 2) a += cells(u); return a; }
int listAt(int s) { int a = 32; for (int u = 1; u < s; u *= 2) a += cells(u); return a; }
// How far the nearest other surface is.
float nearest(int f, vec3 p) {
    float t = 1e9;
    for (int a = 0; a < 3; ++a) if (f >= 6 || a != kFace[f].x) t = min(t, min(p[a], float(uN) - p[a]));
#ifdef STRESS_MATERIALS
    t = min(t, panelDistance(p));
#endif
    if (kBalls > 0) t = min(t, ballsAway(p));
    return f < 6 && hasBox() ? min(t, length(max(max(uBoxLo - p, p - uBoxHi), 0.0))) : t;
}
void ask(int s, int f, ivec2 c) {  // for a cell of the grid of s texels, if it is near something
    if (dead(f) || nearest(f, facePoint(f, (vec2(c) + 0.5) * float(s))) >= kNear * float(s)) return;
    int  l = 4 * findMSB(s);
    uint n = atomicAdd(todo[l + 3], 1u);
    atomicMax(todo[l], n / 64u + 1u);
    todo[listAt(s) + int(n)] = uint(cellId(f, c, uN / s, uN / 8 / s));
}
// The four probes round a place on a face, and the share of each.
void around(int f, vec2 at, out int probe[4], out float share[4]) {
    int  M = f < 6 ? probes() : uBoxProbes;
    vec2 g = at / gapOf(f) - 0.5, b = floor(g), w = g - b;
    for (int i = 0; i < 4; ++i) {
        ivec2 o = ivec2(i & 1, i >> 1);
        ivec2 q = clamp(ivec2(b) + o, ivec2(0), ivec2(M - 1));
        probe[i] = cellId(f, q, probes(), uBoxProbes);
        share[i] = (o.x == 1 ? w.x : 1.0 - w.x) * (o.y == 1 ? w.y : 1.0 - w.y);
#ifdef WORLD_PROBES
        if (separated(f, at, (vec2(q) + 0.5) * gapOf(f))) share[i] = 0.0;
#else
        // Reject far light across an occluder. Offset both ends off the receiving face to avoid self-intersection.
        if (uPass == 4 && share[i] > 0.0 && (hasBox() || kBalls > 0)) {
            vec3 bias = faceNormal(f) * 0.001;
            if (blocked(facePoint(f, at) + bias, facePoint(f, (vec2(q) + 0.5) * gapOf(f)) + bias)) share[i] = 0.0;
        }
#endif
    }
}
void main() {
    int   id = threadId(), top = uCascades - 1, M0 = probes(), MB = uBoxProbes, f;
    ivec2 own;
    if (uPass == 0) {
        if (!cellAt(id, M0, MB, f, own)) return;
        int   S = 1 << top, met = 0;
        float gap = gapOf(f);
        ivec2 o = own & (S - 1);
        int   texel = texelId(f, ivec2((vec2(own) + 0.5) * gap));
        for (int r = 0; r < 16; ++r) {
            ivec2 cell = ivec2(r % 4, r / 4);
            ivec2 sub = ivec2(rev(o.x, top), rev(o.y, top)) ^ (ivec2(cell.x * 7 + cell.y * 3, cell.x * 5 + cell.y * 11 + 1) & (S - 1));
            ivec2 fine = cell * S + sub;
#ifdef LIVE_SPLIT
            if (uProbeGrid > 1) {
                // Integrate subrays inside the same finest directional bin. Keep the existing cascade slots and masks.
                int origin = (r * 5 + id * 7) & 15;
                vec2 sampleAt = (vec2(own) + (vec2(origin % 4, origin / 4) + 0.5) / 4.0) * gap;
                vec3 p = facePoint(f, sampleAt);
                int count = uProbeGrid * uProbeGrid;
                float nearestHit = 1e9;
                vec4 energy = vec4(0.0);
                bool invalid = dead(f);
                for (int j = 0; j < count && !invalid; ++j) {
                    vec2 offset = (vec2(j % uProbeGrid, j / uProbeGrid) + 0.5) / float(uProbeGrid);
                    vec3 d = squareDir(f, (vec2(fine) + offset) / float(4 * S));
                    int hit;
                    vec2 at;
                    float t = traceCube(p, d, hit, at);
                    if (inBox) { invalid = true; break; }
                    int panel = panelHit(p, d, t);
                    nearestHit = min(nearestHit, t);
                    if (panel >= 0) energy += vec4(panelLight(panel, p + t * d));
                    else {
                        for (int c = 0; c <= top; ++c)
                            energy[c] += leaveWide(hit, at, d, t, squareSolid(f, d, 4 << c));
                    }
                }
                if (!invalid && nearestHit <= kT0 * float(uGap)) met |= 1 << r;
                for (int c = 0; c <= top; ++c) {
                    ivec2 w = fine >> (top - c);
                    int a = c * block() + cellId(f, own >> c, M0 >> c, MB >> c) * dirs(c) + w.y * (4 << c) + w.x;
                    bool hidden = invalid || separated(f, sampleAt, (vec2(own >> c) + 0.5) * gap * float(1 << c));
                    // A mixed bin contains complete rays. Borrow parent light only when every subray passed.
                    bool passed = c < top && nearestHit > kT0 * float(uGap) * float(1 << (2 * c));
                    kept[a] = hidden ? -2.0 : passed ? -1.0 : energy[c] / float(count);
                }
                continue;
            }
#endif
            vec3  d = squareDir(f, (vec2(fine) + 0.5) / float(4 * S));
            int   from = (r * 5 + id * 7) & 15;
            vec3  p = facePoint(f, (vec2(own) + (vec2(from % 4, from / 4) + 0.5) / 4.0) * gap);
            int   hit;
            vec2  at;
            float t = traceCube(p, d, hit, at);
#ifdef WORLD_PROBES
            vec2 sampleAt = (vec2(own) + (vec2(from % 4, from / 4) + 0.5) / 4.0) * gap;
#ifdef STRESS_MATERIALS
            int panel = panelHit(p, d, t);
#else
            bool meshHit = uTriangles > 0 && meshDistance(p, d, t) < t;
#endif
#endif
            // A ray that begins under the box says nothing of what the probes' other texels see: its
            // direction stays empty, and is left out where the cascades are joined.
            bool  none = inBox || dead(f);
            if (!none && t <= kT0 * float(uGap)) met |= 1 << r;
            for (int c = 0; c <= top; ++c) {
                int   side = 4 << c;
                ivec2 w = fine >> (top - c);
                int   a = c * block() + cellId(f, own >> c, M0 >> c, MB >> c) * dirs(c) + w.y * side + w.x;
                // Every cascade whose stretch the ray ends in has its light, not the first alone: a direction
                // left empty there took the light from the texels beside it whose own rays went further.
                if (none) kept[a] = -2.0;
#ifdef STRESS_MATERIALS
                else if (separated(f, sampleAt, (vec2(own >> c) + 0.5) * gap * float(1 << c))) kept[a] = -2.0;
                else if (panel >= 0 && (c == top || t <= kT0 * float(uGap) * float(1 << (2 * c))))
                    kept[a] = panelLight(panel, p + t * d);
#elif defined(WORLD_PROBES)
                else if (meshHit || separated(f, sampleAt, (vec2(own >> c) + 0.5) * gap * float(1 << c))) kept[a] = 0.0;
                else if (uTriangles > 0 && ((c == top && uValid == 0) || t <= kT0 * float(uGap) * float(1 << (2 * c)))) kept[a] = leaveAt(hit, at);
                else if (uValid > 0 && c == top && t > kT0 * float(uGap) * float(1 << (2 * c))) {
                    float v = worldLight(p + faceNormal(f) * 0.001, p + t * d, hit);
                    kept[a] = v >= 0.0 ? v : uTriangles > 0 ? leaveAt(hit, at) : leaveWide(hit, at, d, t, squareSolid(f, d, side));
                }
#endif
                else if (t <= kT0 * float(uGap) * exp2(2.0 * float(c)) || (c == top && uFar == 0)) {
                    if (uRefine == 1) kept[a] = cellLight(p, f, vec2(w) / float(side), vec2(1.0 / float(side)), allowedAt(texel) * float(side * side));
                    else kept[a] = leaveWide(hit, at, d, t, squareSolid(f, d, side));  // (the one ray serves every cascade)
                } else kept[a] = -1.0;
            }
        }
        kept[nears() + id] = float(met);
        return;
    }
    if (uPass == 2) {
        if (id >= allProbes()) return;
        float sum = 0.0, all = 0.0;
        for (int i = 0; i < 16; ++i) {
            float v = kept[id * 16 + i];
            if (v >= 0.0) sum += v, all += 1.0;
        }
        kept[lights() + id] = all > 0.0 ? sum / all : -1.0;  // (-1: it is all under the box)
        return;
    }
    if (uPass == 3) {
        if (!cellAt(id, uN / uStep, uN / 8 / uStep, f, own)) return;
        bool  first = 2 * uStep >= uGap;  // the next coarser grid is the probes'
        int   s = 2 * uStep, start = first ? 0 : gridAt(s), probe[4];
        float share[4], sum = 0.0, all = 0.0;
        if (first) around(f, (vec2(own) + 0.5) * float(uStep), probe, share);
        vec2  g = (vec2(own) + 0.5) * 0.5 - 0.5, b = floor(g), w = g - b;
        for (int i = 0; i < 4; ++i) {
            float v;
            if (first) v = kept[lights() + probe[i]];
            else {
                ivec2 o = ivec2(i & 1, i >> 1), q = clamp(ivec2(b) + o, ivec2(0), ivec2(sideOf(f) / s - 1));
                share[i] = (o.x == 1 ? w.x : 1.0 - w.x) * (o.y == 1 ? w.y : 1.0 - w.y);
#ifdef WORLD_PROBES
                if (separated(f, (vec2(own) + 0.5) * float(uStep), (vec2(q) + 0.5) * float(s))) share[i] = 0.0;
#endif
                v = kept[start + cellId(f, q, uN / s, uN / 8 / s)];
            }
            if (v >= 0.0) sum += share[i] * v, all += share[i];
        }
        float v = all > 1e-4 ? sum / all : -1.0;
        if (uStep == 1) arrives[id] = max(v, 0.0);
        else kept[gridAt(uStep) + id] = v;
        if (uContact == 1 && first && uGap > 1) ask(uStep, f, own);
        return;
    }
)" R"(
    if (uPass == 4) {
        if (uint(id) >= todo[4 * findMSB(uStep) + 3]) return;
        id = int(todo[listAt(uStep) + id]);
        if (!cellAt(id, uN / uStep, uN / 8 / uStep, f, own)) return;
        vec2  mid = (vec2(own) + 0.5) * float(uStep);
        vec3  p = facePoint(f, mid);
        float reach = kT0 * float(uGap), share[4], sum = 0.0;
        int probe[4], mask[4];
        around(f, mid, probe, share);
        for (int i = 0; i < 4; ++i) mask[i] = int(kept[nears() + probe[i]]);
        // Only skip a trace when the entire near segment is inside the room and clear of all objects.
        float margin = reach + 0.001;
        vec3 delta = max(max(uBoxLo - p, p - uBoxHi), vec3(0.0));
        bool clearObjects = (!hasBox() || dot(delta, delta) > margin * margin) && (kBalls == 0 || ballsAway(p) > margin);
#ifdef STRESS_MATERIALS
        clearObjects = clearObjects && panelDistance(p) > margin;
#elif defined(WORLD_PROBES)
        clearObjects = clearObjects && uTriangles == 0;
#endif
        bool under = false;
        // Each coarse direction owns an equal-area subgrid. Keep the same angular weights at every quality.
        int side = 4 * contactGrid;
        for (int r = 0; r < 16 && !under; ++r) {
            float past = 0.0, a = 0.0, anyLight = 0.0, b = 0.0;
            for (int i = 0; i < 4; ++i) {
                float v = kept[probe[i] * 16 + r];
                if (v < 0.0) continue;
                anyLight += share[i] * v, b += share[i];
                if ((mask[i] & (1 << r)) == 0) past += share[i] * v, a += share[i];
            }
            bool missing = b <= 1e-4;
            float beyond = a > 1e-4 ? past / a : missing ? 0.0 : anyLight / b;
            ivec2 corner = contactGrid * ivec2(r & 3, r >> 2);
            for (int j = 0; j < contactGrid * contactGrid; ++j) {
                ivec2 way = corner + ivec2(j % contactGrid, j / contactGrid);
                vec3 d = squareDir(f, (vec2(way) + 0.5) / float(side));
                vec3 end = p + d * margin;
                if (!missing && clearObjects && all(greaterThan(end, vec3(0.0))) && all(lessThan(end, vec3(float(uN))))) {
                    sum += beyond;
                    continue;
                }
                int hit;
                vec2 at;
                float t = traceCube(p, d, hit, at);
                if (inBox) { under = true; break; }
#ifdef STRESS_MATERIALS
                int panel = panelHit(p, d, t);
                if (panel >= 0) {
                    float local = panelLight(panel, p + d * t);
                    sum += missing ? local : mix(local, beyond, smoothstep(0.6 * reach, reach, t));
                    continue;
                }
#elif defined(WORLD_PROBES)
                if (uTriangles > 0) {
                    if (meshDistance(p, d, t) >= t) sum += leaveAt(hit, at);
                    continue;
                }
#endif
                // With no visible probe, the full ray is the only valid estimate, even beyond the contact range.
                if (missing) sum += leaveWide(hit, at, d, t, squareSolid(f, d, side));
                else if (t >= reach) sum += beyond;
                else sum += mix(beyond, leaveWide(hit, at, d, t, squareSolid(f, d, side)), 1.0 - smoothstep(0.6 * reach, reach, t));
            }
        }
        sum /= float(side * side);
        int   to = uStep == 1 ? id : gridAt(uStep) + id;
        float had = uStep == 1 ? arrives[id] : kept[to], k = 1.0 - smoothstep(0.6, 1.0, nearest(f, p) / (kNear * float(uStep)));
        float v = had < 0.0 ? sum : mix(had, sum, k);
        if (under) v = uStep == 1 ? 0.0 : -1.0;  // (it lights nothing, nor the cells beside it)
        if (uStep == 1) { arrives[to] = v; return; }
        kept[to] = v;
        for (int i = 0; i < 4; ++i) ask(uStep / 2, f, 2 * own + ivec2(i & 1, i >> 1));
        return;
    }
    if (uPass == 5) {
        if (id >= cells(1)) return;
        int used;
        arrives[id] += patchGather(id, 1, used);
        return;
    }
    // (a thread takes the four directions that make one of the cascade below)
    if (id >= block() / 4) return;
    int   c = uLevel, probe = id / (dirs(c) / 4), four = id % (dirs(c) / 4), gx = 4 << c, parents[4];
    ivec2 q;
    if (!cellAt(probe, M0 >> c, MB >> c, f, q)) return;
    int   M = max((f < 6 ? M0 : MB) >> (c + 1), 1);
    ivec2 base = (q - 1) >> 1;
    vec2  near = mix(vec2(0.25), vec2(0.75), vec2(q & 1));  // the share of the lower parent (an odd cell's own)
    float share[4], whole = 0.0, some = 0.0;
    for (int i = 0; i < 4 && c < top; ++i) {
        ivec2 o = ivec2(i & 1, i >> 1), pc = clamp(base + o, ivec2(0), ivec2(M - 1));
        share[i]   = (o.x == 1 ? 1.0 - near.x : near.x) * (o.y == 1 ? 1.0 - near.y : near.y);
#ifdef WORLD_PROBES
        float spacing = gapOf(f) * float(1 << c);
        if (separated(f, (vec2(q) + 0.5) * spacing, (vec2(pc) + 0.5) * (2.0 * spacing))) share[i] = 0.0;
#endif
        parents[i] = means(c + 1) + cellId(f, pc, M0 >> (c + 1), MB >> (c + 1)) * dirs(c);
    }
    for (int j = 0; j < 4; ++j) {
        ivec2 way = 2 * ivec2(four % (gx / 2), four / (gx / 2)) + ivec2(j & 1, j >> 1);
        int   a = c * block() + probe * dirs(c) + way.y * gx + way.x;
        float v = kept[a], far = 0.0;
        if (v < -1.5) continue;  // no ray
        if (v < 0.0) {
            if (c < top) {
                float all = 0.0;
                for (int i = 0; i < 4; ++i) {
                    float u = kept[parents[i] + way.y * gx + way.x];
                    if (u >= 0.0) far += share[i] * u, all += share[i];
                }
                far = all > 0.0 ? far / all : 0.0;
            } else if (uFar == 1) {
                vec3 p = facePoint(f, (vec2(q) + 0.5) * gapOf(f) * float(1 << c));
                // (one reading where the cache's directions are no finer than this cascade's, four where they are)
                int taps = 32 * gx * gx > 2 * sphereCount(kCacheLevel) ? 1 : 4;
                for (int k = 0; k < taps; ++k) far += cacheAt(p, squareDir(f, (vec2(way) + (taps == 1 ? vec2(0.5) : 0.25 + 0.5 * vec2(k & 1, k >> 1))) / float(gx))) / float(taps);
            }
            v = far;
            if (c == 0) kept[a] = v;  // Only gathering and contact read individual merged directions.
        }
        whole += v, some += 1.0;
    }
    if (c > 0) kept[means(c) + id] = some > 0.0 ? whole / some : -2.0;
}
)";

// Hierarchical radiosity (Hanrahan 1991), no rays: a texel takes each other face as one patch that
// sends its mean light, by the exact share of its view the patch fills (Lambert), and splits it in four
// where the patch is uneven enough to be wrong by more than uSlack of what the texel receives. The
// share of a patch that is close is the mean over 2 x 2 points of the texel.
// which 0: all the light that leaves the walls. 1: only what is brighter than uBright times the usual
// (the lights), which rays find badly: the rest is then left to them.
inline const char* const kPatchGather = R"(
float usualLight() {  // what a wall gives off, all walls alike, as the last update left it
    float v = 0.0;
    for (int g = 0; g < 6; ++g) v += (leaves[chainAt(topsOf(g), g)].x + bright[chainAt(topsOf(g), g)].x) / 6.0;
    return max(v, 0.25 * uUsual);
}
float arc(vec3 a, vec3 b, vec3 n) {
    vec3  x = cross(a, b);
    float l = length(x);
    return l > 1e-9 ? atan(l, dot(a, b)) * dot(x, n) / l : 0.0;
}
float fills(vec3 p, vec3 n, vec3 c[4]) {
    vec3  v[4] = vec3[4](c[0] - p, c[1] - p, c[2] - p, c[3] - p), first = vec3(0.0), last = vec3(0.0);
    vec4  h = vec4(dot(v[0], n), dot(v[1], n), dot(v[2], n), dot(v[3], n));
    float sum = 0.0;
    if (all(greaterThanEqual(h, vec4(-1e-3)))) {
        for (int i = 0; i < 4; ++i) sum += arc(v[i], v[(i + 1) & 3], n);
        return abs(sum) / (2.0 * PI);
    }
    // (a side of the box looks along the walls: the part of a patch behind it is cut off)
    bool begun = false;
    for (int i = 0; i < 4; ++i) {
        int j = (i + 1) & 3;
        if (h[i] >= 0.0) {
            if (begun) sum += arc(last, v[i], n); else first = v[i], begun = true;
            last = v[i];
        }
        if ((h[i] >= 0.0) != (h[j] >= 0.0)) {
            vec3 x = mix(v[i], v[j], h[i] / (h[i] - h[j]));
            if (begun) sum += arc(last, x, n); else first = x, begun = true;
            last = x;
        }
    }
    return begun ? abs(sum + arc(last, first, n)) / (2.0 * PI) : 0.0;
}
float patchGather(int id, int which, out int used) {
    int   f, top = 0;
    ivec2 texel;
    used = 0;
    if (!cellAt(id, uN, uN / 8, f, texel) || dead(f)) return 0.0;
    vec2  own = vec2(texel) + 0.5;
    vec3  p = facePoint(f, own), n = faceNormal(f);
    float slack = allowedAt(id), sum = 0.0;
    ivec4 stack[48];  // level, face, column, row
    for (int g = 0; g < (f < 6 ? 12 : 6); ++g) if (g != f && !dead(g)) stack[top++] = ivec4(topsOf(g), g, 0, 0);
    while (top > 0) {
        ivec4 e = stack[--top];
        int   k = sideOf(e.y) >> e.x, i = chainAt(e.x, e.y) + e.w * k + e.z;
        float s = float(1 << e.x);
        vec2  lo = vec2(e.zw) * s;
        vec4  l = which == 0 ? leaves[i] : bright[i];
        if (l.z <= 0.0 || (e.y >= 6 && dot(p - facePoint(e.y, lo), faceNormal(e.y)) <= 0.0)) continue;  // nothing in it, or seen from behind
        vec3  c[4] = vec3[4](facePoint(e.y, lo), facePoint(e.y, lo + vec2(s, 0.0)), facePoint(e.y, lo + s), facePoint(e.y, lo + vec2(0.0, s)));
        vec3  closest = clamp(p, min(c[0], c[2]), max(c[0], c[2]));
        float share = 0.0;
        if (distance(p, closest) < 2.0) {
            for (int j = 0; j < 4; ++j) share += 0.25 * fills(facePoint(f, own + 0.288675 * (vec2(j & 1, j >> 1) * 2.0 - 1.0)), n, c);
        } else share = fills(p, n, c);
        // A patch the box may hide a part of: down to single texels, then the share of it that is seen
        // (2 x 2 points of it from 2 x 2 of the texel).
        vec3  boxMid = 0.5 * (uBoxLo + uBoxHi), mid = 0.5 * (c[0] + c[2]), along = mid - p;
        bool  hides = hasBox() && f < 6 && e.y < 6 && distance(boxMid, p + along * clamp(dot(boxMid - p, along) / dot(along, along), 0.0, 1.0)) < 0.5 * distance(uBoxLo, uBoxHi) + 0.71 * s + 0.71;
        for (int b = 0; b < kBalls && !hides; ++b)
            hides = distance(uBall[b].xyz, p + along * clamp(dot(uBall[b].xyz - p, along) / dot(along, along), 0.0, 1.0)) < uBall[b].w + 0.71 * s + 0.71;
        // What taking a patch as its mean can be wrong by: its share, times how uneven it is, times how large
        // it looks from here (far away, where its light falls inside it hardly matters). The box's shadow
        // across it is looked for at 16 points of it once it looks small.
        float looks = min(s / max(distance(p, closest), 1e-3), 1.0);
        if (e.x > 0 && ((hides && looks > 0.15) || share * (l.z - l.y) * looks > slack)) {
            for (int j = 0; j < 4; ++j) stack[top++] = ivec4(e.x - 1, e.y, 2 * e.z + (j & 1), 2 * e.w + (j >> 1));
            continue;
        }
        if (hides) {
            float seen = 0.0;
            for (int j = 0; j < 16; ++j)
                if (!blocked(facePoint(f, own + 0.25 * (vec2(j & 1, (j >> 1) & 1) * 2.0 - 1.0)), facePoint(e.y, lo + s * (0.25 + 0.5 * vec2((j >> 2) & 1, j >> 3))))) seen += 1.0 / 16.0;
            share *= seen;
        }
        sum += share * l.x;
        ++used;
    }
    return sum;
}
)";

inline const char* const kPatches = R"(
void main() {
    int id = threadId(), used;
    if (id >= 6 * (uN * uN + (uN / 8) * (uN / 8))) return;
    arrives[id] = patchGather(id, 0, used);
    kept[id]    = float(used);
}
)";

// The light that arrives at the balls: 144 rays from each cell, always the same. It reads the balls as the last
// update left them (they are bound as Arrives) and writes the new ones (bound as Kept).
inline const char* const kBallLight = R"(
void main() {
    int id = threadId(), all = sphereCount(kBallLevel);
    if (id >= kBalls * all) return;
    vec4  ball = uBall[id / all];
    vec3  n = sphereMid(kBallLevel, id % all), u = normalize(cross(abs(n.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0), n)), v = cross(n, u);
    vec3  p = ball.xyz + n * ball.w;
    float sum = 0.0;
    for (int i = 0; i < 144; ++i) {
        // (squareDir gives the half sphere over the floor: its y is along the normal)
        vec3  e = squareDir(1, (vec2(i % 12, i / 12) + 0.5) / 12.0), d = u * e.x + v * e.z + n * e.y;
        int   hit;
        vec2  at;
        float t = traceCube(p, d, hit, at);
#ifdef STRESS_MATERIALS
        int panel = panelHit(p, d, t);
        if (panel >= 0) { sum += panelLight(panel, p + d * t); continue; }
#elif defined(WORLD_PROBES)
        if (uTriangles > 0) {
            if (meshDistance(p, d, t) >= t) sum += leaveAt(hit, at);
            continue;
        }
#endif
        sum += leaveWide(hit, at, d, t, PI / 144.0 / max(e.y, 0.05));
    }
#ifdef STRESS_MATERIALS
    sum += 144.0 * directLight(p + n * 0.001, n);
#endif
    kept[6 * (uN * uN + (uN / 8) * (uN / 8)) + id] = sum / 144.0;
}
)";

inline const char* const kShowVert = R"(#version 430 core
out vec2 vAt;
void main() {
    vAt = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(vAt * 2.0 - 1.0, 0.0, 1.0);
}
)";

// The cube unfolded (its texels as flat squares), or seen from outside through the walls that face the eye.
inline const char* const kShowFrag = R"(
layout(std430, binding = 1) readonly buffer Arrives { float arrives[]; };
layout(std430, binding = 3) readonly buffer Exact   { float exact[]; };
layout(std430, binding = 4) readonly buffer Before  { float before[]; };
layout(std430, binding = 6) readonly buffer Wanted  { float wanted[]; };
layout(std430, binding = 9) readonly buffer Green   { float green[]; };   // arrives is the red light, or all three alike
layout(std430, binding = 10) readonly buffer Blue   { float blue[]; };
// What leaves the walls, level by level, and the lights where a method keeps them apart: seen in the balls.
layout(std430, binding = 0) readonly buffer LeavesR  { vec4 leavesR[]; };
layout(std430, binding = 11) readonly buffer LeavesG { vec4 leavesG[]; };
layout(std430, binding = 12) readonly buffer LeavesB { vec4 leavesB[]; };
layout(std430, binding = 8) readonly buffer BrightR  { vec4 brightR[]; };
layout(std430, binding = 13) readonly buffer BrightG { vec4 brightG[]; };
layout(std430, binding = 14) readonly buffer BrightB { vec4 brightB[]; };
in vec2 vAt;
out vec4 oColor;
#ifdef WORLD_MESH
uniform vec4 uCamera;  // Normalized room coordinates and vertical half-angle tangent, zero for orbit.
#endif
uniform int   uSolid, uView;  // uView: 0 the light, 1 its error, 2 its change since the last update
uniform float uGain, uRange, uAspect;
uniform vec2  uTurn;
uniform vec3  uLightColour, uWallColour, uBoxColour;  // the walls': its largest part 1; the box's, to the same scale
uniform int   uHasWanted, uApart;  // uApart 1: the lights are in Bright
uniform vec3  uBallColour;
uniform vec3  uLook;   // how much of the view is shown, and its middle
uniform float uScale;  // the walls' largest part goes into uWallColour as 1: the same for the balls
vec3 toScreen(vec3 c) { return mix(12.92 * c, 1.055 * pow(max(c, vec3(1e-6)), vec3(1.0 / 2.4)) - 0.055, step(0.0031308, c)); }
#ifdef STRESS_MATERIALS
vec3 rgbAt(int i) { return vec3(arrives[i], green[i], blue[i]); }
vec3 filteredLight(ivec4 q, vec2 w) {
    return mix(mix(rgbAt(q.x), rgbAt(q.y), w.x), mix(rgbAt(q.z), rgbAt(q.w), w.x), w.y);
}
vec3 panelRGB(int face, vec3 p) {
    vec2 w;
    ivec4 q = panelTaps(face, p, w);
    return uBounds[2 * (face / 6)].w * filteredLight(q, w);
}
vec3 displayLight(vec3 v) {
    vec3 x = max(v * uGain * uScale * uLightColour, vec3(0.0));
    return toScreen(x / (1.0 + x));
}
#endif
vec3 leaving(int f, int level, vec2 at) {
#ifdef STRESS_MATERIALS
    roomFootprint(f, level, at);
#endif
    int   k = sideOf(f) >> level, s = chainAt(level, f);
    vec2  g = at / float(1 << level) - 0.5, b = floor(g), w = g - b;
    vec3  sum = vec3(0.0);
    for (int i = 0; i < 4; ++i) {
        ivec2 o = ivec2(i & 1, i >> 1), c = clamp(ivec2(b) + o, ivec2(0), ivec2(k - 1));
        int   a = s + c.y * k + c.x;
        vec3  v = vec3(leavesR[a].x, leavesG[a].x, leavesB[a].x);
        if (uApart == 1) v += vec3(brightR[a].x, brightG[a].x, brightB[a].x);
        sum += v * (o.x == 1 ? w.x : 1.0 - w.x) * (o.y == 1 ? w.y : 1.0 - w.y);
    }
    return sum;
}
vec3 atBall(int b, vec3 n) {  // what arrives there
    ivec2 k = ivec2(8 << kBallLevel, 4 << kBallLevel);
    vec2  g = sphereAt(n) * vec2(k) - 0.5, l = floor(g), w = g - l;
    int   s = 6 * (uN * uN + (uN / 8) * (uN / 8)) + b * sphereCount(kBallLevel);
    vec3  sum = vec3(0.0);
    for (int i = 0; i < 4; ++i) {
        ivec2 o = ivec2(i & 1, i >> 1), c = ivec2((int(l.x) + o.x + k.x) % k.x, clamp(int(l.y) + o.y, 0, k.y - 1));
        int   a = s + c.y * k.x + c.x;
        sum += vec3(arrives[a], green[a], blue[a]) * (o.x == 1 ? w.x : 1.0 - w.x) * (o.y == 1 ? w.y : 1.0 - w.y);
    }
    return sum;
}
// A ball as the eye sees it: Lambert under GGX with Smith's shadowing and Schlick's Fresnel. The mirror part is 32
// rays by the normals seen (Heitz 2018), always the same ones, each reading all that it stands for where it lands.
// The first five are plastic (4 % at the front), the rest metal, each five from smooth to rough.
vec3 ballColour(int b, vec3 p, vec3 view) {
    float rough = mix(0.05, 1.0, float(b % 5) / 4.0), a = rough * rough;
    bool  metal = b >= 5;
    vec3  n = normalize(p - uBall[b].xyz), u = normalize(cross(abs(n.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0), n)), v = cross(n, u);
    vec3  f0 = metal ? uBallColour : vec3(0.04), wo = vec3(dot(view, u), dot(view, v), max(dot(view, n), 1e-3)), sum = vec3(0.0);
    vec3  vh = normalize(vec3(a * wo.xy, wo.z)), t1 = vh.z < 0.9999 ? normalize(cross(vec3(0.0, 0.0, 1.0), vh)) : vec3(1.0, 0.0, 0.0), t2 = cross(vh, t1);
    float g1 = 2.0 * wo.z / (wo.z + sqrt(a * a + (1.0 - a * a) * wo.z * wo.z));
    for (int i = 0; i < 32; ++i) {
        float x = (float(i) + 0.5) / 32.0, r = sqrt(x), turn = 2.0 * PI * float(bitfieldReverse(uint(i))) / 4294967296.0, s = 0.5 * (1.0 + vh.z);
        float h1 = r * cos(turn), h2 = mix(sqrt(1.0 - h1 * h1), r * sin(turn), s);
        vec3  nh = h1 * t1 + h2 * t2 + sqrt(max(1.0 - h1 * h1 - h2 * h2, 0.0)) * vh, m = normalize(vec3(a * nh.xy, max(nh.z, 1e-4))), wi = reflect(-wo, m);
        if (wi.z <= 1e-3) continue;
        float c = m.z * m.z * (a * a - 1.0) + 1.0, D = a * a / (PI * c * c), pdf = g1 * D / (4.0 * wo.z);
        float g = 2.0 * wi.z / (wi.z + sqrt(a * a + (1.0 - a * a) * wi.z * wi.z));  // (Smith's for the way in: the way out is in the choice)
        vec3  d = normalize(u * wi.x + v * wi.y + n * wi.z), light;
        int   hit;
        vec2  at;
        float t = traceCube(p, d, hit, at);
#ifdef STRESS_MATERIALS
        int panel = panelHit(p, d, t);
        if (panel >= 0) light = panelRGB(panel, p + d * t);
        else if (hit == 0 && all(greaterThanEqual(at, uLit.xy)) && all(lessThan(at, uLit.xy + uLit.z)))
            light = vec3(uPower / (uLit.z * uLit.z));
        else
#elif defined(WORLD_MESH)
        if (meshDistance(p, d, t) < t) continue;
#endif
        if (hit >= 12) light = uBallColour * atBall(hit - 12, normalize(p + d * t - uBall[hit - 12].xyz));  // (a ball in a ball: as if matt)
        else {
            float width = t * sqrt(1.0 / (32.0 * pdf) / max(abs(dot(d, faceNormal(hit))), 0.05)), l = clamp(log2(max(width, 1.0)), 0.0, float(topsOf(hit)));
            int   e = min(int(l), topsOf(hit) - 1);
            light = mix(leaving(hit, e, at), leaving(hit, e + 1, at), l - float(e));
        }
        sum += light * (f0 + (1.0 - f0) * pow(1.0 - clamp(dot(wo, m), 0.0, 1.0), 5.0)) * g / 32.0;
    }
    if (!metal) sum += uBallColour * atBall(b, n) * (1.0 - (0.04 + 0.96 * pow(1.0 - wo.z, 5.0)));
    return sum;
}
void main() {
    int  f = -1;
    vec2 at = vec2(0.0);
    oColor = vec4(0.13, 0.13, 0.13, 1.0);
    if (uSolid == 0) {
        vec2 q = vAt * vec2(4.0, 3.0) * 1.03 - vec2(4.0, 3.0) * 0.015;
        if (any(lessThan(q, vec2(0.0))) || q.x >= 4.0 || q.y >= 3.0) return;
        ivec2 c = ivec2(q);
        vec2  i = fract(q);
        if (c.y == 1) f = c.x == 0 ? 2 : c.x == 1 ? 4 : c.x == 2 ? 3 : 5;
        else if (c.x == 1) f = c.y == 2 ? 0 : 1;
        if (f < 0) return;
        if (f == 2 || f == 5) i.x = 1.0 - i.x;  // each face turned so that the edges it shares meet
        if (f == 1) i.y = 1.0 - i.y;
        at = i * float(uN);
    } else {
        vec3  mid = vec3(0.5 * float(uN));
        vec3  ahead = -vec3(cos(uTurn.y) * sin(uTurn.x), sin(uTurn.y), cos(uTurn.y) * cos(uTurn.x));
        vec3  right = normalize(cross(ahead, vec3(0.0, 1.0, 0.0))), up = cross(right, ahead);
        vec2  s = (vAt * 2.0 - 1.0) * vec2(uAspect, 1.0) * 0.36 * uLook.x + uLook.yz;
        vec3  eye = mid - ahead * float(uN) * 2.6, d = normalize(ahead + right * s.x + up * s.y);
#ifdef WORLD_MESH
        if (uCamera.w > 0.0) {
            eye = uCamera.xyz * float(uN);
            vec2 offset = (vAt * 2.0 - 1.0) * vec2(uAspect, 1.0) * uCamera.w;
            d = normalize(ahead + right * offset.x + up * offset.y);
        }
#endif
        vec3  a = -eye / d, b = (vec3(float(uN)) - eye) / d, lo = min(a, b), hi = max(a, b);
        float far = min(min(hi.x, hi.y), hi.z);
        if (max(max(lo.x, lo.y), lo.z) >= far) return;
        float t = traceCube(eye, d, f, at);
#ifdef STRESS_MATERIALS
        int panel = panelHit(eye, d, t);
        if (panel >= 0) {
            oColor = vec4(displayLight(panelRGB(panel, eye + d * t)), 1.0);
            return;
        }
        if (kBalls > 0 && f >= 12) {
            oColor = vec4(displayLight(ballColour(f - 12, eye + d * t, -d)), 1.0);
            return;
        }
#elif defined(WORLD_MESH)
        if (meshDistance(eye, d, t) < t) { oColor = vec4(0.0, 0.0, 0.0, 1.0); return; }
#endif
        if (kBalls > 0 && f >= 12) {
            oColor = vec4(uView == 0 ? toScreen(clamp(ballColour(f - 12, eye + d * t, -d) * uLightColour * uScale * uGain, 0.0, 1.0)) : vec3(0.45), 1.0);
            return;
        }
    }
    // (the unfolded floor shows the box's top where it stands)
    if (f == 1 && hasBox() && all(greaterThan(at, uBoxLo.xz)) && all(lessThan(at, uBoxHi.xz))) f = 6, at -= uBoxLo.xz;
    int id = texelId(f, clamp(ivec2(at), ivec2(0), ivec2(sideOf(f) - 1)));
    if (isLit(id)) { oColor = vec4(uView == 0 ? toScreen(uLightColour / max(max(uLightColour.r, uLightColour.g), max(uLightColour.b, 1e-3))) : vec3(1.0, 0.85, 0.2), 1.0); return; }
#ifdef STRESS_MATERIALS
    if (uView == 0 && uSolid == 1) {
        vec2 w;
        int k = sideOf(f);
        int level = 0;
        roomFootprint(f, level, at);
        ivec4 q = taps(texelId(f, ivec2(0)), k, at, w);
        vec3 albedo = (f < 6 ? uWallColour : uBoxColour) / uScale;
        oColor = vec4(displayLight(filteredLight(q, w) * albedo), 1.0);
        return;
    }
#endif
    if (uView == 0) { oColor = vec4(toScreen(clamp(vec3(arrives[id], green[id], blue[id]) * uLightColour * (f < 6 ? uWallColour : uBoxColour) * uGain, 0.0, 1.0)), 1.0); return; }
    if (uView == 1 && uHasWanted == 0) { oColor = vec4(0.45, 0.45, 0.45, 1.0); return; }
    float e = (uView == 1 ? (arrives[id] - wanted[id]) / max(exact[id], 1e-20) : (arrives[id] - before[id]) / max(uHasWanted == 1 ? exact[id] : arrives[id], 1e-20)) / uRange;
    vec3  c = e < 0.0 ? vec3(0.13, 0.40, 0.85) : vec3(0.85, 0.22, 0.12);  // less than it should: blue, more: red
    oColor = vec4(mix(vec3(0.93), c, min(abs(e), 1.0)), 1.0);
}
)";

}  // namespace lab
