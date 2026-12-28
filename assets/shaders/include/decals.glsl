#ifndef DECALS_GLSL
#define DECALS_GLSL
#include "fragment_place.glsl"
// =============================================================================
// Marks laid over what stands still (SceneRenderer::SetDecals): a bullet's hole,
// a stain, a tyre's skid, spilt blood, the soot of a blast. Each is a flat box in the world; a surface inside it
// takes the mark's colour and roughness where the mark's shape, drawn here from
// its two coordinates across the box, says so. The light then falls on the mark
// as on the rest of the surface (it is the surface's own colour that changes).
// uDecalCount is 0 unless the renderer sets it.
// =============================================================================

#define MAX_DECALS 1024
uniform int  uDecalCount;
uniform int  uDecalCells;   // 1: the marks are sorted into the view's cells (binding 9)
uniform vec2 uDecalScreen;  // the picture's size in pixels
// Four vec4 a mark: xyz its centre, w its kind (0 a hole, 1 a stain, 2 a skid, 3 blood, 4 soot), and
// 16 times one more than its picture where it has one;
// the box's own axes to the world's (a quaternion, xyz w; its z the way it faces); xyz half its
// size, w its roughness; rgb its colour, a how much of it at most.
layout(std430, binding = 8) readonly buffer DecalData { vec4 uDecal[]; };
// For each of the view's 16 x 9 x 16 cells (SceneRenderer::ClusterSpheres, as the lamps'): where
// its list of marks starts and how long it is; then the lists.
layout(std430, binding = 9) readonly buffer DecalCells { uint uDecalCell[]; };

#include "value_noise.glsl"

// The marks' pictures (SceneRenderer::LoadDecalPictures), two layers each: the colour (sRGB) and how
// much of the surface it covers; the normals, x to the picture's right, y up. A mark with one takes
// its shape, colour and relief from it. 0: none loaded, every mark is drawn from noise.
uniform int uDecalPictures;
layout(binding = 45) uniform sampler2DArray uDecalPicture;

vec3 decalTurn(vec4 q, vec3 v) { return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v); }

// `n`: the surface's own normal, before its normal map; `normal`: the one it is lit with.
void applyDecals(vec3 worldPos, vec3 n, inout vec3 baseColor, inout float roughness, inout vec3 normal) {
    vec3 stepX = dFdx(worldPos), stepY = dFdy(worldPos);
    int count = min(uDecalCount, MAX_DECALS), first = -1;
    if (uDecalCells == 1) {
        // The cell this pixel is in (the slices from 0.1 m to 100 m, each as much deeper as the last).
        float ahead = SE_AHEAD;
        ivec3 cell  = ivec3(clamp(gl_FragCoord.xy / uDecalScreen * vec2(16.0, 9.0), vec2(0.0), vec2(15.0, 8.0)),
                            clamp(log(max(ahead, 1e-3) / 0.1) * (16.0 / log(1000.0)), 0.0, 15.0));
        int   at    = 2 * (cell.x + 16 * (cell.y + 9 * cell.z));
        first = int(uDecalCell[at]);
        count = min(int(uDecalCell[at + 1]), MAX_DECALS);
    }
    for (int k = 0; k < count; ++k) {
        int  i     = 4 * (first < 0 ? k : int(uDecalCell[first + k]));
        vec4 posKind = uDecal[i];
        vec4 halfR   = uDecal[i + 2];
        vec3 d     = worldPos - posKind.xyz;
        vec3 half3 = halfR.xyz;
        if (dot(d, d) > dot(half3, half3)) continue;
        vec4 q = uDecal[i + 1];
        // Into the box's own axes (the quaternion's inverse).
        vec3 l = d + 2.0 * cross(-q.xyz, cross(-q.xyz, d) + q.w * d);
        vec3 u = l / half3;
        if (any(greaterThan(abs(u), vec3(1.0)))) continue;
        // On a surface that faces the way the mark does, not on the side of what stands in it.
        vec3  facing = vec3(0.0, 0.0, 1.0) + 2.0 * cross(q.xyz, cross(q.xyz, vec3(0.0, 0.0, 1.0)) + q.w * vec3(0.0, 0.0, 1.0));
        float lies   = smoothstep(0.35, 0.7, abs(dot(n, facing)));
        if (lies <= 0.0) continue;
        int   code = int(posKind.w + 0.5), kind = code & 15, picture = (code >> 4) - 1;
        vec3  relief = normal;
        float seed = decalHash(posKind.xz * 7.31 + posKind.y);
        float r    = length(u.xy);
        float a;
        vec4  colour = uDecal[i + 3];
        vec3  c = colour.rgb;
        if (picture >= 0 && picture < uDecalPictures) {
            // (The gradients from the surface itself: the pixel beside this one may be in another mark.)
            vec4 back = vec4(-q.xyz, q.w);
            vec2 at   = u.xy * 0.5 + 0.5;
            vec2 gx   = decalTurn(back, stepX).xy / half3.xy * 0.5, gy = decalTurn(back, stepY).xy / half3.xy * 0.5;
            vec4 seen = textureGrad(uDecalPicture, vec3(at, float(2 * picture)), gx, gy);
            vec3 lean = textureGrad(uDecalPicture, vec3(at, float(2 * picture + 1)), gx, gy).xyz * 2.0 - 1.0;
            a      = seen.a;
            c      = pow(seen.rgb, vec3(2.2));
            relief = normalize(decalTurn(q, vec3(lean.xy, 0.0)) + n * max(lean.z, 0.1));
        } else if (kind == 0) {
            // A hole: a dark pit, a ragged scorched ring round it, chips of the paint gone lighter.
            float ragged = decalNoise(u.xy * 5.0 + seed * 40.0);
            float pit    = 1.0 - smoothstep(0.22, 0.34, r + (ragged - 0.5) * 0.12);
            float ring   = (1.0 - smoothstep(0.35, 0.95, r + (ragged - 0.5) * 0.5)) * 0.55;
            a = max(pit, ring);
            c = mix(c * 3.0 + 0.05, c, clamp(pit + ring * 1.2, 0.0, 1.0));
        } else if (kind == 1) {
            // A stain: soaked in the middle, its edge wandering.
            float edge = decalNoise(u.xy * 2.3 + seed * 17.0) * 0.45 + decalNoise(u.xy * 7.0 + seed * 5.0) * 0.15;
            a = (1.0 - smoothstep(0.45, 0.95, r + edge)) * (0.75 + 0.25 * decalNoise(u.xy * 11.0 + seed));
        } else if (kind == 3) {
            // Blood: a splash with a ragged edge and drops thrown round it; on a wall it runs
            // down (the box's y is laid along the fall). Wet: dark and shining in the middle.
            float ang   = atan(u.y, u.x);
            float lobes = decalNoise(vec2(ang * 2.2 + seed * 31.0, seed * 9.0)) * 0.42 + decalNoise(vec2(ang * 6.0, seed * 3.0)) * 0.14;
            float body  = 1.0 - smoothstep(0.30, 0.42, r - lobes * 0.55 + 0.12);
            // Drops round it: cells of a grid, one drop in some of them.
            vec2  cell  = floor(u.xy * 5.0 + seed * 13.0);
            vec2  inC   = fract(u.xy * 5.0 + seed * 13.0) - 0.5;
            float h     = decalHash(cell + seed * 5.0);
            float drop  = h > 0.62 ? 1.0 - smoothstep(0.10, 0.20 + 0.18 * decalHash(cell * 1.7), length(inC + (vec2(decalHash(cell * 3.1), decalHash(cell * 5.3)) - 0.5) * 0.5)) : 0.0;
            drop *= 1.0 - smoothstep(0.55, 1.0, r);
            // The run down a wall: thin streaks below the splash.
            float wall  = 1.0 - smoothstep(0.3, 0.6, abs(facing.y));
            float col   = decalNoise(vec2(u.x * 9.0 + seed * 7.0, 0.5));
            float reach = 0.3 + 0.65 * col;  // how far down this streak got
            float run   = wall * step(0.62, col) * (1.0 - smoothstep(0.0, 0.10, abs(fract(u.x * 9.0 + seed * 7.0) - 0.5) - 0.12)) * (1.0 - smoothstep(-0.2, 0.1, u.y)) * smoothstep(-reach - 0.08, -reach + 0.05, u.y);
            a = clamp(max(max(body, drop), run * 0.85), 0.0, 1.0);
            c = c * (0.55 + 0.45 * smoothstep(0.0, 0.5, r));  // thicker, so darker, in the middle
        } else if (kind == 4) {
            // Soot: black where the blast was, thinning outwards in streaks along the rays.
            float ang    = atan(u.y, u.x);
            float rays   = decalNoise(vec2(ang * 5.0 + seed * 11.0, r * 1.5)) * 0.6 + decalNoise(vec2(ang * 17.0, r * 4.0 + seed)) * 0.4;
            float core   = 1.0 - smoothstep(0.10, 0.45, r + (decalNoise(u.xy * 4.0 + seed * 3.0) - 0.5) * 0.2);
            float spread = (1.0 - smoothstep(0.2, 1.0, r + (rays - 0.5) * 0.7)) * (0.35 + 0.65 * rays);
            a = clamp(core + spread * 0.8, 0.0, 1.0) * (0.85 + 0.15 * decalNoise(u.xy * 23.0));
        } else {
            // A skid: the tyre's width along the box's y, its tread in bands, thin where the
            // rubber skipped; fading out at both ends so that one piece runs into the next.
            float tread = 0.75 + 0.25 * smoothstep(0.2, 0.5, abs(fract(u.x * 2.5 + 0.5) - 0.5));
            float skip  = 0.55 + 0.45 * decalNoise(vec2(u.x * 3.0, u.y * 6.0) + seed * 23.0);
            a = (1.0 - smoothstep(0.75, 1.0, abs(u.x))) * (1.0 - smoothstep(0.7, 1.0, abs(u.y))) * tread * skip;
        }
        a *= colour.a * lies * (1.0 - smoothstep(0.6, 1.0, abs(u.z)));
        baseColor = mix(baseColor, c, a);
        roughness = mix(roughness, halfR.w, a);
        if (picture >= 0 && picture < uDecalPictures) normal = normalize(mix(normal, relief, a));
    }
}

#endif
