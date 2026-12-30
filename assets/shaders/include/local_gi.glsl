#ifndef LOCAL_GI_GLSL
#define LOCAL_GI_GLSL
#include "fragment_place.glsl"
// =============================================================================
// Light that moves, bounced (LocalGiPass): two boxes of probes round the player,
// a fine one inside a coarse one, each probe holding the bounced light arriving
// there as four numbers a colour (its mean and its lean each way) and a tile of
// how far it sees each way. A point reads the eight probes round it, each only as
// far as it sees the point: the light of a wall's far side stays on its far side.
// Needs probeOct (scene_light.glsl). uGiOn is 0 unless the renderer sets it.
// =============================================================================
#include "traced_shadow.glsl"
#ifdef SE_FEW_TEXTURES
vec4 giFirst(vec3 n, out float mirror, out vec3 later, out bool found) {
    mirror = 1.0, later = vec3(0.0), found = false;
    return vec4(0.0, 0.0, 0.0, 1.0);
}
void localGi(vec3 worldPos, vec3 n, vec3 r, out vec3 facing, out vec3 mirrored) { facing = mirrored = vec3(0.0); }
#else
layout(binding = 32) uniform sampler2DArray uGiCoef;  // layers: red, green, blue; a probe at (x + z * nx, y + level * ny)
layout(binding = 33) uniform sampler2D uGiReach;      // a tile a probe, laid out the same way: mean distance, mean of its square
#include "pass_facts.glsl"
SE_LOCAL_GI_FACT(int, uGiOn, 0);
uniform int  uGiBase;       // the first of the three layers read: 0 all the bounced light, 3 what came after the first bounce
uniform vec4 uGiOrigin[2];  // xyz: a level's first probe; w: m between its probes
uniform vec4 uGiInfo;       // xyz: probes along x, y, z; w: texels to a tile's side
uniform vec4 uGiReachMax;   // x, y: the furthest a probe of each level measures; z: m off the surface a point reads at

// The light falling on a face looking along n, from a probe's four numbers of one colour: the
// mean over every way a face could look, and half the sum of each light times its direction.
// One lamp alone comes out as its light times ((1 + cos) / 2)^3, which is near the cosine it
// should be and never below zero; light from all round comes out even.
float giFacing(vec4 c, vec3 n) {
    if (c.x <= 1e-9) return 0.0;
    vec3  lean  = c.yzw * 0.5;
    float len   = length(lean);
    float ratio = min(len / c.x, 1.0);
    float q     = 0.5 * (1.0 + dot(lean / max(len, 1e-9), n));
    float p     = 1.0 + 2.0 * ratio;
    float a     = (1.0 - ratio) / (1.0 + ratio);
    return c.x * (a + (1.0 - a) * (p + 1.0) * pow(max(q, 0.0), p));
}

// One level's numbers at q for a face looking along n. Returns how far the level covers q (it
// fades over its outer cell).
float giLevel(int level, vec3 q, vec3 n, out vec4 cr, out vec4 cg, out vec4 cb) {
    cr = cg = cb = vec4(0.0);
    vec3  count = uGiInfo.xyz;
    float gap   = uGiOrigin[level].w;
    vec3  g     = (q - uGiOrigin[level].xyz) / gap;
    vec3  edge  = min(g, count - vec3(1.0) - g);
    float cover = clamp(min(edge.x, min(edge.y, edge.z)), 0.0, 1.0);
    if (cover <= 0.0) return 0.0;
    ivec3 base  = ivec3(clamp(floor(g), vec3(0.0), count - vec3(2.0)));
    vec3  f     = clamp(g - vec3(base), vec3(0.0), vec3(1.0));
    int   nx    = int(count.x + 0.5), ny = int(count.y + 0.5);
    float tile  = uGiInfo.w, far = level == 0 ? uGiReachMax.x : uGiReachMax.y;
    vec2  atlas = vec2(textureSize(uGiReach, 0));
    float total = 0.0, whole = 0.0;
    for (int k = 0; k < 8; ++k) {
        ivec3 o  = ivec3(k & 1, (k >> 1) & 1, (k >> 2) & 1);
        vec3  t  = mix(vec3(1.0) - f, f, vec3(o));
        float wt = t.x * t.y * t.z;
        if (wt <= 0.0) continue;
        ivec3 c    = base + o;
        ivec2 cell = ivec2(c.x + c.z * nx, c.y + level * ny);
        ivec2 held = cell;
#ifdef GI_HELD_SHIFT
        // (The probes' light read where the box stood when it was summed: local_gi_gather.frag,
        // reading the last frame's while the box may have moved since.)
        ivec3 was = c + GI_HELD_SHIFT(level);
        if (any(lessThan(was, ivec3(0))) || any(greaterThanEqual(was, ivec3(count + 0.5)))) continue;
        held = ivec2(was.x + was.z * nx, was.y + level * ny);
#endif
        vec3  to   = q - (uGiOrigin[level].xyz + vec3(c) * gap);
        float dist = length(to);
        vec3  dir  = dist > 1e-3 ? to / dist : vec3(0.0, 1.0, 0.0);
        vec2  m    = textureLod(uGiReach, (vec2(cell) * tile + clamp(probeOct(dir) * tile, vec2(0.5), vec2(tile - 0.5))) / atlas, 0.0).rg;
        if (m.x < 0.0) continue;  // inside something
        float sees = 1.0;
        if (dist > 1e-3) {
            // A probe behind the surface itself (past its plane by more than the point is off it)
            // does not see it.
            if (dot(-to, n) < -uGiReachMax.z - 0.02) sees = 0.0;
            // Else a ray from the point to the probe through the world decides, always. (Asked
            // only where the probe's own reach that way, a mean over a wide angle, ended short of
            // the point, a hidden probe lit everything nearer than that mean: an arc on the wall
            // round it. Skipped where the mean less twice its spread was longer, hidden probes
            // still got in and the wall behind a pillar read 0.66 where the traced reference has
            // 0.77. The mean and spread used to call a point hidden, Chebyshev's bound, let 1% of
            // a lit probe's light through a 4 cm wall.)
            // (Not even for the probes' own feedback, where the rays cost 0.7 ms: without them
            // 0.4% of the room's light reached the chamber behind the 4 cm wall.)
            else if (occludedStatic(q, q - to)) sees = 0.0;
            float wrap = (dot(-dir, n) + 1.0) * 0.5;
            wt *= wrap * wrap + 0.2;
        }
        cr += (wt * sees) * texelFetch(uGiCoef, ivec3(held, uGiBase), 0);
        cg += (wt * sees) * texelFetch(uGiCoef, ivec3(held, uGiBase + 1), 0);
        cb += (wt * sees) * texelFetch(uGiCoef, ivec3(held, uGiBase + 2), 0);
        total += wt * sees;
        whole += wt;
    }
    // Where few of the probes see the point their light is not made up to a whole: a place no
    // probe sees comes out dark, never lit by the far side of its wall.
    float k = 1.0 / max(max(total, 0.25 * whole), 1e-6);
    cr *= k, cg *= k, cb *= k;
    return cover;
}

// The first bounce, summed point by point at half the picture's size (local_gi_first.frag): rgb
// the light falling on the surface, a how far ahead of the eye. Read from the texels round this
// fragment that lie as far ahead as it does (a body's edge does not take the wall's behind it).
layout(binding = 34) uniform sampler2D uGiFirst;
layout(binding = 35) uniform sampler2D uGiOpen;  // r, a: the shares of the light from all round and of what is mirrored that pass what moves; g, b: the normal there, folded
layout(binding = 36) uniform sampler2D uGiLater;  // rgb: the bounces after the first, as the probes hold them there
vec3 giOctDir(vec2 e) {
    e = e * 2.0 - 1.0;
    vec3 v = vec3(e, 1.0 - abs(e.x) - abs(e.y));
    if (v.z < 0.0) v.xy = (vec2(1.0) - abs(v.yx)) * vec2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
    return normalize(v);
}
SE_LOCAL_GI_FACT(vec2, uGiFirstTexel, vec2(0.0));  // one over the picture's size (0: none, and the probes hold every bounce)
// rgb the first bounce; a the share of the later ones that passes what moves; `mirror`: the same
// for what the surface mirrors.
// `later`: the bounces after the first. `found`: false where no texel lies on this surface (glass,
// what is drawn after the picture's depth was taken): the caller reads the probes itself.
vec4 giFirst(vec3 n, out float mirror, out vec3 later, out bool found) {
    mirror = 1.0, later = vec3(0.0), found = false;
    if (uGiFirstTexel.x <= 0.0) return vec4(0.0, 0.0, 0.0, 1.0);
    ivec2 size  = textureSize(uGiFirst, 0);
    vec2  st    = gl_FragCoord.xy * uGiFirstTexel * vec2(size) - 0.5;
    ivec2 base  = ivec2(floor(st));
    vec2  f     = st - vec2(base);
    float here  = SE_AHEAD;
    vec4  sum   = vec4(0.0), nearest = vec4(0.0, 0.0, 0.0, 1.0);
    float total = 0.0, least = 1e9, msum = 0.0, mnear = 1.0;
    vec3  lsum  = vec3(0.0);
    for (int k = 0; k < 4; ++k) {
        ivec2 o = ivec2(k & 1, k >> 1);
        ivec2 at = clamp(base + o, ivec2(0), size - 1);
        vec4  t  = texelFetch(uGiFirst, at, 0);
        vec4  on = texelFetch(uGiOpen, at, 0);
        vec4  v  = vec4(t.rgb, on.r);
        float off = abs(t.a - here);
        // (A texel of the same surface: as far ahead, and facing the same way. The light falling
        // on two faces of one box differs as their normals do.)
        float same = max(dot(giOctDir(on.gb), n), 0.0);
        float w = mix(1.0 - f.x, f.x, float(o.x)) * mix(1.0 - f.y, f.y, float(o.y)) * exp(-off / (0.04 + 0.02 * here)) * same * same * same * same;
        sum += v * w, msum += on.a * w, lsum += texelFetch(uGiLater, at, 0).rgb * w, total += w;
        if (off < least) least = off, nearest = v, mnear = on.a;
    }
    mirror = msum / max(total, 1e-6), later = lsum / max(total, 1e-6), found = true;
    if (total > 0.2) return sum / total;
    // None of the four lies on this fragment's surface (the edge of something thin, a quarter of
    // the picture's size away from its texels): the sixteen round it, by how far ahead alone.
    sum = vec4(0.0), total = 0.0, msum = 0.0, lsum = vec3(0.0);
    for (int k = 0; k < 16; ++k) {
        ivec2 at = clamp(base + ivec2(k & 3, k >> 2) - 1, ivec2(0), size - 1);
        vec4  t  = texelFetch(uGiFirst, at, 0);
        vec4  on = texelFetch(uGiOpen, at, 0);
        float same = max(dot(giOctDir(on.gb), n), 0.0);
        float w  = exp(-abs(t.a - here) / (0.04 + 0.02 * here)) * (same * same * same * same + 1e-3);
        sum += vec4(t.rgb, on.r) * w, msum += on.a * w, lsum += texelFetch(uGiLater, at, 0).rgb * w, total += w;
    }
    found  = total > 1e-4;
    mirror = found ? msum / total : mnear, later = found ? lsum / total : vec3(0.0);
    return found ? sum / total : nearest;
}

// The bounced light falling on a face at worldPos looking along n, and on one looking along r
// (what a rough surface mirrors of it).
void localGi(vec3 worldPos, vec3 n, vec3 r, out vec3 facing, out vec3 mirrored) {
    facing = mirrored = vec3(0.0);
    if (uGiOn == 0) return;
    vec3  q = worldPos + n * uGiReachMax.z;
    vec4  cr, cg, cb;
    float fine = giLevel(0, q, n, cr, cg, cb);
    if (fine > 0.0) {
        facing   = vec3(giFacing(cr, n), giFacing(cg, n), giFacing(cb, n));
        mirrored = vec3(giFacing(cr, r), giFacing(cg, r), giFacing(cb, r));
    }
    if (fine < 1.0) {
        float coarse = giLevel(1, q, n, cr, cg, cb);
        facing   = mix(vec3(giFacing(cr, n), giFacing(cg, n), giFacing(cb, n)) * coarse, facing, fine);
        mirrored = mix(vec3(giFacing(cr, r), giFacing(cg, r), giFacing(cb, r)) * coarse, mirrored, fine);
    }
}
#endif

#endif
