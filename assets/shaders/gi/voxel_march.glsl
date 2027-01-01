// The levels, the mask and the march: a voxel's sides are bits 0..5 (-x +x -y +y -z +z) of its
// mask texel; level k is the mask's slab z in [k res, (k + 1) res). The light of side s is at
// x + s res of the light texture, in the same slab. Bits 6..11: the sides that glow. Bits 12..17: the
// sides whose voxel holds more than one surface (voxel_mixed.comp), 18..23: those whose block of two
// voxels a side does. Their light is no mean of one surface's: nothing is filtered over them. Light is packed as RGB9E5 (three 9-bit
// mantissas, a shared exponent): what a 32-bit image can hold without losing the bright lamps.
uniform int  uVoxRes;
uniform int  uVoxLevels;
uniform vec4 uVoxLevel[6];  // xyz: the level's lowest corner (m), w: its voxel's size (m)
uniform usampler3D uVoxMask;
#ifdef VOX_BUILD_BOUNDS
layout(std430, binding = 15) buffer VoxBounds { ivec4 voxBounds[12]; };
#else
layout(std430, binding = 15) readonly buffer VoxBounds { ivec4 voxBounds[12]; };
#endif
// A level's texels go round: a voxel's is its place in the world modulo the level's width, and what stays in the
// level as it goes after the eye stays where it is (Follow). uVoxTurn: the texel of the level's lowest voxel.
uniform ivec3 uVoxTurn[6];
// (Without a sign, what is below the width less the width is past every other number: the least of the two is the place.)
ivec3 voxRound(ivec3 at) { return ivec3(min(uvec3(at), uvec3(at - uVoxRes))); }
ivec3 voxTexel(int k, ivec3 c) { return voxRound(c + uVoxTurn[k]) + ivec3(0, 0, k * uVoxRes); }
ivec3 voxSideTexel(int k, ivec3 c, int side) { return voxTexel(k, c) + ivec3(side * uVoxRes, 0, 0); }
// Each empty voxel's distance, in voxels of its level, to the nearest that is not (at most
// kDistanceCap; 0 for one that is not empty): every voxel less than that far from it on each axis is
// empty (VoxelLighting::BuildDistance). uVoxSkip 0: the march goes voxel by voxel.
uniform usampler3D uVoxDist;
int voxDistance(ivec3 at) { return int(texelFetch(uVoxDist, at, 0).r & 15u); }
int voxOtherDistance(ivec3 at) { return int(texelFetch(uVoxDist, at, 0).r >> 4u); }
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
    bool skip = uVoxSkip == 1;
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
        // Partial fills only expand the world-space cell bounds. Keep a full cell
        // of slack for rounding at clipmap boundaries and the marcher bias.
        vec3 outer = mix(vec3(voxBounds[2 * k].xyz) - 1.0, vec3(voxBounds[2 * k + 1].xyz) + 2.0, up) * s;
        vec3 beyond = voxPlanes(o, d, outer);
        float last = skip ? min(min(beyond.x, beyond.y), beyond.z) : tBox;
        if (t > last) {
            t = tBox;
            if (t > tMax) return tMax < tAsked;
            continue;
        }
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
            int   e  = skip ? voxDistance(at) : 0;
            if (e == 0 && texelFetch(uVoxMask, at, 0).r != 0u) {
                level = k, cell = c, tHit = t;
                return true;
            }
            if (e > 1) {
                vec3  te   = voxPlanes(o, d, lo + (vec3(c) + mix(vec3(float(1 - e)), vec3(float(e)), up)) * s);
                float tOut = min(min(te.x, te.y), te.z);
                if (tOut >= min(last, tBox)) {  // (out of the level: the next one goes on from there)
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
