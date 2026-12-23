#pragma once
// The shaders of the two rooms. A room's side is 1. Light is kept as what arrives over pi (irradiance / pi), so that a
// matt surface sends back its colour times that. Every shader begins with kRoom, then what it needs of the next three.

namespace room {

inline const char* const kRoom = R"(#version 430 core
#ifndef XMATT
#define XMATT 0
#endif
#ifndef XBOUNCES
#define XBOUNCES 0
#endif
#define PI 3.14159265
const int kBoxes = 12, kBalls = 7, kRoomFaces = 11, kFaces = kRoomFaces + 6 * kBoxes, kPaints = 8;
const int kEmitter = 200;  // the face that a ray to the lamp ends on
layout(std140, binding = 0) uniform Room {
    vec4  uLo[kBoxes], uHi[kBoxes];
    vec4  uBall[kBalls], uBallMat[kBalls];
    vec4  uFaceO[kFaces], uFaceS[kFaces];
    ivec4 uFaceI[kFaces];
    vec4  uPaint[kPaints];
    vec4  uLight, uLightColour;
    ivec4 uCount;  // texels a unit, tiles, frame
    vec4  uGlow[kPaints];  // the light a paint sends by itself
    vec4  uTorch, uTorchWay, uTorchLight;  // where it is held; where it points; how much light, at 1 away in its middle
};
const float kOff = 1e-4;  // rays leave a surface from this far above it

vec3 axisOf(int a) { return vec3(a == 0, a == 1, a == 2); }
vec3 safeInverse(vec3 d) { return 1.0 / mix(d, vec3(1e-9), lessThan(abs(d), vec3(1e-9))); }
int  faceAxis(int f) { return int(uFaceO[f].w) % 3; }
vec3 faceNormal(int f) { return axisOf(faceAxis(f)) * (uFaceO[f].w > 2.5 ? 1.0 : -1.0); }
vec3 facePoint(int f, vec2 at) { int a = faceAxis(f); return uFaceO[f].xyz + axisOf((a + 1) % 3) * at.x + axisOf((a + 2) % 3) * at.y; }
vec2 faceAt(int f, vec3 p) { int a = faceAxis(f); p -= uFaceO[f].xyz; return vec2(p[(a + 1) % 3], p[(a + 2) % 3]); }
bool solid(vec3 p) {  // inside something, or out of the rooms
    if (any(lessThan(p, vec3(0.0))) || any(greaterThan(p, vec3(1.0)))) return true;
    for (int i = 0; i < kBoxes; ++i) if (all(greaterThan(p, uLo[i].xyz)) && all(lessThan(p, uHi[i].xyz))) return true;
    for (int i = 0; i < kBalls; ++i) { vec3 c = p - uBall[i].xyz; if (dot(c, c) < uBall[i].w * uBall[i].w * 0.999) return true; }
    return false;
}
// How far along d (of length 1) the next surface is, and which: a face, kFaces + a ball, or kEmitter.
float trace(vec3 o, vec3 d, out int face) {
    vec3  inv = safeInverse(d), w = max(-o * inv, (1.0 - o) * inv);
    float t = min(w.x, min(w.y, w.z));
    int   box = -1, ball = -1;
    for (int i = 0; i < kBoxes; ++i) {
        vec3  a = (uLo[i].xyz - o) * inv, b = (uHi[i].xyz - o) * inv, n = min(a, b), f = max(a, b);
        float near = max(n.x, max(n.y, n.z)), far = min(f.x, min(f.y, f.z));
        if (near < far && near < t && near > 0.0) t = near, box = i;
    }
    for (int i = 0; i < kBalls; ++i) {
        vec3  c = o - uBall[i].xyz;
        float e = dot(c, d), r = e * e - dot(c, c) + uBall[i].w * uBall[i].w;
        if (e >= 0.0 || r <= 0.0) continue;
        float s = -e - sqrt(r);
        if (s > 0.0 && s < t) t = s, ball = i;
    }
    if (ball >= 0) { face = kFaces + ball; return t; }
    if (box >= 0) {
        vec3 n = min((uLo[box].xyz - o) * inv, (uHi[box].xyz - o) * inv);
        int  a = n.x >= n.y && n.x >= n.z ? 0 : n.y >= n.z ? 1 : 2;
        face = kRoomFaces + 6 * box + 2 * a + (d[a] < 0.0 ? 1 : 0);
        return t;
    }
    vec3 h = o + d * t;
    int  right = h.x > 0.5 ? 1 : 0;
    if (w.y <= w.x && w.y <= w.z) {
        if (d.y > 0.0) face = all(greaterThan(h.xz, uLight.xy)) && all(lessThan(h.xz, uLight.xy + uLight.z)) ? kEmitter : right;
        else face = abs(h.x - 0.5) < 0.01 ? 10 : 2 + right;
    } else if (w.x <= w.z) face = d.x < 0.0 ? 8 : 9;
    else face = (d.z < 0.0 ? 4 : 6) + right;
    return t;
}

// Paints. What a surface is made of at p, over a patch `wide` across (what is finer than that is left out).
float hash(vec2 p) { vec3 q = fract(vec3(p.xyx) * 0.1031); q += dot(q, q.yzx + 33.33); return fract((q.x + q.y) * q.z); }
float noise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + vec2(1, 0)), f.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), f.x), f.y);
}
float keep(float wide, float detail) { return 1.0 - smoothstep(0.35, 1.0, wide / detail); }
vec3 wood(vec2 at, vec2 board, float wide, vec3 colour) {
    float row = floor(at.y / board.y), along = at.x + hash(vec2(row, 7.0)) * board.x, one = floor(along / board.x);
    float tone = hash(vec2(one, row)), across = at.y;
    vec2  g = vec2(along * 3.0 + tone * 31.0, across * 160.0 + tone * 57.0);
    float bend = noise(vec2(along * 9.0, across * 24.0) + tone * 19.0) * 3.0;
    float grain = (noise(g + vec2(0.0, bend)) - 0.5) * keep(wide, 1.0 / 160.0) + 0.6 * (noise(g * vec2(6.0, 3.1) + bend) - 0.5) * keep(wide, 1.0 / 500.0);
    vec2  part = vec2(fract(along / board.x), fract(across / board.y)), edge = min(part, 1.0 - part) * board;
    float gap = 0.0007, size = max(wide, 0.0004);  // the gaps between boards, as much of them as the patch covers
    vec2  c = clamp((gap + 0.5 * size - edge) / size, 0.0, 1.0) * min(gap * 2.0 / size, 1.0);
    vec3  v = colour * (0.78 + 0.44 * tone) * (1.0 + 0.55 * grain);
    return mix(v, colour * 0.12, max(c.x, c.y));
}
void surface(int face, vec3 p, float wide, out vec3 colour, out float rough, out bool metal) {
    metal = false;
    if (face >= kFaces) { vec4 m = uBallMat[face - kFaces]; colour = m.rgb, rough = abs(m.w), metal = m.w < 0.0; if (XMATT > 0) rough = 0.0, metal = false; return; }
    int paint = uFaceI[face].y;
    colour = uPaint[paint].rgb, rough = uPaint[paint].w;
    if (paint == 2) colour = wood(p.xz, vec2(0.42, 0.048), wide, colour);
    else if (paint == 6) colour = wood((faceAxis(face) == 1 ? p.xz : vec2(faceAxis(face) == 0 ? p.z : p.x, p.y)) + 3.7, vec2(9.0, 0.08), wide, colour);
#if XMATT == 1
    rough = 0.0;
#endif
}

// The unit square to the half sphere over z: equal squares each as much of the light that falls (Shirley and Chiu).
vec3 squareDir(vec2 s) {
    vec2  q = 2.0 * s - 1.0;
    float r = 0.0, a = 0.0;
    if (abs(q.x) > abs(q.y)) r = q.x, a = PI / 4.0 * q.y / q.x;
    else if (q.y != 0.0) r = q.y, a = PI / 2.0 - PI / 4.0 * q.x / q.y;
    return vec3(r * cos(a), r * sin(a), sqrt(max(1.0 - r * r, 1e-6)));
}
mat3 frameOf(vec3 n) {
    vec3 u = normalize(cross(abs(n.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0), n));
    return mat3(u, cross(n, u), n);
}
float upsideDown(uint i) { return float(bitfieldReverse(i)) * 2.3283064365386963e-10; }

// GGX: a normal the eye sees (Heitz 2018), from two numbers, in the surface's own frame.
vec3 glowOf(int face) { return face < kFaces ? uGlow[uFaceI[face].y].rgb : vec3(0.0); }

// The torch, a point: what of it arrives at p, over pi, before the surface's own angle; l: the way to it.
vec3 torch(vec3 p, out vec3 l) {
    vec3  to = uTorch.xyz - p;
    float far = length(to);
    l = to / far;
    float c = -dot(l, uTorchWay.xyz), much = max(smoothstep(0.970, 0.992, c), 0.12 * smoothstep(0.866, 0.91, c));  // a core of 10 degrees, a spill of 30
    if (uTorchLight.r + uTorchLight.g + uTorchLight.b <= 0.0 || much <= 0.0) return vec3(0.0);
    int hit;
    return trace(p, l, hit) < far ? vec3(0.0) : uTorchLight.rgb * much / (PI * far * far);
}
vec3 torchOn(vec3 p, vec3 n) { vec3 l, light = dot(uTorch.xyz - p, n) > 0.0 ? torch(p, l) : vec3(0.0); return light == vec3(0.0) ? light : light * dot(l, n); }

vec3 seenNormal(vec3 wo, float a, vec2 x) {
    vec3  vh = normalize(vec3(a * wo.xy, wo.z)), t1 = vh.z < 0.9999 ? normalize(cross(vec3(0.0, 0.0, 1.0), vh)) : vec3(1.0, 0.0, 0.0), t2 = cross(vh, t1);
    float r = sqrt(x.x), turn = 2.0 * PI * x.y, s = 0.5 * (1.0 + vh.z), h1 = r * cos(turn), h2 = mix(sqrt(max(1.0 - h1 * h1, 0.0)), r * sin(turn), s);
    vec3  nh = h1 * t1 + h2 * t2 + sqrt(max(1.0 - h1 * h1 - h2 * h2, 0.0)) * vh;
    return normalize(vec3(a * nh.xy, max(nh.z, 1e-5)));
}
float smith(float c, float a) { return 2.0 * c / (c + sqrt(a * a + (1.0 - a * a) * c * c)); }
float ggx(float c, float a) { float k = c * c * (a * a - 1.0) + 1.0; return a * a / (PI * k * k); }
vec3  fresnel(vec3 f0, float c) { return f0 + (1.0 - f0) * pow(clamp(1.0 - c, 0.0, 1.0), 5.0); }
)";

// The light straight from the lamp, with its shadow, no noise and nothing random. What it would send unhindered is
// exact (Lambert's contour formula). What is hidden of it: the lamp is cut in rows; seen from a point, a box or a ball
// hides one stretch of each row, whose ends are worked out exactly and marked in 32 bits.
inline const char* const kLight = R"(
float arc(vec3 a, vec3 b, vec3 n) {
    vec3  x = cross(a, b);
    float l = length(x);
    return l > 1e-9 ? atan(l, dot(a, b)) * dot(x, n) / l : 0.0;
}
float lampFills(vec3 p, vec3 n) {  // the share of what p sees, each way by its cosine, that the lamp fills
    float h = 1.0 - p.y;
    vec2  a = uLight.xy - p.xz, b = a + uLight.z;
    vec3  v[4] = vec3[4](vec3(a.x, h, a.y), vec3(b.x, h, a.y), vec3(b.x, h, b.y), vec3(a.x, h, b.y));
    vec4  k = vec4(dot(v[0], n), dot(v[1], n), dot(v[2], n), dot(v[3], n));
    if (h <= 1e-3 || all(lessThanEqual(k, vec4(0.0)))) return 0.0;
    float sum = 0.0;
    if (all(greaterThanEqual(k, vec4(0.0)))) {
        for (int i = 0; i < 4; ++i) sum += arc(v[i], v[(i + 1) & 3], n);
        return abs(sum) / (2.0 * PI);
    }
    vec3 first = vec3(0.0), last = vec3(0.0);
    bool begun = false;
    for (int i = 0; i < 4; ++i) {  // (what is behind the surface is cut off)
        int j = (i + 1) & 3;
        if (k[i] >= 0.0) {
            if (begun) sum += arc(last, v[i], n); else first = v[i], begun = true;
            last = v[i];
        }
        if ((k[i] >= 0.0) != (k[j] >= 0.0)) {
            vec3 x = mix(v[i], v[j], k[i] / (k[i] - k[j]));
            if (begun) sum += arc(last, x, n); else first = x, begun = true;
            last = x;
        }
    }
    return abs(sum + arc(last, first, n)) / (2.0 * PI);
}
uint below(float x) { int i = int(clamp(ceil(x), 0.0, 32.0)); return i >= 32 ? 0xffffffffu : (1u << i) - 1u; }
float lamp(vec3 p, vec3 n, int rows) {
    float whole = lampFills(p, n);
    if (whole <= 0.0) return 0.0;
    float h = 1.0 - p.y;
    vec2  a = uLight.xy - p.xz, b = a + uLight.z;
    int   which[8], count = 0;
    // What may stand between: at each height the lines to the lamp lie in a rectangle.
    for (int i = 0; i < kBoxes + kBalls && count < 8; ++i) {
        vec3 lo, hi;
        if (i < kBoxes) lo = uLo[i].xyz - p, hi = uHi[i].xyz - p;
        else { vec4 ball = uBall[i - kBoxes]; lo = ball.xyz - ball.w - p, hi = ball.xyz + ball.w - p; }
        if (hi.y <= 0.0) continue;
        float s0 = max(lo.y, 0.0) / h, s1 = min(hi.y / h, 1.0);
        vec2  from = min(a * s0, a * s1), to = max(b * s0, b * s1);
        if (all(lessThan(lo.xz, to)) && all(greaterThan(hi.xz, from))) which[count++] = i;
    }
    if (count == 0) return whole;
    float seen = 0.0, most = 0.0, unit = 32.0 / uLight.z;
    for (int r = 0; r < rows; ++r) {
        float z = a.y + uLight.z * (float(r) + 0.5) / float(rows), at = fract((float(r) + 0.5) * 0.61803399);
        uint  hidden = 0u;
        for (int j = 0; j < count; ++j) {
            int   i = which[j];
            float x0, x1;
            if (i < kBoxes) {
                vec3  lo = uLo[i].xyz - p, hi = uHi[i].xyz - p;
                float k = 1.0 / (abs(z) < 1e-7 ? 1e-7 : z), z0 = min(lo.z * k, hi.z * k), z1 = max(lo.z * k, hi.z * k);
                float s0 = max(max(lo.y / h, z0), 1e-6), s1 = min(min(hi.y / h, z1), 1.0);
                if (s0 >= s1) continue;
                x0 = lo.x > 0.0 ? lo.x / s1 : lo.x / s0, x1 = hi.x > 0.0 ? hi.x / s0 : hi.x / s1;
            } else {
                vec4  ball = uBall[i - kBoxes];
                vec3  c = ball.xyz - p;
                float q = max(dot(c, c) - ball.w * ball.w, 1e-9), m = h * c.y + z * c.z, A = c.x * c.x - q, B = c.x * m, C = m * m - q * (h * h + z * z), D = B * B - A * C;
                if (D <= 0.0) continue;
                float s = sqrt(D), u = (-B - s) / A, v = (-B + s) / A;
                if (A < 0.0) {
                    if (0.5 * (u + v) * c.x + m <= 0.0) continue;
                    x0 = min(u, v), x1 = max(u, v);
                } else if (c.x > 0.0) x0 = max(u, v), x1 = 1e9;
                else x0 = -1e9, x1 = min(u, v);
            }
            hidden |= below((x1 - a.x) * unit - at) & ~below((x0 - a.x) * unit - at);
        }
        for (int j = 0; j < 4; ++j) {
            vec3  v = vec3(a.x + uLight.z * (float(j) + 0.5) * 0.25, h, z);
            float l = dot(v, v), w = max(dot(v, n), 0.0) / (l * l);
            most += w, seen += w * float(8 - bitCount((hidden >> (8 * j)) & 0xffu));
        }
    }
    return most > 0.0 ? whole * seen / (8.0 * most) : 0.0;
}
)";

// What leaves every surface, as the last frame left it: a layer a face (then the balls'), halved level by level.
// The fourth number is how much of a texel there is: what lies under things, or past a face's edge, has none.
inline const char* const kRead = R"(
layout(binding = 1) uniform sampler2DArray uLeaves;
vec2 ballSquare(vec3 n) {  // a direction to the unit square (octahedron)
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    if (n.z < 0.0) n.xy = (1.0 - abs(n.yx)) * mix(vec2(-1.0), vec2(1.0), greaterThanEqual(n.xy, vec2(0.0)));
    return n.xy * 0.5 + 0.5;
}
vec3 squareBall(vec2 s) {
    s = s * 2.0 - 1.0;
    vec3 n = vec3(s, 1.0 - abs(s.x) - abs(s.y));
    if (n.z < 0.0) n.xy = (1.0 - abs(n.yx)) * mix(vec2(-1.0), vec2(1.0), greaterThanEqual(n.xy, vec2(0.0)));
    return normalize(n);
}
const float kBallSide = 32.0;  // a ball's square, with a texel more all round
vec3 texelOf(int face, vec3 p) {
    float t = float(uCount.x);
    if (face >= kFaces) return vec3((ballSquare(normalize(p - uBall[face - kFaces].xyz)) * kBallSide + 1.0) / t, float(face));
    return vec3(faceAt(face, p) / uFaceS[face].xy * uFaceS[face].zw / t, float(face));
}
vec3 leaving(int face, vec3 p, float level) {
    if (face == kEmitter) return vec3(0.0);  // (the lamp's own light is counted apart)
    // (no more than a quarter of a face's narrow side at once: one side of a door frame can be lit and the other dark)
    if (face < kFaces) level = min(level, log2(0.25 * min(uFaceS[face].z, uFaceS[face].w)));
    vec4 v = textureLod(uLeaves, texelOf(face, p), face >= kFaces ? 0.0 : level);
    return v.a > 1e-3 ? v.rgb / v.a : vec3(0.0);
}
)";

// Split Radiance Cascades (Freeman, Sannikov, Pitt-Francis 2026) on every flat surface: a ray leaves it, and where it
// ends decides the cascades that take its light. A probe is a texel; cascade c has one a block of 2^c x 2^c of them,
// with (4 * 2^c)^2 directions, each as much of the light that falls, over the distance up to uFirst * 4^c texels.
// 16 rays a texel fill each direction of each probe of each cascade once. No ray is random.
// A frame traces one ray in kEvery, in turn: the directions keep their light until theirs comes.
inline const char* const kKeep = R"(
layout(std430, binding = 0) readonly buffer Tiles { uint tiles[]; };
layout(std430, binding = 1) buffer Raw  { uint raw[]; };     // each cascade's directions as traced
layout(std430, binding = 2) buffer Four { uint fours[]; };  // each four directions joined with what lies further, from cascade 1 up
const int kTop = 3, kFine = 4;
int dirs(int c) { return 16 << (2 * c); }
int rawAt(int c, int tile) { return (c * uCount.y + tile) * 1024; }
int fourAt(int c, int tile) { return ((c - 1) * uCount.y + tile) * 256; }
// Colour in 29 bits (one exponent for all three), and in the other 3, of a ray: 0 light, 1 it went on past, 2 light from
// so near that the cascade below has it as well, 7 no ray; in the first cascade, how many of a direction's kFine rays went
// on. Of four joined: how many of them saw past what is near, or 7.
uint pack(vec3 c, uint what) {
    float m = max(c.r, max(c.g, c.b));
    if (m < 3.0e-5) return what << 29;
    int   e = clamp((floatBitsToInt(m) >> 23) - 126, -15, 15);
    uvec3 q = min(uvec3(c * intBitsToFloat((8 - e + 127) << 23) + 0.5), uvec3(255u));
    return q.x | q.y << 8 | q.z << 16 | uint(e + 16) << 24 | what << 29;
}
vec3 unpack(uint v) { return vec3(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u) * intBitsToFloat((int((v >> 24) & 31u) - 16 - 8 + 127) << 23); }
)";

inline const char* const kRays = R"(
layout(local_size_x = 8, local_size_y = 8) in;
uniform float uFirst, uClose;
float nearest(int f, vec3 p) {  // how far the closest other surface is
    vec3  w = min(p, 1.0 - p);
    float t = 1e9;
    for (int a = 0; a < 3; ++a) if (f >= kRoomFaces || a != faceAxis(f)) t = min(t, w[a]);
    int own = f < kRoomFaces ? -1 : (f - kRoomFaces) / 6;
    for (int i = 0; i < kBoxes; ++i) if (i != own) t = min(t, distance(p, clamp(p, uLo[i].xyz, uHi[i].xyz)));
    for (int i = 0; i < kBalls; ++i) t = min(t, distance(p, uBall[i].xyz) - uBall[i].w);
    return t;
}
int turned(int v) { return (v & 1) << 2 | (v & 2) | ((v >> 2) & 1); }
void main() {
    int   tile = int(gl_WorkGroupID.x), info = int(tiles[tile]), f = info & 255;
    ivec2 o = ivec2(gl_LocalInvocationID.xy), own = 8 * ivec2((info >> 8) & 255, info >> 16) + o;
    int   axis = faceAxis(f);
    vec3  n = faceNormal(f), u = axisOf((axis + 1) % 3), v = axisOf((axis + 2) % 3);
    vec2  size = uFaceS[f].xy / uFaceS[f].zw;
    // (where in its block a direction starts changes from block to block, or the same error would run along a whole wall)
    ivec2 at = own >> 3, other = ivec2(2 * at.x + at.y, at.x + 2 * at.y) & 3;
    float texels = float(uCount.x);
    int free = 0;  // which of the texel's 16 places are not under something
    for (int i = 0; i < 16; ++i) if (!solid(facePoint(f, (vec2(own) + (vec2(i & 3, i >> 2) + 0.5) / 4.0) * size) + n * kOff)) free |= 1 << i;
    bool close = nearest(f, facePoint(f, (vec2(own) + 0.5) * size) + n * kOff) * texels < uFirst + 0.75;
    for (int i = 0; i < 16; i += kEvery) {
        int   r = i + ((uCount.z + o.x + 2 * o.y) & (kEvery - 1)), place = (r * 5 + o.x * 3 + o.y * 7) & 15;
        ivec2 cell = ivec2(r & 3, r >> 2), fine = cell * 8 + (ivec2(turned(o.x), turned(o.y)) ^ ((ivec2(cell.x * 7 + cell.y * 3, cell.x * 5 + cell.y * 11 + 1) & 7) ^ other));
        vec3  s = squareDir((vec2(fine) + 0.5) / 32.0), d = u * s.x + v * s.y + n * s.z;
        for (int k = 0; k < 16; ++k) if ((free >> (place ^ k) & 1) != 0) { place ^= k; break; }
        vec3  p = facePoint(f, (vec2(own) + (vec2(place & 3, place >> 2) + 0.5) / 4.0) * size) + n * kOff;
        bool  none = free == 0;
        int   hit = 0;
        float t = none ? 0.0 : trace(p, d, hit), far = t * texels, level = 0.0;
        vec3  h = p + d * t;
        if (!none && hit < kFaces) level = 0.5 * log2(max(far * far * PI / 16.0 / (max(s.z, 0.05) * max(abs(dot(d, faceNormal(hit))), 0.05)), 1e-6));
        // The first cascade's stretch is short: only by another surface can anything be in it, and there one ray a direction
        // leaves dots. More of them, each from its own quarter of the direction.
        vec3 met = vec3(0.0);
        int  passed = 0;
        if (none) raw[rawAt(0, tile) + int(gl_LocalInvocationIndex) * 16 + r] = 7u << 29;
        else {
            for (int k = 0; k < kFine; ++k) {
                int   hit2 = hit;
                float far2 = far;
                vec3  h2 = h;
                if (k > 0) {
                    if (!close) { passed += far > uFirst ? 1 : 0; continue; }
                    vec3 s2 = squareDir((vec2(fine ^ (ivec2(k & 1, k >> 1) * 4)) + 0.5) / 32.0), d2 = u * s2.x + v * s2.y + n * s2.z;
                    float t2 = trace(p, d2, hit2);
                    far2 = t2 * texels, h2 = p + d2 * t2;
                }
                if (far2 > uFirst) ++passed;
                else met += leaving(hit2, h2, 0.0) / float(kFine);
            }
            raw[rawAt(0, tile) + int(gl_LocalInvocationIndex) * 16 + r] = pack(met, uint(passed));
        }
        for (int c = 1; c <= kTop; ++c) {
            ivec2 w = fine >> (kTop - c), b = o >> c;
            int   a = rawAt(c, tile) + ((b.y << (kTop - c)) + b.x) * dirs(c) + (w.y << (2 + c)) + w.x;
            if (none) raw[a] = 7u << 29;
            else if (c < kTop && far > uFirst * float(1 << (2 * c))) raw[a] = 1u << 29;
            else raw[a] = pack(leaving(hit, h, max(level - float(c), 0.0)), c > 1 && far <= uClose * uFirst * float(1 << (2 * c - 2)) ? 2u : 0u);
        }
    }
}
)";

// From the last cascade down: a direction has the light its ray met or, where the ray went on, what the four probes
// round it of the next cascade hold that way. The first cascade ends in the light of each texel, all but the lamp's.
inline const char* const kJoin = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) writeonly uniform image2DArray uArrives;
layout(rgba16f, binding = 1) writeonly uniform image2DArray uSends;
layout(rgba16f, binding = 2) writeonly uniform image2DArray uHalf[3];  // the next levels: 4, 2 and 1 texels a tile
shared vec4 sent[64];
void main() {
    int   tile = int(gl_WorkGroupID.x), info = int(tiles[tile]), f = info & 255, c = kCascade, id = int(gl_LocalInvocationIndex);
    ivec2 corner = ivec2((info >> 8) & 255, info >> 16), texels = ivec2(uFaceS[f].zw);
    int   quarter = dirs(c) / 4, gx = 4 << c, turns = c == 0 ? 1 : 4;
    vec3  whole = vec3(0.0);
    float some = 0.0;
    for (int k = 0; k < turns; ++k) {
        int   g = id * turns + k, probe = c == 0 ? id : g / quarter, across = 8 >> c;
        ivec2 q = corner * across + ivec2(probe % across, probe / across);
        int   parents[4];
        float share[4];
        if (c < kTop) {
            int   half8 = across / 2;
            // (by a face's edge the line between the last two goes on)
            ivec2 most = (texels >> (c + 1)) - 1, base = clamp((q - 1) >> 1, ivec2(0), max(most - 1, ivec2(0)));
            vec2  near = mix(1.0 - (vec2(q) * 0.5 - 0.25 - vec2(base)), vec2(1.0), equal(most, ivec2(0)));  // the share of the lower parent
            for (int i = 0; i < 4; ++i) {
                ivec2 o = ivec2(i & 1, i >> 1), pc = clamp(base + o, ivec2(0), most);
                share[i]   = (o.x == 1 ? 1.0 - near.x : near.x) * (o.y == 1 ? 1.0 - near.y : near.y);
                parents[i] = fourAt(c + 1, uFaceI[f].x + (pc.y / half8) * (texels.x / 8) + pc.x / half8) + ((pc.y % half8) * half8 + pc.x % half8) * dirs(c);
            }
        }
        vec3  close = vec3(0.0);  // (what the cascade below has met by itself)
        float nears = 0.0;
        if (c > 0) whole = vec3(0.0), some = 0.0;
        int first = c == 0 ? 0 : g % quarter, last = c == 0 ? 4 : first + 1;
        for (int four = first; four < last; ++four)
            for (int j = 0; j < 4; ++j) {
                int  way = (2 * (four / (gx / 2)) + (j >> 1)) * gx + 2 * (four % (gx / 2)) + (j & 1);
                uint v = raw[rawAt(c, tile) + probe * dirs(c) + way], what = v >> 29;
                if (what == 7u) continue;
                vec3 light = unpack(v), own = light;
                if (what == 2u && c > 0) { close += light, nears += 1.0; continue; }
                if (c == 0 ? what > 0u : what == 1u) {
                    float all4 = 0.0;
                    light = vec3(0.0);
                    for (int i = 0; i < 4; ++i) {
                        uint far = fours[parents[i] + way];
                        if (far >> 29 == 7u) continue;
                        float w = share[i] * max(float(far >> 29), 0.004);
                        light += w * unpack(far), all4 += w;
                    }
                    light = all4 > 0.0 ? max(light / all4, vec3(0.0)) : vec3(0.0);
                }
                whole += c == 0 && what > 0u ? own + light * float(what) / float(kFine) : light, some += 1.0;
            }
        if (c > 0) fours[fourAt(max(c, 1), tile) + g] = some > 0.0 ? pack(whole / some, uint(some)) : pack(close / max(nears, 1.0), nears > 0.0 ? 0u : 7u);
    }
    if (c > 0) return;
    ivec3 at = ivec3(corner * 8 + ivec2(gl_LocalInvocationID.xy), f);
    vec3  light = whole / max(some, 1.0), n = faceNormal(f), p = facePoint(f, (vec2(at.xy) + 0.5) * uFaceS[f].xy / uFaceS[f].zw) + n * kOff, colour;
    float there = some / 16.0, rough;
    bool  metal;
    imageStore(uArrives, at, vec4(light * there, there));
    if (there > 0.0) {
        surface(f, p, 1.0 / float(uCount.x), colour, rough, metal);
        if (rough > 0.0) colour = mix(colour, vec3(1.0), 0.09);  // (varnish: 4 % at the front is 9 % over all directions)
        light = colour * (light + lamp(p, n, 8) * uLightColour.rgb + torchOn(p, n)) + glowOf(f);
        if (f < 2) {  // (the lamp itself sends nothing back)
            vec2 h = 0.5 * uFaceS[f].yx / uFaceS[f].wz, over = clamp((min(p.xz + h, uLight.xy + uLight.z) - max(p.xz - h, uLight.xy)) / (2.0 * h), 0.0, 1.0);
            light *= 1.0 - over.x * over.y;
        }
    }
    sent[id] = vec4(light * there, there);
    imageStore(uSends, at, sent[id]);
    for (int l = 0; l < 3; ++l) {
        memoryBarrierShared(), barrier();
        ivec2 mine = at.xy & 7;
        int   step2 = 1 << l;
        if (any(notEqual(mine & (2 * step2 - 1), ivec2(0)))) continue;
        sent[id] = 0.25 * (sent[id] + sent[id + step2] + sent[id + 8 * step2] + sent[id + 9 * step2]);
        imageStore(uHalf[l], ivec3(at.xy >> (l + 1), f), sent[id]);
    }
}
)";

// The levels of a face past those.
inline const char* const kHalve = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) readonly uniform image2DArray uFrom;
layout(rgba16f, binding = 1) writeonly uniform image2DArray uTo;
void main() {
    ivec3 at = ivec3(gl_GlobalInvocationID), a = ivec3(2 * at.xy, at.z);
    if (any(greaterThanEqual(at.xy, imageSize(uTo).xy))) return;
    imageStore(uTo, at, 0.25 * (imageLoad(uFrom, a) + imageLoad(uFrom, a + ivec3(1, 0, 0)) + imageLoad(uFrom, a + ivec3(0, 1, 0)) + imageLoad(uFrom, a + ivec3(1, 1, 0))));
}
)";

// The light on the balls: they are round and small, so no cascades: 128 rays each texel, into what the surfaces send,
// one texel in kEvery a frame.
inline const char* const kBallsLit = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, binding = 0) writeonly uniform image2DArray uArrives;
layout(rgba16f, binding = 1) writeonly uniform image2DArray uSends;
void main() {
    ivec2 at = ivec2(gl_GlobalInvocationID.xy);
    int   b = int(gl_WorkGroupID.z);
    if (any(greaterThanEqual(at, ivec2(int(kBallSide) + 2))) || ((at.x + 2 * at.y + uCount.z) & (kEvery - 1)) != 0) return;
    vec2 s = (vec2(at) - 0.5) / kBallSide;  // (past an edge the square goes on from the same edge, turned round)
    if (s.x < 0.0 || s.x > 1.0) s = vec2(s.x < 0.0 ? -s.x : 2.0 - s.x, 1.0 - s.y);
    if (s.y < 0.0 || s.y > 1.0) s = vec2(1.0 - s.x, s.y < 0.0 ? -s.y : 2.0 - s.y);
    vec3 n = squareBall(s), p = uBall[b].xyz + n * (uBall[b].w + kOff), sum = vec3(0.0);
    mat3 frame = frameOf(n);
    int  turn = (at.x & 1) + 2 * (at.y & 1);
    for (int i = 0; i < 128; ++i) {
        vec3  e = squareDir(vec2((float(i) + float(turn) / 4.0 + 0.125) / 128.0, fract(upsideDown(uint(i)) + upsideDown(uint(turn)) / 128.0 * 4.0))), d = frame * e;
        int   hit;
        float t = trace(p, d, hit), far = t * float(uCount.x), level = 0.0;
        if (hit < kFaces) level = 0.5 * log2(max(far * far * PI / 128.0 / (max(e.z, 0.05) * max(abs(dot(d, faceNormal(hit))), 0.05)), 1.0));
        sum += leaving(hit, p + d * t, level);
    }
    sum /= 128.0;
    imageStore(uArrives, ivec3(at, kFaces + b), vec4(sum, 1.0));
    vec3 colour = uBallMat[b].rgb;
    if (uBallMat[b].w > 0.0) colour = mix(colour, vec3(1.0), 0.09);
    imageStore(uSends, ivec3(at, kFaces + b), vec4(colour * (sum + lamp(p, n, 8) * uLightColour.rgb + torchOn(p, n)), 1.0));
}
)";

// The eye: where each pixel looks.
inline const char* const kEye = R"(
uniform vec3 uEye, uAhead, uRight, uUp;  // right and up as long as half the picture is wide and high, at 1 away
uniform ivec2 uPixels;
vec3 lookAt(vec2 pixel) { vec2 s = pixel / vec2(uPixels) * 2.0 - 1.0; return normalize(uAhead + uRight * s.x + uUp * s.y); }
float pixelWide(float t, float cosine) { return t * 2.0 * length(uUp) / float(uPixels.y) / sqrt(max(cosine, 0.02)); }
)";

inline const char* const kFirstHit = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rg32ui, binding = 0) writeonly uniform uimage2D uSeen;
void main() {
    ivec2 at = ivec2(gl_GlobalInvocationID.xy);
    int   face;
    float t = trace(uEye, lookAt(vec2(at) + 0.5), face);
    imageStore(uSeen, at, uvec4(uint(face), floatBitsToUint(t), 0u, 0u));
}
)";

// Each pixel: the lamp's light worked out there, the rest between the texels, and what shines.
inline const char* const kShade = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rg32ui, binding = 0) readonly uniform uimage2D uSeen;
layout(rgba16f, binding = 1) writeonly uniform image2D uColour;
layout(rgba16f, binding = 2) writeonly uniform image2D uShine;  // what is smoothed after
layout(binding = 2) uniform sampler2DArray uArrives;
uniform int uPart;  // 0 all, 1 the light alone without paints, 2 without the lamp's
#ifdef WORLD
vec3 arriving(int face, vec3 p) { return worldLight(p, outward(face, p), 0).rgb; }
#else
vec3 arriving(int face, vec3 p) {
    if (face >= kFaces) {  // between texels that each had other rays
        vec3 mid = uBall[face - kFaces].xyz, n = normalize(p - mid), sum = 2.0 * textureLod(uArrives, texelOf(face, p), 0.0).rgb;
        mat3 frame = frameOf(n);
        for (int i = 0; i < 4; ++i) sum += textureLod(uArrives, texelOf(face, mid + n + 0.09 * (i < 2 ? frame[0] : frame[1]) * float(1 - 2 * (i & 1))), 0.0).rgb;
        return sum / 6.0;
    }
    vec4 v = textureLod(uArrives, texelOf(face, p), 0.0);
    return v.a > 1e-3 ? v.rgb / v.a : vec3(0.0);
}
#endif
float overlap(float x, float wide, float from, float to) { return clamp((min(x + 0.5 * wide, to) - max(x - 0.5 * wide, from)) / wide, 0.0, 1.0); }
vec3 normalAt(int face, vec3 p) { return face >= kFaces ? normalize(p - uBall[face - kFaces].xyz) : faceNormal(face); }
// What a surface that shines sends along -d of what stands before it: one ray more, as wide as the patch it comes from
// is seen (`wide` across; a ball spreads it) and as its varnish blurs it.
vec3 glance(int face, vec3 p, vec3 d, vec3 n, float rough, float wide) {
    vec3  on = reflect(d, n), from = p + n * kOff;
    int   hit;
    float t = trace(from, on, hit), w = wide + t * (3.0 * rough * rough + (face >= kFaces ? 2.0 * wide / uBall[face - kFaces].w : 0.0)) + 1e-4;
    vec3  h = from + on * t;
    if (hit != kEmitter && hit != 0) return leaving(hit, h, max(log2(w * float(uCount.x)), 0.0));
    w /= sqrt(max(on.y, 0.05));
    float lit = overlap(h.x, w, uLight.x, uLight.x + uLight.z) * overlap(h.z, w, uLight.y, uLight.y + uLight.z);
    return lit * uLightColour.rgb + (hit == kEmitter ? vec3(0.0) : (1.0 - lit) * leaving(hit, h, max(log2(w * float(uCount.x)), 0.0)));
}
// What comes back from a varnished or metal surface: of `rays` directions that it mirrors to, the same ones every frame,
// those from `first` on, `count` of them. Each stands for a patch where it lands: it reads that patch's light, and as
// much of the lamp as is in it. `spread`: how much the directions differ across the pixel.
vec3 shine(vec3 p, vec3 n, vec3 view, vec3 f0, float rough, int first, int count, int rays, vec2 shift, float spread) {
    float a = rough * rough;
    mat3  frame = frameOf(n);
    vec3  wo = view * frame, sum = vec3(0.0);
    wo = normalize(vec3(wo.xy, max(wo.z, 1e-3)));
    float g1 = smith(wo.z, a);
    for (int i = first; i < first + count; ++i) {
        vec3 m = seenNormal(wo, a, vec2((float(i) + shift.x) / float(rays), fract(upsideDown(uint(i)) + shift.y))), wi = reflect(-wo, m);
        if (wi.z <= 1e-4) continue;
        vec3  d = frame * wi, light;
        int   hit;
        float t = trace(p, d, hit), pdf = g1 * ggx(m.z, a) / (4.0 * wo.z), wide = t * sqrt(1.0 / (float(rays) * pdf) + spread * spread);
        vec3  h = p + d * t;
        if (hit == kEmitter || hit == 0) {  // (the lamp is in the first room's ceiling)
            float w = max(wide / sqrt(max(d.y, 0.05)), 1e-4), lit = overlap(h.x, w, uLight.x, uLight.x + uLight.z) * overlap(h.z, w, uLight.y, uLight.y + uLight.z);
            light = lit * uLightColour.rgb;
            if (hit != kEmitter) light += (1.0 - lit) * leaving(hit, h, max(log2(w * float(uCount.x)), 0.0));
        } else {
            vec3  m2 = normalAt(hit, h), colour;
            float c2 = max(abs(dot(d, m2)), 0.05), patch2 = wide / sqrt(c2), r2;
            bool  metal;
            bool  sharp = patch2 * float(uCount.x) < 2.0;
            if (sharp || hit >= kFaces) {  // (a mirror shows its picture sharp, and what shines in it)
                surface(hit, h, patch2, colour, r2, metal);
                light = metal ? vec3(0.0) : sharp ? colour * (arriving(hit, h) + lamp(h + m2 * kOff, m2, 6) * uLightColour.rgb + torchOn(h + m2 * kOff, m2)) + glowOf(hit) : leaving(hit, h, 0.0);
                if (r2 > 0.0) {
                    vec3 f2 = fresnel(metal ? colour : vec3(0.04), c2);
                    light = (metal ? vec3(0.0) : light * (1.0 - f2)) + f2 * glance(hit, h, d, m2, r2, wide);
                    if (hit >= kFaces) light = mix(light, leaving(hit, h, 0.0), smoothstep(0.1, 0.6, wide / uBall[hit - kFaces].w));  // (most of a ball at once)
                }
            } else light = leaving(hit, h, max(log2(max(patch2, 1e-6) * float(uCount.x)), 0.0));
        }
        sum += light * fresnel(f0, dot(wo, m)) * smith(wi.z, a);
    }
    return sum / float(count);
}
void main() {
    ivec2 at = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(at, uPixels))) return;
    uvec2 seen = imageLoad(uSeen, at).xy;
    int   face = int(seen.x);
    float t = uintBitsToFloat(seen.y), rough;
    vec3  d = lookAt(vec2(at) + 0.5), h = uEye + d * t, colour;
    imageStore(uShine, at, vec4(0.0));
    if (face == kEmitter) { imageStore(uColour, at, vec4(uLightColour.rgb, 1.0)); return; }
    vec3  n = normalAt(face, h), p = h + n * kOff;
    float c = max(dot(n, -d), 1e-3);
    bool  metal;
    surface(face, h, pixelWide(t, c), colour, rough, metal);
    vec3 light = arriving(face, h);
    vec3 toTorch, beam = uPart != 2 && dot(uTorch.xyz - p, n) > 0.0 ? torch(p, toTorch) : vec3(0.0);
    if (uPart != 2) light += lamp(p, n, 8) * uLightColour.rgb;
    if (beam != vec3(0.0)) light += beam * dot(toTorch, n);
    if (uPart != 0) { imageStore(uColour, at, vec4(light * 0.5, 1.0)); return; }
    vec3 f0 = metal ? colour : vec3(rough > 0.0 ? 0.04 : 0.0), sum = metal ? vec3(0.0) : colour * light * (rough > 0.0 ? 1.0 - fresnel(f0, c).r : 1.0);
    sum += glowOf(face);
    if (rough > 0.0 && beam != vec3(0.0)) {
        float a = max(rough * rough, 0.002), ci = dot(toTorch, n);
        vec3  m = normalize(toTorch - d);
        sum += beam * PI * fresnel(f0, dot(-d, m)) * ggx(dot(m, n), a) * smith(ci, a) * smith(c, a) / (4.0 * c);
    }
    if (rough > 0.0) {
        float wide = pixelWide(t, 1.0), spread = face >= kFaces ? 2.0 * wide / (uBall[face - kFaces].w * c) : wide / t;
        if (rough < 0.12 && face >= kFaces) {  // a mirror: from 8 places of the pixel, or its picture has steps
            vec4 ball = uBall[face - kFaces];
            for (int i = 0; i < 8; ++i) {
                vec3  e = lookAt(vec2(at) + vec2((float(i) + 0.5) / 8.0, upsideDown(uint(i)) + 0.0625)), o = uEye - ball.xyz;
                float b = dot(o, e), r = b * b - dot(o, o) + ball.w * ball.w;
                vec3  q = r > 0.0 ? uEye - e * (b + sqrt(r)) : h, m = normalize(q - ball.xyz);
                sum += shine(q + m * kOff, m, r > 0.0 ? -e : -d, f0, rough, i, 1, 8, vec2(0.5), 0.35 * spread) / 8.0;
            }
        }
        else {  // each pixel of 4 x 4 its own directions, 64 in all, on a ball 128
            uint k = (uint((at.x & 3) + 4 * (at.y & 3)) * 7u) & 15u;
            int  rays = face >= kFaces ? 8 : 4;
            imageStore(uShine, at, vec4(shine(p, n, -d, f0, rough, 0, rays, rays, vec2((float(k) + 0.5) / 16.0, (float((k * 5u + 3u) & 15u) + 0.5) / 16.0), spread), 1.0));
        }
    }
    imageStore(uColour, at, vec4(sum, 1.0));
}
)";

inline const char* const kSmooth = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rg32ui, binding = 0) readonly uniform uimage2D uSeen;
layout(rgba16f, binding = 1) uniform image2D uColour;
layout(rgba16f, binding = 2) readonly uniform image2D uShine;
void main() {
    ivec2 at = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(at, uPixels)) || imageLoad(uShine, at).a == 0.0) return;
    uint  face = imageLoad(uSeen, at).x;
    vec3  sum = vec3(0.0);
    float whole = 0.0;
    for (int y = -2; y <= 2; ++y)
        for (int x = -2; x <= 2; ++x) {
            ivec2 q = at + ivec2(x, y);
            if (any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, uPixels)) || imageLoad(uSeen, q).x != face) continue;
            float w = (abs(x) == 2 ? 0.5 : 1.0) * (abs(y) == 2 ? 0.5 : 1.0);
            sum += w * imageLoad(uShine, q).rgb, whole += w;
        }
    vec4 c = imageLoad(uColour, at);
    imageStore(uColour, at, vec4(c.rgb + sum / whole, c.a));
}
)";

// The reference: every path followed until it dies, at random, any number of them a pixel. The same rooms, paints,
// varnish and eye, and none of the cascades.
inline const char* const kPaths = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba32f, binding = 0) uniform image2D uSum;
uniform int uPaths, uBegun, uPart;
uint seed;
float rnd() {
    seed = seed * 747796405u + 2891336453u;
    uint w = ((seed >> ((seed >> 28u) + 4u)) ^ seed) * 277803737u;
    return float((w >> 22u) ^ w) / 4294967296.0;
}
vec3 follow(vec3 o, vec3 d) {
    vec3  sum = vec3(0.0), share = vec3(1.0);
    float before = -1.0;  // how likely the last bounce was to go this way
    for (int bounce = 0; bounce < 24; ++bounce) {
        int   face;
        float t = trace(o, d, face);
        vec3  h = o + d * t;
        if (face == kEmitter) {
            float likely = t * t / (uLight.z * uLight.z * max(d.y, 1e-4)), w = before < 0.0 ? 1.0 : before / (before + likely);
            if (uPart != 2 || bounce != 1) sum += share * w * uLightColour.rgb;
            break;
        }
        if (XBOUNCES > 0 && bounce > XBOUNCES) break;
        vec3  n = face >= kFaces ? normalize(h - uBall[face - kFaces].xyz) : faceNormal(face), colour;
        float rough;
        bool  metal;
        surface(face, h, bounce == 0 ? pixelWide(t, max(dot(n, -d), 1e-3)) : 1.0 / 128.0, colour, rough, metal);
        if (uPart != 0 && bounce == 0) colour = vec3(0.5), rough = 0.0, metal = false;
        mat3  frame = frameOf(n);
        vec3  wo = -d * frame, f0 = metal ? colour : vec3(rough > 0.0 ? 0.04 : 0.0), p = h + n * kOff;
        wo = normalize(vec3(wo.xy, max(wo.z, 1e-3)));
        float a = max(rough * rough, 1e-4), front = rough > 0.0 ? fresnel(f0, wo.z).r : 0.0;
        vec3  matt = metal ? vec3(0.0) : colour * (1.0 - front);
        float glossy = metal ? 1.0 : rough > 0.0 ? clamp(front + 0.1, 0.1, 0.9) : 0.0;
        if (uPart == 0 || bounce > 0) sum += share * glowOf(face);
        vec3 tl, beam = uPart != 2 || bounce > 0 ? torch(p, tl) : vec3(0.0);
        if (beam != vec3(0.0) && dot(tl, n) > 0.0) {
            vec3 wt = tl * frame, m = normalize(wo + wt), f = matt / PI;
            if (glossy > 0.0) { float b = max(a, 0.002); f += fresnel(f0, dot(wo, m)) * ggx(m.z, b) * smith(wo.z, b) * smith(wt.z, b) / (4.0 * wo.z * wt.z); }
            sum += share * f * wt.z * beam * PI;
        }
        // Straight to a point of the lamp.
        vec3  to = vec3(uLight.x + uLight.z * rnd(), 1.0, uLight.y + uLight.z * rnd()) - p;
        float far = length(to);
        vec3  l = to / far, wi = l * frame;
        if (wi.z > 0.0 && l.y > 0.0 && (uPart != 2 || bounce > 0)) {
            int stop;
            trace(p, l, stop);
            if (stop == kEmitter) {
                vec3  m = normalize(wo + wi), f = matt / PI;
                float likely = far * far / (uLight.z * uLight.z * l.y), other = (1.0 - glossy) * wi.z / PI;
                if (glossy > 0.0) {
                    float D = ggx(m.z, a), g = smith(wo.z, a);
                    f += fresnel(f0, dot(wo, m)) * D * g * smith(wi.z, a) / (4.0 * wo.z * wi.z);
                    other += glossy * g * D / (4.0 * wo.z);
                }
                sum += share * f * wi.z * uLightColour.rgb / (likely + other);
            }
        }
        // On.
        if (rnd() < glossy) wi = reflect(-wo, seenNormal(wo, a, vec2(rnd(), rnd())));
        else wi = squareDir(vec2(rnd(), rnd()));
        if (wi.z <= 1e-5) break;
        vec3  m = normalize(wo + wi), f = matt / PI;
        before = (1.0 - glossy) * wi.z / PI;
        if (glossy > 0.0) {
            float D = ggx(m.z, a), g = smith(wo.z, a);
            f += fresnel(f0, dot(wo, m)) * D * g * smith(wi.z, a) / (4.0 * wo.z * wi.z);
            before += glossy * g * D / (4.0 * wo.z);
        }
        share *= f * wi.z / before;
        if (bounce > 3) {
            float live = min(max(share.r, max(share.g, share.b)), 0.95);
            if (rnd() >= live) break;
            share /= live;
        }
        o = p, d = frame * wi;
    }
    return sum;
}
void main() {
    ivec2 at = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(at, uPixels))) return;
    vec4 had = uBegun == 0 ? vec4(0.0) : imageLoad(uSum, at);
    for (int i = 0; i < uPaths; ++i) {
        seed = (uint(at.x + at.y * uPixels.x) * 1640531527u) ^ (uint(uBegun + i) * 2654435769u + 77u);
        rnd(), rnd();
        vec3 v = follow(uEye, lookAt(vec2(at) + vec2(rnd(), rnd())));
        if (!any(isnan(v)) && !any(isinf(v))) had += vec4(v, 1.0);
    }
    imageStore(uSum, at, had);
}
)";

inline const char* const kPictureVert = R"(#version 430 core
void main() { gl_Position = vec4(vec2((gl_VertexID << 1) & 2, gl_VertexID & 2) * 2.0 - 1.0, 0.0, 1.0); }
)";

// To the screen: film's answer to light (AgX, Troy Sobotka), and edges smoothed: a pixel that touches an edge is looked
// at in 16 places, each taking the colour of the nearest pixel that shows the same surface.
inline const char* const kPicture = R"(
layout(binding = 3) uniform sampler2D uColour;
layout(binding = 4) uniform usampler2D uSeen;
uniform int uReference, uSmoothEdges;
uniform float uExposure;
uniform ivec2 uCorner;
out vec4 oColour;
vec3 film(vec3 c) {
    const mat3 into = mat3(0.842479062253094, 0.0423282422610123, 0.0423756549057051, 0.0784335999999992, 0.878468636469772, 0.0784336, 0.0792237451477643, 0.0791661274605434, 0.879142973793104);
    const mat3 back = mat3(1.19687900512017, -0.0528968517574562, -0.0529716355144438, -0.0980208811401368, 1.15190312990417, -0.0980434501171241, -0.0990297440797205, -0.0989611768448433, 1.15107367264116);
    c = clamp((log2(max(into * (c * uExposure), 1e-10)) + 12.47393) / 16.5, 0.0, 1.0);
    vec3 x2 = c * c, x4 = x2 * x2;
    c = 15.5 * x4 * x2 - 40.14 * x4 * c + 31.96 * x4 - 6.868 * x2 * c + 0.4298 * x2 + 0.1191 * c - 0.00232;
    c = pow(max(c, 0.0), vec3(1.25));  // (a little more contrast and colour than the plain curve has)
    c = mix(vec3(dot(c, vec3(0.2126, 0.7152, 0.0722))), c, 1.2);
    return pow(clamp(back * c, 0.0, 1.0), vec3(2.2));  // light again, so that places are averaged as light
}
void main() {
    ivec2 at = ivec2(gl_FragCoord.xy) - uCorner;
    vec4  own = texelFetch(uColour, at, 0);
    vec3  c;
    if (uReference == 1) c = film(own.rgb / max(own.a, 1.0));
    else {
        uint face = texelFetch(uSeen, at, 0).x;
        bool edge = false;
        for (int i = 0; i < 9 && !edge; ++i) edge = texelFetch(uSeen, clamp(at + ivec2(i % 3, i / 3) - 1, ivec2(0), uPixels - 1), 0).x != face;
        if (!edge || uSmoothEdges == 0) c = film(own.rgb);
        else {
            c = vec3(0.0);
            for (int i = 0; i < 16; ++i) {
                vec2 q = vec2((float(i) + 0.5) / 16.0, upsideDown(uint(i)) + 1.0 / 32.0);
                int  hit;
                trace(uEye, lookAt(vec2(at) + q), hit);
                float best = 1e9;
                vec3  colour = own.rgb;
                for (int j = 0; j < 9; ++j) {
                    ivec2 o = ivec2(j % 3, j / 3) - 1, k = clamp(at + o, ivec2(0), uPixels - 1);
                    float r = length(vec2(o) + 0.5 - q);
                    if (r < best && texelFetch(uSeen, k, 0).x == uint(hit)) best = r, colour = texelFetch(uColour, k, 0).rgb;
                }
                c += film(colour) / 16.0;
            }
        }
    }
    c = pow(c, vec3(1.0 / 2.2));
    oColour = vec4(c + (fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) - 0.5) / 255.0, 1.0);
}
)";

}  // namespace room
