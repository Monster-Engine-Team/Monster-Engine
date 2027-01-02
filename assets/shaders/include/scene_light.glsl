#ifndef SCENE_LIGHT_GLSL
#define SCENE_LIGHT_GLSL
// =============================================================================
// Scene lighting set by SceneRenderer: how dark the sun's shadow is, and a volume
// of baked light probes (SceneRenderer::SetLightProbes).
// =============================================================================
// Every uniform here is 0 unless the renderer sets it, and 0 means "as before":
// a program that knows nothing of these draws exactly as it did. The 3D samplers
// name their own texture units, so they never share one with a 2D sampler (which
// would make the draw call invalid) whether or not anything binds them.

// How much of the sun a shadow takes away. 0 (not set): 0.65, the engine's old look,
// where a third of the sun gets through any roof. 1: a shadow is a shadow.
uniform float uShadowStrength;

// Clouds and smoke between the sun and the scene (CloudPass): cloudShade(worldPos).
#include "cloud_shade.glsl"
float sunShadowStrength() { return uShadowStrength > 0.0 ? uShadowStrength : 0.65; }

#include "specular_aa.glsl"

// What a pixel may be: a number, not negative, no brighter than anything lit can be.
vec3 safeRadiance(vec3 c) {
    if (any(isnan(c)) || any(isinf(c))) return vec3(0.0);
    return clamp(c, vec3(0.0), vec3(uPhysical == 1 ? PHYSICAL_MAX_RADIANCE : 16.0));
}

// -----------------------------------------------------------------------------
// Light probes: a box of probes on a regular grid, each the light arriving there
// from every side as first-order spherical harmonics, already turned into
// irradiance. Four numbers for each colour: x = from all round, yzw = how it leans
// towards +X, +Y, +Z. Irradiance on a surface facing n: x + dot(yzw, n).
// One texture holds them all: red's probes (uProbeCount.z layers), then green's,
// then blue's. A world volume (coarse probes over a whole open place) has a fourth
// block, the sky's light (luma) arriving at each probe, and its red, green and blue
// hold only the light bounced off surfaces: there the game's own sky light is cut
// by how much of the sky is seen (probeSeen) and the bounce added.
// -----------------------------------------------------------------------------
#include "pass_facts.glsl"
SE_PASS_FACT(int, uProbeOn, 0);           // 0: no volume
layout(binding = 15) uniform sampler3D uProbes;
uniform int   uProbeSlabs;         // blocks in uProbes: 3, or 4 for a world volume
uniform vec4  uProbeSkyOpen;       // a world volume: the sky's four numbers for a probe with nothing round it
uniform vec3  uProbeMin;           // world position of the first probe
uniform vec3  uProbeInvSpan;       // 1 / (last probe - first probe)
uniform vec3  uProbeCount;         // probes along x, y, z
uniform float uProbeNormalOffset;  // m: sampled this far off the surface, away from the wall behind it
uniform float uProbeSkyRef;        // what a probe under the open sky holds (luma): reflections of the sky fade below it

float probeLuma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }

// How far each probe sees, each way: for every probe a small tile (the directions folded onto a
// square, an octahedral map) of the mean distance to what stands round it and the mean of that
// distance squared; a probe inside something holds -1. Reading between probes, one that does not
// see the point is left out: the light of the far side of a wall does not come through the wall.
layout(binding = 24) uniform sampler2D uProbeReach;
uniform vec4 uProbeReachInfo;      // x: tiles to a row, y: texels to a tile's side, z: 1 where there is one, w: the furthest a probe measures

vec2 probeOct(vec3 d) {
    d /= max(abs(d.x) + abs(d.y) + abs(d.z), 1e-9);
    vec2 e = d.xy;
    if (d.z < 0.0) e = (vec2(1.0) - abs(d.yx)) * vec2(d.x >= 0.0 ? 1.0 : -1.0, d.y >= 0.0 ? 1.0 : -1.0);
    return e * 0.5 + 0.5;
}

// One probe's four numbers of one block (0 red, 1 green, 2 blue, 3 a world volume's sky).
vec4 probeTexel(ivec3 c, int slab) { return texelFetch(uProbes, ivec3(c.x, c.y, c.z + slab * int(uProbeCount.z)), 0); }

// How much of the sky a surface facing n sees, from a world volume's sky numbers (1 in the open).
float probeSeen(vec4 s, vec3 n) {
    float num = s.x + dot(s.yzw, n), den = uProbeSkyOpen.x + dot(uProbeSkyOpen.yzw, n);
    return clamp(num / max(den, 1e-3 * uProbeSkyOpen.x + 1e-6), 0.0, 1.0);
}

// How much of what probe c holds reaches the surface at `receiver` facing n. x: by how far the probe sees it;
// y: by which side of the surface the probe is on. -1: it is inside something.
vec2 probeSees(ivec3 c, vec3 receiver, vec3 n, vec3 metres) {
    bool  world = uProbeSlabs >= 4;
    float tile  = max(uProbeReachInfo.y, 1.0);
    int   perRow = max(int(uProbeReachInfo.x), 1);
    vec2  atlas = vec2(textureSize(uProbeReach, 0));
    int   index = c.x + int(uProbeCount.x) * (c.y + int(uProbeCount.y) * c.z);
    vec3  to    = receiver - (uProbeMin + vec3(c) * metres);
    float dist  = length(to);
    vec3  dir   = dist > 1e-3 ? to / dist : vec3(0.0, 1.0, 0.0);
    vec2  origin = vec2(float(index % perRow), float(index / perRow)) * tile;
    vec2  m     = textureLod(uProbeReach, (origin + clamp(probeOct(dir) * tile, vec2(0.5), vec2(tile - 0.5))) / atlas, 0.0).rg;
    if (m.x < 0.0) return vec2(-1.0);
    if (dist <= 1e-3) return vec2(1.0);
    float sees = 1.0;
    if (world && uProbeReachInfo.w > 0.0) {
        // For a wall mixed with sky, variance = (mean - wall) * (reachMax - mean).
        // Limit cancellation when the half-float moments describe open sky.
        float variance = max(m.y - m.x * m.x, 0.0);
        float wall = m.x - variance / max(uProbeReachInfo.w - m.x, max(0.01, uProbeReachInfo.w * 0.002));
        float width = max(dist / tile, 1e-5);
        float facing = clamp(dot(-dir, n), 0.0, 1.0);
        // At grazing angles the footprint crosses depth edges. Reserve at most
        // one angular texel for that uncertainty and fade the far side of the receiver.
        wall -= min(width, variance / max(m.x, 0.01)) * (1.0 - facing * facing);
        float front = clamp(uProbeNormalOffset, 0.0, width) * facing;
        sees = 1.0 - smoothstep(wall - width, wall + front, dist);
        sees *= smoothstep(-max(uProbeNormalOffset, 1e-3), 0.0, dot(-to, n));
    } else if (dist > m.x && m.x < 0.98 * uProbeReachInfo.w) {
        float var = abs(m.y - m.x * m.x), d = dist - m.x, c3 = var / (var + d * d);
        sees = c3 * c3 * c3;
        if (sees < 0.2) sees *= sees * sees / 0.04;  // a probe that barely sees the point counts for next to nothing
        // ... and the further past what the probe sees the point lies, the less: half
        // as far again as the wall, and it is behind the wall.
        sees *= clamp(1.0 - d / (0.5 * m.x + 0.05), 0.0, 1.0);
    }
    float wrap = (dot(-dir, n) + 1.0) * 0.5;
    return vec2(sees, wrap * wrap + 0.2);
}

struct ProbeSum {
    vec4  r, g, b, sky;
    float seen, all;  // what the probes that see the point weigh; what they would if all saw it
};

void addProbe(inout ProbeSum sum, ivec3 c, float weight, vec3 receiver, vec3 n, vec3 metres, float least) {
    if (uProbeReachInfo.z > 0.5) {
        vec2 sees = probeSees(c, receiver, n, metres);
        if (sees.x < 0.0) return;
        sum.all += weight * sees.y;
        weight  *= sees.y * max(sees.x, least);
        if (weight <= 0.0) return;  // no fetches for what is hidden
        sum.seen += weight;
    }
    sum.r += weight * probeTexel(c, 0);
    sum.g += weight * probeTexel(c, 1);
    sum.b += weight * probeTexel(c, 2);
    if (uProbeSlabs >= 4) sum.sky += weight * probeTexel(c, 3);
}

// Limits amplification at the edge of support: where next to no probe sees the point it stays dark.
float probeGain(ProbeSum sum, float least) { return 1.0 / max(sum.seen, max(1e-6, least * sum.all)); }

// A texel of a probe's reach holds one distance for the foot of a wall and the wall above it, by which the corner
// they make is hidden from every side. Where under this share of a world volume's probes sees the point, they are
// asked again for one this far off the surface, in cells. Between two things closer than the probes none may see it
// even so: the hidden ones then count this much, which is nothing beside one that does.
const float kProbesFew = 0.03;
const float kProbesLift = 0.2;
const float kProbesHidden = 0.0003;

ProbeSum probeCorners(vec3 receiver, vec3 n, ivec3 base, vec3 f, ivec3 last, vec3 metres, float least) {
    ProbeSum sum = ProbeSum(vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), 0.0, 0.0);
    for (int k = 0; k < 8; ++k) {
        ivec3 o  = ivec3(k & 1, (k >> 1) & 1, (k >> 2) & 1);
        vec3  t  = mix(vec3(1.0) - f, f, vec3(o));
        float wt = t.x * t.y * t.z;
        if (wt > 0.0) addProbe(sum, min(base + o, last), wt, receiver, n, metres, least);
    }
    return sum;
}

// The eight probes round q, each by nearness and only as far as it sees q: those of the grid's cell
// `base` (f: where q is in it, 0..1).
void probeEight(vec3 q, vec3 n, ivec3 base, vec3 f, out vec4 cr, out vec4 cg, out vec4 cb, out vec4 cs) {
    bool  world = uProbeSlabs >= 4;
    ivec3 last  = ivec3(uProbeCount) - ivec3(1);
    vec3  metres = mix(vec3(0.0), 1.0 / max(uProbeInvSpan, vec3(1e-9)), greaterThan(uProbeInvSpan, vec3(0.0))) / max(uProbeCount - vec3(1.0), vec3(1.0));
    // Keep the full grid bias for interpolation. Test visibility halfway back to the
    // surface so the offset does not put a contact on the other side of a thin wall.
    vec3 receiver = world ? q - 0.5 * uProbeNormalOffset * n : q;
    ProbeSum near = probeCorners(receiver, n, base, f, last, metres, 0.0);
    float gain = uProbeReachInfo.z > 0.5 ? probeGain(near, world ? 0.01 : 0.25) : 1.0;
    cr = near.r * gain, cg = near.g * gain, cb = near.b * gain, cs = near.sky * gain;
    if (!world || uProbeReachInfo.z <= 0.5) return;
    float enough = smoothstep(0.0, kProbesFew, near.seen / max(near.all, 1e-6));
    if (enough >= 1.0) return;
    vec3     lifted = q + kProbesLift * min(metres.x, min(metres.y, metres.z)) * n;
    ProbeSum again = probeCorners(lifted, n, base, f, last, metres, kProbesHidden);
    gain = probeGain(again, 0.0);
    cr = mix(again.r * gain, cr, enough);
    cg = mix(again.g * gain, cg, enough);
    cb = mix(again.b * gain, cb, enough);
    cs = mix(again.sky * gain, cs, enough);
}

// Each local grid contains three RGB slabs and optionally a second lighting state.
// Clamp to cell centres to keep the sampler inside a single room and channel.
uniform int uBrickCount;
uniform vec4 uBrickCenter[8], uBrickHalf[8], uBrickSize[8];

vec4 brickSample(vec3 uv, float dz, float blend, bool delta, vec4 direction) {
    vec4 base = textureLod(uProbes, uv, 0.0);
    if (blend <= 0.0) return base;
    vec4 other = textureLod(uProbes, uv + vec3(0, 0, 3.0 * dz), 0.0);
    if (!delta) return mix(base, other, blend);
    // Evaluate both states before subtraction. Clamping a signed difference would
    // discard reductions in light on faces turned away from the opening.
    float before = max(dot(base, direction), 0.1 * base.x);
    float after = max(dot(other, direction), 0.1 * other.x);
    return vec4((after - before) * blend, 0, 0, 0);
}

float localGrid(vec3 point, vec3 normal, bool delta, out vec4 r, out vec4 g, out vec4 b) {
    r = g = b = vec4(0.0);
    for (int i = 0; i < uBrickCount; ++i) {
        vec4 center = uBrickCenter[i];
        if (delta && center.w <= 0.0) continue;
        // Bias only the coverage query toward the facing side of a boundary. Keep
        // the interpolation point fixed so a rotating normal cannot move a highlight.
        vec3 p = point - center.xyz;
        vec4 h = uBrickHalf[i];
        if (abs(p.y) >= h.y + 0.15 || max(abs(p.x), abs(p.z)) > h.x + h.z + 0.15) continue;
        float c = cos(h.w), s = sin(h.w);
        p.xz = mat2(c, s, -s, c) * p.xz;
        vec3 inward = normal;
        inward.xz = mat2(c, s, -s, c) * inward.xz;
        vec3 edge = h.xyz - abs(p) + 0.15 * max(-sign(p) * inward, vec3(0.0));
        float gap = min(edge.x, min(edge.y, edge.z));
        if (gap <= 0.0) continue;
        vec4 grid = uBrickSize[i];
        vec3 cell = clamp((0.5 + 0.5 * p / h.xyz) * grid.xyz, vec3(0.5), grid.xyz - 0.5);
        vec3 inv = 1.0 / vec3(textureSize(uProbes, 0));
        vec3 uv = (cell + vec3(0, 0, abs(grid.w))) * inv;
        float dz = grid.z * inv.z;
        vec4 direction = vec4(1.0, normal);
        r = brickSample(uv, dz, center.w, delta, direction);
        g = brickSample(uv + vec3(0, 0, dz), dz, center.w, delta, direction);
        b = brickSample(uv + vec3(0, 0, 2.0 * dz), dz, center.w, delta, direction);
        return smoothstep(0.0, min(0.15, min(h.x, min(h.y, h.z))), gap);
    }
    return 0.0;
}

// The probes' four numbers for each colour at worldPos, for a surface facing n (cs: a world
// volume's sky numbers, else 0). Returns how far the volume covers the point: 1 inside, 0 a cell
// outside.
float probeCoefficients4(vec3 worldPos, vec3 n, out vec4 cr, out vec4 cg, out vec4 cb, out vec4 cs) {
    cr = cg = cb = cs = vec4(0.0);
    if (uProbeOn == 0) return 0.0;
    vec3  q    = worldPos + n * uProbeNormalOffset;
    vec3  p    = (q - uProbeMin) * uProbeInvSpan;  // 0..1 from the first probe to the last
    vec3  cell = 1.0 / max(uProbeCount - vec3(1.0), vec3(1.0));
    vec3  in3  = min(p, vec3(1.0) - p) / cell + vec3(1.0);
    float w    = clamp(min(in3.x, min(in3.y, in3.z)), 0.0, 1.0);
    if (w <= 0.0) return 0.0;
    vec3  g    = clamp(p, vec3(0.0), vec3(1.0)) * (uProbeCount - vec3(1.0));
    ivec3 last = ivec3(uProbeCount) - ivec3(1);
    ivec3 base = min(ivec3(g), max(last - ivec3(1), ivec3(0)));
    vec3  f    = g - vec3(base);
    if (uBrickCount > 0) {
        vec4 r, g, b;
        float local = localGrid(q, n, false, r, g, b);
        if (local < 1.0) probeEight(q, n, base, f, cr, cg, cb, cs);
        cr = mix(cr, r, local);
        cg = mix(cg, g, local);
        cb = mix(cb, b, local);
        cs *= 1.0 - local;
        return w;
    }
    probeEight(q, n, base, f, cr, cg, cb, cs);
    return w;
}
float probeCoefficients(vec3 worldPos, vec3 n, out vec4 cr, out vec4 cg, out vec4 cb) {
    vec4 cs;
    return probeCoefficients4(worldPos, n, cr, cg, cb, cs);
}

// The irradiance the probes give a surface at worldPos facing n, and `ambient`, the light there
// from all round. Returns how far the volume covers the point. (A world volume: the bounce only.)
float lightProbes(vec3 worldPos, vec3 n, out vec3 irradiance, out vec3 ambient) {
    vec4  r, g, b;
    float w = probeCoefficients(worldPos, n, r, g, b);
    ambient    = vec3(r.x, g.x, b.x);
    irradiance = max(ambient + vec3(dot(r.yzw, n), dot(g.yzw, n), dot(b.yzw, n)), ambient * 0.1);
    return w;
}

// What lights a point facing n from all round, where `skyLight` is what the sky alone would give
// it (in the same units: irradiance over pi): the probes' light in its place, or, in a world
// volume, the sky cut by how much of it is seen there plus the light bounced off what stands round.
vec3 probeLight(vec3 worldPos, vec3 n, vec3 skyLight) {
    vec4  r, g, b, s;
    float w = probeCoefficients4(worldPos, n, r, g, b, s);
    if (w <= 0.0) return skyLight;
    vec3 ambient = vec3(r.x, g.x, b.x);
    vec3 e       = max(ambient + vec3(dot(r.yzw, n), dot(g.yzw, n), dot(b.yzw, n)), ambient * 0.1);
    if (uProbeSlabs >= 4) return skyLight * mix(1.0, probeSeen(s, n), w) + e * (w / 3.14159265);
    return mix(skyLight, e * (1.0 / 3.14159265), w);
}

#ifdef SE_BAKED
bool bakedHere = false;  // this surface has baked light (baked_light.glsl): model.frag adds it by itself, and nothing that stands still adds to it
#endif
// -----------------------------------------------------------------------------
// Local reflections: a room's own picture of itself (a cubemap made at one point
// of it, blurred by roughness as the sky's is), shown on what is inside the
// room's box. The reflected ray is followed to the box's wall and the picture is
// read from there, so that a floor mirrors the wall that stands on it and not a
// wall far away (parallax-corrected, "box projected"). Where boxes overlap the
// first of the list shows.
// -----------------------------------------------------------------------------
#define MAX_REFLECTION_PROBES 16
uniform int  uReflCount;                              // 0: none
layout(binding = 19) uniform samplerCubeArray uReflMaps;  // every room's picture, one after the other
uniform vec4 uReflMin[MAX_REFLECTION_PROBES];         // the box's low corner; w: the map's last mip
uniform vec4 uReflMax[MAX_REFLECTION_PROBES];         // its high corner; w: m outside it over which it fades
uniform vec4 uReflPos[MAX_REFLECTION_PROBES];         // where the picture was made; w: the ambient luma there (0: not known)

// The room's light arriving along `r` at worldPos, for a surface of this roughness, already
// times how far a box covers the point (returned: 0 none, 1 wholly). `ambientRef`: the ambient
// luma where the picture was made, weighted the same way.
float localReflection(vec3 worldPos, vec3 r, float perceptualRoughness, out vec3 radiance, out float ambientRef) {
    radiance   = vec3(0.0);
    ambientRef = 0.0;
    float total = 0.0;
    for (int i = 0; i < uReflCount && i < MAX_REFLECTION_PROBES; ++i) {
        vec3  lo = uReflMin[i].xyz, hi = uReflMax[i].xyz;
        vec3  in3 = min(worldPos - lo, hi - worldPos);
        float w   = clamp(1.0 + min(in3.x, min(in3.y, in3.z)) / max(uReflMax[i].w, 1e-3), 0.0, 1.0) * (1.0 - total);
        if (w <= 0.0) continue;
        vec3  p   = clamp(worldPos, lo, hi);
        vec3  d   = vec3(abs(r.x) > 1e-5 ? r.x : 1e-5, abs(r.y) > 1e-5 ? r.y : 1e-5, abs(r.z) > 1e-5 ? r.z : 1e-5);
        vec3  t3  = max((hi - p) / d, (lo - p) / d);
        float t   = max(min(t3.x, min(t3.y, t3.z)), 0.0);
        vec3  dir = p + r * t - uReflPos[i].xyz;
        radiance   += textureLod(uReflMaps, vec4(dir, float(i)), perceptualRoughness * uReflMin[i].w).rgb * w;
        ambientRef += uReflPos[i].w * w;
        total      += w;
    }
    return total;
}

// -----------------------------------------------------------------------------
// Reflections of what is on the screen. A room's picture is taken from one point
// and laid on the room's walls: what stands in the room (a ball on a table, a
// chair on a polished floor) is mirrored in the wrong place, or not at all, most
// of all where two things touch. Here the reflected ray is walked through this
// frame's depth; where it meets a surface that is on the screen, the colour that
// surface had in the last frame is what is mirrored. Smooth surfaces only (a
// rough one mirrors a blur of everything, which the room's picture gives).
// -----------------------------------------------------------------------------
// This frame's depth (unit 27), uSsrViewProj, uSsrProj and ssrSceneAhead are contact_shadow.glsl's.
#include "contact_shadow.glsl"
uniform int  uSsrOn;                                  // 0: none
uniform float uSsrSharp;                              // 1: a rough surface's reflection is not blurred (to compare)
layout(binding = 26) uniform sampler2D uSsrHistory;   // the last frame's picture, before the lens
layout(binding = 28) uniform sampler2D uSsrNormal;    // this frame's normals; w - 1: how much of a mirror the surface is
layout(binding = 29) uniform sampler2D uSsrAlbedo;    // ... and its colours
uniform mat4 uSsrPrevViewProj;                        // ... and in the last frame


// Walks the ray from `from` along r through this frame's depth. True where it meets something
// that is on the screen: `hit`, how far along; `gap`, how far behind the screen's surface there
// the point found lies; `uv`, where on the screen. Strides grow with the way gone (2.5 cm at
// first), each pixel starting a little further or nearer than the next (`grain`): the steps then
// show as a fine grain, not as bands.
const float kSsrFurthest = 14.0;  // m: what a ray meets further off is not trusted at all (screenReflection)
bool ssrMarch(vec3 from, vec3 r, float grain, out float hit, out float gap, out vec2 uv) {
    hit = 0.0, gap = 0.0, uv = vec2(0.0);
    int   traced = 0;
    // (The projection is linear: the point t along the ray is at c0 + cr t on the screen, two
    // products for the whole ray instead of one a step.)
    vec4 c0 = uSsrViewProj * vec4(from, 1.0), cr = uSsrViewProj * vec4(r, 0.0);
    // (From about a pixel's width on, far off: shorter first steps read the same pixel over and over.)
    float stride = max(0.025, c0.w * 0.001), before = 0.0, t = 0.02 + stride * grain;
    for (int i = 0; i < 48 && before < kSsrFurthest;) {
        // The next four places the walk goes to if nothing turns it, their depths read together, as
        // Unreal's screen traces read theirs four at a time (SSRT_SAMPLE_BATCH_SIZE): the reads are
        // in flight at once, not each waiting for the last. Then each place in turn as before; a
        // place that turns the walk (off the screen) drops the rest. A step uses its read only where
        // it stands exactly where it was foreseen.
        vec4 ahead, foreseen;
        {
            float tt = t, ss = stride;
            for (int j = 0; j < 4; ++j) {
                if (j > 0) {
                    ss *= 1.14;
                    tt += ss;
                }
                vec4 clip   = c0 + cr * tt;
                foreseen[j] = tt;
                ahead[j]    = ssrSceneAhead(clamp(clip.xy / max(clip.w, 1e-4) * 0.5 + 0.5, vec2(0.0), vec2(1.0)));
            }
        }
        for (int j = 0; j < 4 && i < 48; ++j, ++i) {
            vec4 clip = c0 + cr * t;
            vec2 at   = clip.xy / max(clip.w, 1e-4) * 0.5 + 0.5;
            if (clip.w <= 0.02 || any(lessThan(at, vec2(0.0))) || any(greaterThan(at, vec2(1.0)))) {
                // Off the screen. What the ray meets may yet be on it, short of the edge, between
                // this step and the last: stepped again from there, shorter (else where the screen's
                // reflection gives way to the room's picture is as ragged as the steps are long).
                if (stride < 0.01) return false;
                stride *= 0.25;
                t = before + stride;
                ++i;
                break;
            }
            float behind = clip.w - (t == foreseen[j] ? ahead[j] : ssrSceneAhead(at));
            if (behind > 0.0) {
                // Behind what the screen shows there. Met it, unless it is far behind (a ball's far
                // side is not on the screen either: within 40 cm its near side stands for it).
                if (behind > stride * 1.5 + 0.4) {
                    // Far behind: the ray went behind something, and met it on its hidden side or
                    // passed it by. The shapes that stand still say which (traced_shadow.glsl); met,
                    // its near side stands for it; passed by, the walk goes on. (Without them, a
                    // floor mirroring a ball showed the room through the ball's underside, streak by
                    // streak, where the rays passed under its near side.)
                    if (uOccluderCount <= 0 || traced >= 3) return false;
                    ++traced;
                    if (occludedStatic(from + r * before, from + r * t)) {
                        hit = t, gap = 0.0, uv = at;
                        return true;
                    }
                    before = t;
                    stride *= 1.14;
                    t += stride;
                    continue;
                }
                float lo = before, hi = t;
                for (int k = 0; k < 6; ++k) {
                    float mid = 0.5 * (lo + hi);
                    vec4  c   = c0 + cr * mid;
                    if (c.w - ssrSceneAhead(c.xy / c.w * 0.5 + 0.5) > 0.0) hi = mid;
                    else lo = mid;
                }
                vec4 c = c0 + cr * hi;
                uv     = c.xy / c.w * 0.5 + 0.5;
                gap    = c.w - ssrSceneAhead(uv);  // how far behind, once found
                hit    = hi;
                return true;
            }
            before = t;
            stride *= 1.14;
            t += stride;
        }
    }
    return false;
}

#ifdef SE_FEW_TEXTURES
vec4 screenReflection(vec3 worldPos, vec3 n, vec3 r, float perceptualRoughness) { return vec4(0.0); }
#else
// The colour a point of the world had on the screen in the last frame, and how far to trust it
// (it fades out towards the screen's edges).
bool ssrHistory(vec3 p, float spread, out vec3 seen, out float trust) {
    seen = vec3(0.0), trust = 0.0;
    vec4 then = uSsrPrevViewProj * vec4(p, 1.0);
    if (then.w <= 0.02) return false;
    vec2 was  = then.xy / then.w * 0.5 + 0.5;
    vec2 edge = smoothstep(vec2(0.0), vec2(0.06), was) * smoothstep(vec2(0.0), vec2(0.06), vec2(1.0) - was);
    // `spread`: how wide, in radians seen from p's mirror... as a width at p over its distance
    // from the eye: that many pixels of the picture are averaged (its smaller copies).
    float pixels = spread / max(then.w, 0.05) * 0.5 * float(textureSize(uSsrHistory, 0).y) * max(uSsrProj.z, 1.0);
    seen      = textureLod(uSsrHistory, was, clamp(log2(max(pixels, 1.0)), 0.0, 5.0)).rgb;
    if (any(isnan(seen)) || any(isinf(seen))) return false;
    trust = edge.x * edge.y;
    return true;
}

// rgb: the light arriving along r at worldPos from what is on the screen; a: how far to trust it
// (0: the ray met nothing that is on the screen).
vec4 screenReflection(vec3 worldPos, vec3 n, vec3 r, float perceptualRoughness) {
    if (uSsrOn == 0 || perceptualRoughness > 0.45 || dot(r, n) <= 0.0) return vec4(0.0);
    float grain = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    vec3  from  = worldPos + n * 0.015;
    float hit, gap, trust;
    vec2  uv;
    vec3  seen;
    if (uShadeTurn > 0.5 && uSsrSharp < 0.5) {
        float phi = 6.2831853 * fract(grain + uShadeTurn * 0.618034);
        vec3 axis = abs(r.z) < 0.999 ? vec3(0, 0, 1) : vec3(1, 0, 0);
        vec3 t = normalize(cross(axis, r));
        float radius = 1.5 * perceptualRoughness * perceptualRoughness;
        r = normalize(r + radius * (cos(phi) * t + sin(phi) * cross(r, t)));
        if (dot(r, n) <= 0.0) return vec4(0.0);
    }
    if (!ssrMarch(from, r, grain, hit, gap, uv)) return vec4(0.0);
    // A rough surface mirrors a blur: each point of it, a cone of directions round r, wider the
    // rougher (about its roughness squared, in radians) and so wider the further off what it
    // mirrors is: a chair's leg is sharp where it meets a waxed floor and soft higher up.
    float alpha = perceptualRoughness * perceptualRoughness;
    if (!ssrHistory(from + r * hit, uSsrSharp > 0.5 ? 0.0 : hit * alpha * 1.4, seen, trust)) return vec4(0.0);
    trust *= (1.0 - smoothstep(0.1, 0.40, perceptualRoughness)) * (1.0 - smoothstep(8.0, kSsrFurthest, hit)) * (1.0 - smoothstep(0.15, 0.45, gap));
    // A mirror's colour on the screen is what it shows the eye, not what it shows this ray:
    // chrome on a polished floor mirrored the floor mirroring the chrome, frame after frame, the
    // light of neither ever coming in, down to black. There the ray is followed one bounce
    // further: through the screen again, else to the room's picture (which follows mirrors).
    vec4  nm     = textureLod(uSsrNormal, uv, 0.0);
    float mirror = clamp(nm.w - 1.0, 0.0, 1.0);
    if (mirror > 0.0 && dot(nm.xyz, nm.xyz) > 0.25) {
        vec3  m  = normalize(nm.xyz), p = from + r * hit;
        vec3  r2 = reflect(r, m), room;
        float ref;
        float wr    = localReflection(p, r2, 0.0, room, ref);
        vec3  there = room + seen * (1.0 - wr);
        float hit2, gap2, trust2;
        vec2  uv2;
        vec3  seen2;
        if (dot(r2, m) > 0.0 && ssrMarch(p + m * 0.015, r2, grain, hit2, gap2, uv2) && ssrHistory(p + m * 0.015 + r2 * hit2, 0.0, seen2, trust2)) {
            // ... but not another mirror's colour on the screen: that is the eye's view again.
            float other = clamp(textureLod(uSsrNormal, uv2, 0.0).w - 1.0, 0.0, 1.0);
            there = mix(there, seen2, trust2 * (1.0 - smoothstep(8.0, kSsrFurthest, hit2)) * (1.0 - smoothstep(0.15, 0.45, gap2)) * (1.0 - other));
        }
        // The metal's colour, whiter towards grazing (Schlick).
        vec3 f0 = textureLod(uSsrAlbedo, uv, 0.0).rgb;
        float c = clamp(dot(-r, m), 0.0, 1.0), c5 = pow(1.0 - c, 5.0);
        seen = mix(seen, (f0 + (1.0 - f0) * c5) * there, mirror * (1.0 - smoothstep(0.08, 0.28, perceptualRoughness)));
    }
    return vec4(min(seen, vec3(16.0)), trust);
}
#endif
// The indirect light of a surface. `skyDiffuse` and `skySpecular` are what the sky gives it (the
// environment map, as if nothing stood between). Where a probe volume covers the point, the
// probes' light takes the diffuse part's place and the sky's reflection is cut down to how open
// to the sky the place is; a reflection of the room's own light is added: the room's picture
// where a local reflection covers the point (times `mirrored`, the share of its surroundings the
// surface reflects), else a soft one from the probes (times `specularColor`). `baked`: the
// surface's own baked light (rgb: irradiance; a: 1 where it has one), which then stands for the
// probes'. `skyOpen` (1 with no volume) is that openness, for whatever else comes from the sky.
// Light bounced off what is not baked (what moves), worked out from the picture before the
// scene is drawn (BouncePass): what falls on the surface from there.
layout(binding = 30) uniform sampler2D uBounce;
// The light the ground in the open sends back up (SceneRenderer::SetGroundBounce): what falls on it
// from the sun and the sky, times its colour. The sky's picture knows nothing of the level's own
// ground (it shows a dark forest floor): without this, whatever faces away from the sun under an
// open sky is lit by the sky's upper half alone and comes out near black. Zero: none.
uniform vec3 uGroundBounce;
SE_PASS_FACT(vec2, uBounceTexel, vec2(0.0));  // one over the picture's size (0: none)
// The baked light (surfaces, probes) times xyz where w is 1 (SceneRenderer::SetBakedLightScale):
// light baked under one sun, dimmed and tinted as the day turns. 0 (not set): as baked.
uniform vec4 uBakedScale;
#include "local_gi.glsl"

vec3 indirectWithProbes(vec3 skyDiffuse, vec3 skySpecular, vec3 worldPos, vec3 n, vec3 reflected, vec3 diffuseColor, vec3 specularColor, vec3 mirrored,
                        float perceptualRoughness, vec4 baked, out float skyOpen) {
    skyOpen = 1.0;
    vec3  e = baked.rgb, ambient = baked.rgb, er = baked.rgb;
    float w = baked.a;
    // A world volume: how much of the sky is seen facing n, along the reflection, and from all round.
    bool  world = false;
    float seenN = 1.0, seenR = 1.0, seenAll = 1.0;
    if (baked.a < 0.5) {
        vec4 cr, cg, cb, cs;
        w = probeCoefficients4(worldPos, n, cr, cg, cb, cs);
        ambient = vec3(cr.x, cg.x, cb.x);
        e       = max(ambient + vec3(dot(cr.yzw, n), dot(cg.yzw, n), dot(cb.yzw, n)), ambient * 0.1);
        er      = max(ambient + vec3(dot(cr.yzw, reflected), dot(cg.yzw, reflected), dot(cb.yzw, reflected)), ambient * 0.1);
        if (uProbeSlabs >= 4 && w > 0.0) {
            world   = true;
            seenN   = probeSeen(cs, n);
            seenR   = probeSeen(cs, reflected);
            seenAll = clamp(cs.x / max(uProbeSkyOpen.x, 1e-6), 0.0, 1.0);
        }
    }
    // (The light only: `ambient` still says how open the place is, for the sky's reflection.)
    if (uBakedScale.w > 0.5) {
        e  *= uBakedScale.xyz;
        er *= uBakedScale.xyz;
    }
    vec3  room;
    float roomRef;
    float wRoom = localReflection(worldPos, reflected, perceptualRoughness, room, roomRef);
    if (wRoom > 0.0) {
        // The picture was made at one point of the room: a corner darker or lighter than that
        // point reflects it darker or lighter by as much (the baked light says by how much).
        float there = roomRef / wRoom;
        float k     = (w > 0.0 && there > 1e-4) ? mix(1.0, clamp(probeLuma(ambient) / there, 0.0, 2.0), w) : 1.0;
        room *= mirrored * k;
    }
    vec3 diffuse = skyDiffuse, far = skySpecular, soft = vec3(0.0);
    if (world) {
        // The sky the game draws, cut by how much of it is seen; and the light the walls and the
        // ground round send, which the sky's picture knows nothing of.
        skyOpen = mix(1.0, seenAll, w);
        diffuse = skyDiffuse * mix(1.0, seenN, w) + diffuseColor * e * (w / 3.14159265);
        far     = skySpecular * mix(1.0, seenR, w);
        soft    = er * (1.0 / 3.14159265) * specularColor * w;
    } else if (w > 0.0) {
        float open = uProbeSkyRef > 0.0 ? clamp(probeLuma(ambient) / uProbeSkyRef, 0.0, 1.0) : 1.0;
        skyOpen    = mix(1.0, open, w);
        diffuse    = mix(skyDiffuse, diffuseColor * e * (1.0 / 3.14159265), w);
        far        = skySpecular * skyOpen;
        soft       = er * (1.0 / 3.14159265) * specularColor * w;
    }
    // From the half of all directions below the horizon: all of it for a face looking down, half
    // for a wall, none for one looking up. Only where no baked light covers the point (that has
    // its own bounce), and under the sky.
    diffuse += diffuseColor * uGroundBounce * ((1.0 - w) * skyOpen * 0.5 * (1.0 - n.y) * (1.0 / 3.14159265));
#ifdef SE_BAKED
    if (bakedHere) diffuse = vec3(0.0);
#endif
    if (uBounceTexel.x > 0.0) diffuse += diffuseColor * textureLod(uBounce, gl_FragCoord.xy * uBounceTexel, 0.0).rgb * (1.0 / 3.14159265);
    // What the surface mirrors: the surroundings (the room's picture, the sky), or, where the
    // reflected ray meets something that is on the screen, that.
    // Light that moves, bounced (a torch's): on top of all the rest, which knows nothing of it.
    vec3  giFacingN = vec3(0.0), giMirrored = vec3(0.0), giLater;
    float giMirrorOpen;
    bool  giFound;
    vec4  giOnce = giFirst(n, giMirrorOpen, giLater, giFound);
    // With the first bounce summed for the picture (LocalGiPass::First), the later ones come
    // read with it; else, or where the picture's depth has nothing of this surface, from the
    // probes here.
    if (giFound) giFacingN = giMirrored = giLater;
    else localGi(worldPos, n, reflected, giFacingN, giMirrored);
    // (What a surface mirrors of that light: the light as it falls on the surface, less the
    // further the mirrored way leans off the surface's own, and less what its neighbours hide
    // of that way. Given whole, a body's edge, which mirrors what is behind it, was drawn with a
    // bright line round it.)
    float giLean = giFound ? max(dot(n, reflected), 0.0) : 1.0;
    giMirrored = (giMirrored * giOnce.a * giLean + giOnce.rgb * max(dot(n, reflected), 0.0)) * giMirrorOpen;
    giFacingN  = giFacingN * giOnce.a + giOnce.rgb;
    diffuse += diffuseColor * giFacingN * (1.0 / 3.14159265);
    vec3 mirror = (far + soft) * (1.0 - wRoom) + room + specularColor * giMirrored * (1.0 / 3.14159265);
    vec4 seen   = screenReflection(worldPos, n, reflected, perceptualRoughness);
    if (seen.a > 0.0) mirror = mix(mirror, seen.rgb * mirrored, seen.a);
    return diffuse + mirror;
}

#endif
