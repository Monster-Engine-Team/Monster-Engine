#pragma once

namespace lab {

// Only the live two-room variant includes these analytic solids. Each side has a separate diffuse map.
inline const char* const kStressGeometry = R"(
#define STRESS_MATERIALS
const int uTriangles = 1;
const int panelSize = 12;
uniform vec4 uBounds[22];
uniform float uPower;
// X is the column coordinate on the four room faces cut by the partition.
// The 1x1 mip has lost the separation entirely. At every finer mip the centre
// is a texel boundary, so clamp the bilinear footprint to its own half.
void roomFootprint(int f, inout int level, inout vec2 at) {
    if (f >= 6 || kFace[f].z != 0) return;
    level = min(level, findMSB(uN) - 1);
    float mid = 0.5 * float(uN), radius = 0.5 * float(1 << level);
    at.x = at.x < mid ? min(at.x, mid - radius) : max(at.x, mid + radius);
}
int panelStart() { return 6 * (uN * uN + (uN / 8) * (uN / 8)) + kBalls * sphereCount(kBallLevel); }
int panelHit(vec3 p, vec3 d, inout float t) {
    vec3 inv = 1.0 / mix(d, vec3(1e-12), lessThan(abs(d), vec3(1e-12)));
    int face = -1;
    for (int i = 0; i < 11; ++i) {
        vec3 lo = uBounds[2 * i].xyz, hi = uBounds[2 * i + 1].xyz;
        if (hi.y <= lo.y) continue;
        vec3 a = (lo - p) * inv, b = (hi - p) * inv, entry = min(a, b), exitAt = max(a, b);
        float near = max(max(entry.x, entry.y), entry.z);
        if (near >= t || min(min(exitAt.x, exitAt.y), exitAt.z) < max(near, 0.0001)) continue;
        int axis = entry.x >= entry.y && entry.x >= entry.z ? 0 : entry.y >= entry.z ? 1 : 2;
        face = 6 * i + 2 * axis + (d[axis] < 0.0 ? 1 : 0);
        t = max(0.0, near);
    }
    return face;
}
float meshDistance(vec3 p, vec3 d, float limit) {
    panelHit(p, d, limit);
    return limit;
}
float panelDistance(vec3 p) {
    float best = 1e15;
    for (int i = 0; i < 11; ++i) {
        vec3 lo = uBounds[2 * i].xyz, hi = uBounds[2 * i + 1].xyz;
        if (hi.y <= lo.y) continue;
        vec3 delta = p - clamp(p, lo, hi);
        best = min(best, dot(delta, delta));
    }
    return sqrt(best);
}
vec2 panelUV(int f, vec3 p) {
    int i = 2 * (f / 6), a = (f % 6) / 2;
    vec3 uv = (p - uBounds[i].xyz) / max(uBounds[i + 1].xyz - uBounds[i].xyz, vec3(1e-6));
    return clamp(vec2(uv[(a + 1) % 3], uv[(a + 2) % 3]), 0.0, 1.0);
}
ivec4 taps(int base, int side, vec2 at, out vec2 w) {
    vec2 g = clamp(at - 0.5, vec2(0.0), vec2(float(side - 1)));
    ivec2 a = ivec2(g), b = min(a + 1, ivec2(side - 1));
    w = fract(g);
    return base + side * ivec4(a.y, a.y, b.y, b.y) + ivec4(a.x, b.x, a.x, b.x);
}
ivec4 panelTaps(int f, vec3 p, out vec2 w) {
    return taps(panelStart() + f * panelSize * panelSize, panelSize, panelUV(f, p) * float(panelSize), w);
}
)";

inline const char* const kStressTransport = R"(
float panelLight(int face, vec3 p) {
    vec2 w;
    ivec4 q = panelTaps(face, p, w);
    return uBounds[2 * (face / 6)].w * mix(mix(arrives[q.x], arrives[q.y], w.x), mix(arrives[q.z], arrives[q.w], w.x), w.y);
}
// The ceiling emitter is sampled separately from reflected light. Each tap tests its own finite segment.
float directLight(vec3 p, vec3 n) {
    float h = float(uN) - p.y;
    if (h <= 0.001) return 0.0;
    float result = 0.0;
    for (int j = 0; j < 16; ++j) {
        vec2 uv = vec2((float(j) + 0.5) / 16.0, (float((j * 7) & 15) + 0.5) / 16.0);
        vec2 xz = uLit.xy + uLit.z * uv;
        vec3 target = vec3(xz.x, float(uN), xz.y), delta = target - p;
        float cosine = dot(n, delta);
        if (cosine <= 0.0 || blocked(p, target) || meshDistance(p, delta, 1.0) < 1.0) continue;
        float r2 = dot(delta, delta);
        result += cosine * h / (r2 * r2);
    }
    return result * (uPower / (16.0 * PI));
}
)";

inline const char* const kStressSurfaces = R"(
void main() {
    int id = threadId(), face = id / (panelSize * panelSize);
    if (face >= 66) return;
    int i = 2 * (face / 6), a = (face % 6) / 2, to = panelStart() + id;
    vec3 lo = uBounds[i].xyz, hi = uBounds[i + 1].xyz;
    if (hi.y <= lo.y) { kept[to] = 0.0; return; }
    vec3 uv = vec3(0.0);
    uv[a] = float(face & 1);
    uv[(a + 1) % 3] = (float(id % panelSize) + 0.5) / float(panelSize);
    uv[(a + 2) % 3] = (float((id / panelSize) % panelSize) + 0.5) / float(panelSize);
    vec3 n = faceAxis(a) * (2.0 * uv[a] - 1.0), p = mix(lo, hi, uv) + 0.001 * n;
    if (any(lessThan(p, vec3(0))) || any(greaterThan(p, vec3(float(uN)))) || panelDistance(p) <= 0.0) { kept[to] = 0.0; return; }
    vec3 u = faceAxis((a + 1) % 3), v = faceAxis((a + 2) % 3);
    float sum = 0.0;
    for (int j = 0; j < 36; ++j) {
        vec3 e = squareDir(1, (vec2(j % 6, j / 6) + 0.5) / 6.0), d = e.x * u + e.y * n + e.z * v;
        int f;
        vec2 at;
        float t = traceCube(p, d, f, at);
        int hit = panelHit(p, d, t);
        sum += hit >= 0 ? panelLight(hit, p + d * t) : leaveWide(f, at, d, t, PI / (36.0 * e.y));
    }
    kept[to] = sum / 36.0 + directLight(p, n);
}
)";

inline const char* const kStressDirect = R"(
void main() {
    int id = threadId(), f;
    ivec2 q;
    if (!cellAt(id, uN, uN / 8, f, q) || dead(f)) return;
    vec3 n = faceNormal(f), p = facePoint(f, vec2(q) + 0.5) + n * 0.001;
    if (panelDistance(p) <= 0.0 || (f == 1 && hasBox() && all(greaterThan(p.xz, uBoxLo.xz)) && all(lessThan(p.xz, uBoxHi.xz)))) {
        arrives[id] = 0.0;
        return;
    }
    arrives[id] += directLight(p, n);
}
)";

}  // namespace lab
