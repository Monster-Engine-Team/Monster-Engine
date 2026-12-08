#ifndef LOCAL_GI_GLSL
#define LOCAL_GI_GLSL
// =============================================================================
// Light that moves, bounced (LocalGiPass): two boxes of probes round the player,
// a fine one inside a coarse one, each probe holding the bounced light arriving
// there as four numbers a colour (its mean and its lean each way) and a tile of
// how far it sees each way. A point reads the eight probes round it, each only as
// far as it sees the point: the light of a wall's far side stays on its far side.
// Needs probeOct (scene_light.glsl). uGiOn is 0 unless the renderer sets it.
// =============================================================================
#include "traced_shadow.glsl"
layout(binding = 32) uniform sampler2DArray uGiCoef;  // layers: red, green, blue; a probe at (x + z * nx, y + level * ny)
layout(binding = 33) uniform sampler2D uGiReach;      // a tile a probe, laid out the same way: mean distance, mean of its square
uniform int  uGiOn;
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
            // The probe's own reach that way ends short of the point: something may stand between.
            // Where the reach's mean and spread (Chebyshev's bound) say the point is well hidden,
            // it is; else a ray from the point to the probe through the world decides. (The bound
            // alone let 1% of a lit probe's light through a 4 cm wall to the floor at its foot on
            // the far side: a thin bright line along the seam.)
            else if (dist > m.x && m.x < 0.98 * far) {
                float var = abs(m.y - m.x * m.x), d = dist - m.x, c3 = var / (var + d * d);
                sees = c3 * c3 * c3 < 1e-4 ? 0.0 : (occludedStatic(q, q - to) ? 0.0 : 1.0);
            }
            float wrap = (dot(-dir, n) + 1.0) * 0.5;
            wt *= wrap * wrap + 0.2;
        }
        cr += (wt * sees) * texelFetch(uGiCoef, ivec3(cell, 0), 0);
        cg += (wt * sees) * texelFetch(uGiCoef, ivec3(cell, 1), 0);
        cb += (wt * sees) * texelFetch(uGiCoef, ivec3(cell, 2), 0);
        total += wt * sees;
        whole += wt;
    }
    // Where few of the probes see the point their light is not made up to a whole: a place no
    // probe sees comes out dark, never lit by the far side of its wall.
    float k = 1.0 / max(max(total, 0.25 * whole), 1e-6);
    cr *= k, cg *= k, cb *= k;
    return cover;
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
