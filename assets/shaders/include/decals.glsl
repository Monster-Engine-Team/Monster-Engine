#ifndef DECALS_GLSL
#define DECALS_GLSL
// =============================================================================
// Marks laid over what stands still (SceneRenderer::SetDecals): a bullet's hole,
// a stain, a tyre's skid, spilt blood, the soot of a blast. Each is a flat box in the world; a surface inside it
// takes the mark's colour and roughness where the mark's shape, drawn here from
// its two coordinates across the box, says so. The light then falls on the mark
// as on the rest of the surface (it is the surface's own colour that changes).
// uDecalCount is 0 unless the renderer sets it.
// =============================================================================

#define MAX_DECALS 64
uniform int  uDecalCount;
uniform vec4 uDecalPosKind[MAX_DECALS];  // xyz: centre; w: 0 a hole, 1 a stain, 2 a skid, 3 blood, 4 soot
uniform vec4 uDecalRotation[MAX_DECALS]; // the box's own axes to the world's (a quaternion, xyz w); its z is the way it faces
uniform vec4 uDecalHalf[MAX_DECALS];     // xyz: half its size; w: the mark's roughness
uniform vec4 uDecalColor[MAX_DECALS];    // rgb: its colour; a: how much of it at most

float decalHash(vec2 p) {
    vec3 q = fract(vec3(p.xyx) * 0.1031);
    q += dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z);
}
float decalNoise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    f      = f * f * (3.0 - 2.0 * f);
    return mix(mix(decalHash(i), decalHash(i + vec2(1.0, 0.0)), f.x), mix(decalHash(i + vec2(0.0, 1.0)), decalHash(i + vec2(1.0, 1.0)), f.x), f.y);
}

void applyDecals(vec3 worldPos, vec3 n, inout vec3 baseColor, inout float roughness) {
    for (int i = 0; i < uDecalCount && i < MAX_DECALS; ++i) {
        vec3 d    = worldPos - uDecalPosKind[i].xyz;
        vec3 half3 = uDecalHalf[i].xyz;
        if (dot(d, d) > dot(half3, half3)) continue;
        vec4 q = uDecalRotation[i];
        // Into the box's own axes (the quaternion's inverse).
        vec3 l = d + 2.0 * cross(-q.xyz, cross(-q.xyz, d) + q.w * d);
        vec3 u = l / half3;
        if (any(greaterThan(abs(u), vec3(1.0)))) continue;
        // On a surface that faces the way the mark does, not on the side of what stands in it.
        vec3  facing = vec3(0.0, 0.0, 1.0) + 2.0 * cross(q.xyz, cross(q.xyz, vec3(0.0, 0.0, 1.0)) + q.w * vec3(0.0, 0.0, 1.0));
        float lies   = smoothstep(0.35, 0.7, abs(dot(n, facing)));
        if (lies <= 0.0) continue;
        int   kind = int(uDecalPosKind[i].w + 0.5);
        float seed = decalHash(uDecalPosKind[i].xz * 7.31 + uDecalPosKind[i].y);
        float r    = length(u.xy);
        float a;
        vec3  c = uDecalColor[i].rgb;
        if (kind == 0) {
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
        a *= uDecalColor[i].a * lies * (1.0 - smoothstep(0.6, 1.0, abs(u.z)));
        baseColor = mix(baseColor, c, a);
        roughness = mix(roughness, uDecalHalf[i].w, a);
    }
}

#endif
