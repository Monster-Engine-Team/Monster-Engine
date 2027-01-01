// =============================================================================
// Open ground and open water (TextureMaterial::Shading, set per draw by SceneRenderer).
//
// 1 terrain: the finish is worked out from where the point is, not from a texture: height over
//   the water (sea floor, wet sand, dry sand, grass), slope (rock), noise at several scales so
//   that nothing repeats. Under the water the sun's light comes down in moving caustics.
//   uShadingParams:
//     [0] rgb dry sand,      w  scale of the noise (1: as made)
//     [1] rgb wet sand,      w  top of the wet band, m over the water
//     [2] rgb grass,         w  height grass begins at, m
//     [3] rgb rock / soil,   w  normal.y below which it is rock
//     [4] rgb sea floor,     w  share of it under sea grass (0..1)
//     [5] rgb sea grass,     w  caustics' strength (0: none)
// 2 water: a surface at the mesh's height. Waves (a sum of travelling slopes, finer ones dropped
//   as they get smaller than a pixel), what lies under it seen through it (the picture behind,
//   bent by the waves, dimmed by the water's own colour over the path the light makes down and
//   back up), light scattered back out of the water, the sky and the scene mirrored by Fresnel,
//   the sun's glint, foam where the water is thin.
//   uShadingParams:
//     [0] rgb absorption, 1/m,              w  how much light the water scatters back, per m
//     [1] rgb colour of what it scatters,   w  how far the waves bend what is under it
//     [2] x slope of the waves, y longest wavelength (m), z speed, w foam
//     [3] xy the wind's way (x, z), z choppiness (0..1), w roughness close by
//     [4] x bounded pool, y rest height, z caustic strength; [5] xy/zw pool bounds in world xz
//   The game's map over the ground plan (TextureMaterial::ShadingMap, RGBA: height, foam, slope x,
//   slope z) adds the ripples and the foam of what goes on in the water (a wake, a splash); the
//   detail picture (ShadingDetail) is the foam's lace of bubbles.
// 3 foliage: the plants' meshes carry no colour of their own; their uv says it. v: the whole part
//   picks one of the six colours of uShadingParams (rgb; w its roughness), the fractional part is
//   the plant's own shade (0..1). u: how far out from its root (0 a trunk's foot .. 1 a leaf's
//   tip), what the wind moves (model.vert). Colours 1 and 5 are wood (bark), the rest leaves.
// The caller defines: uGlassBehind / uGlassBehindOn (model.frag), the IBL maps, the sun's
// uniforms, sun_shadow.glsl, scene_light.glsl, cloud_shade.glsl, decals.glsl (noise).
// =============================================================================

uniform int   uShading;          // 0 standard, 1 terrain, 2 water, 3 foliage
uniform vec4  uShadingParams[6];
uniform float uShadingTime;      // s
layout(binding = 21) uniform sampler2D uOwShadingMap;
layout(binding = 22) uniform sampler2D uOwDetail;
uniform int   uHasShadingMap;
uniform vec4  uShadingMapRect;   // xy where it starts (x, z), zw 1 / its size (m)
uniform int   uHasShadingDetail;
uniform float uShadingDetailScale;  // m one picture of the detail covers

float owNoise(vec2 p) { return decalNoise(p); }
float owFbm(vec2 p, int octaves) {
    float s = 0.0, a = 0.5, w = 0.0;
    for (int i = 0; i < octaves; ++i) {
        s += a * owNoise(p);
        w += a;
        p  = mat2(1.6, 1.2, -1.2, 1.6) * p + vec2(17.13, 9.71);
        a *= 0.5;
    }
    return s / w;
}
// How many metres one pixel covers here: detail finer than that is averaged out, not aliased.
float owFootprint(vec3 p) { return max(length(fwidth(p)), 1e-4); }

// ---- Terrain ------------------------------------------------------------------------------------

// The ground's own relief, as a height in metres (only its slope is used: the normal).
float owTerrainBump(vec2 p, float h, float fade) {
    float b = 0.0;
    if (h < -0.15) {
        // Ripples in the sand under the water, at right angles to the swell, broken up.
        float warp = owNoise(p * 0.35) * 6.0;
        b += 0.025 * sin(dot(p, vec2(0.83, 0.55)) * 5.2 + warp) * fade;
    } else {
        // Dunes and footprints on the beach, tufts and soil higher up.
        b += 0.06 * owFbm(p * 0.9, 3) + 0.02 * owNoise(p * 6.0) * fade;
    }
    return b;
}

vec3 owTerrainNormal(vec3 p, vec3 n) {
    float fp   = owFootprint(p);
    float fade = 1.0 - smoothstep(0.08, 0.6, fp);
    float s    = max(uShadingParams[0].w, 0.05);
    vec2  q    = p.xz * s;
    float e    = 0.07;
    float h0   = owTerrainBump(q, p.y, fade);
    float hx   = owTerrainBump(q + vec2(e, 0.0), p.y, fade);
    float hz   = owTerrainBump(q + vec2(0.0, e), p.y, fade);
    vec3  g    = vec3(-(hx - h0) / e, 0.0, -(hz - h0) / e) * (1.0 - smoothstep(0.3, 3.0, fp));
    return normalize(n + g - n * dot(n, g));
}

// The finish at p: base colour and roughness (n: the mesh's own normal).
void owTerrainSurface(vec3 p, vec3 n, out vec3 base, out float rough) {
    float s   = max(uShadingParams[0].w, 0.05);
    vec2  q   = p.xz * s;
    float h   = p.y;
    float big = owFbm(q * 0.012, 4);    // tens of metres: patches
    float mid = owFbm(q * 0.11, 3);     // metres
    float fp  = owFootprint(p);
    float fine = mix(owNoise(q * 1.7), 0.5, smoothstep(0.2, 1.5, fp));
    // Dry sand, a little darker and redder in patches (shell grit, weed washed up).
    vec3 dry = uShadingParams[0].rgb * (0.86 + 0.22 * mid + 0.10 * (fine - 0.5));
    dry      = mix(dry, dry * vec3(0.92, 0.88, 0.80), smoothstep(0.55, 0.75, big));
    // Wet sand: darker, smooth, where the waves reach.
    float wetTop = uShadingParams[1].w;
    float wet    = 1.0 - smoothstep(0.0, wetTop, h + 0.25 * (mid - 0.5));
    vec3  sand   = mix(dry, uShadingParams[1].rgb * (0.9 + 0.2 * mid), wet);
    float sandR  = mix(0.93, 0.38, wet);
    // Grass and low scrub, patchy, from its height up; soil shows through it.
    float grassFrom = uShadingParams[2].w;
    float grass     = smoothstep(grassFrom, grassFrom + 0.9, h + 1.4 * (big - 0.5) + 0.5 * (mid - 0.5));
    grass          *= smoothstep(0.25, 0.55, big + 0.35 * mid);
    vec3  green     = uShadingParams[2].rgb * (0.72 + 0.5 * mid + 0.15 * (fine - 0.5));
    green           = mix(green, uShadingParams[3].rgb * 0.9, smoothstep(0.62, 0.8, mid) * 0.5);
    vec3  land      = mix(sand, green, grass);
    float landR     = mix(sandR, 0.86, grass);
    // Rock and soil where it is steep.
    float rock = 1.0 - smoothstep(uShadingParams[3].w - 0.12, uShadingParams[3].w, n.y);
    land       = mix(land, uShadingParams[3].rgb * (0.8 + 0.4 * mid), rock * step(-0.3, h));
    landR      = mix(landR, 0.8, rock);
    // The sea floor: pale sand with dark beds of sea grass, the beds fewer in deep water.
    vec3  bed   = uShadingParams[4].rgb * (0.85 + 0.25 * mid + 0.08 * (fine - 0.5));
    float weed  = smoothstep(0.52, 0.60, big + 0.25 * (mid - 0.5)) * uShadingParams[4].w * 2.0;
    weed       *= smoothstep(-0.6, -1.4, h);
    bed         = mix(bed, uShadingParams[5].rgb * (0.7 + 0.6 * mid), clamp(weed, 0.0, 1.0));
    float under = 1.0 - smoothstep(-0.55, -0.1, h + 0.2 * (mid - 0.5));
    base  = mix(land, bed, under);
    rough = mix(landR, 0.9, under);
}

// ---- Foliage ------------------------------------------------------------------------------------

void owFoliageSurface(vec2 uv, vec3 p, out vec3 base, out float rough) {
    int   k     = clamp(int(floor(uv.y)), 0, 5);
    float shade = fract(uv.y);
    vec4  c     = uShadingParams[k];
    vec3  col   = c.rgb * (0.78 + 0.44 * shade);
    if (k != 1 && k != 5) {
        // Leaves: some plants yellower; within one, clumps of leaves lit and shaded.
        col  = mix(col, col * vec3(1.18, 1.08, 0.62), 0.35 * shade);
        col *= 0.70 + 0.55 * owFbm(p.xz * 0.9 + vec2(p.y * 0.7), 2);
    } else {
        // Bark: rings round a palm's trunk, streaks along the others'.
        col *= 0.82 + 0.3 * owNoise(vec2(p.y * 3.0, (p.x + p.z) * 0.5));
    }
    base  = col;
    rough = c.w;
}

// Bright lines of sunlight focused by the waves on the floor under them: 1 on average.
float owCellEdge(vec2 p) {
    vec2  i = floor(p), f = fract(p);
    float d1 = 8.0, d2 = 8.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec2  g = vec2(float(x), float(y));
            vec2  o = vec2(decalHash(i + g), decalHash(i + g + 19.7));
            o       = 0.5 + 0.45 * sin(uShadingTime * 0.9 + 6.2831 * o);
            float d = length(g + o - f);
            if (d < d1) { d2 = d1; d1 = d; } else if (d < d2) { d2 = d; }
        }
    }
    return d2 - d1;
}
float owCausticFocus(vec3 p, float depth, float strength) {
    if (strength <= 0.0 || depth < 0.05) return 1.0;
    float fp = owFootprint(p);
    float sharp = 1.0 - smoothstep(0.06, 0.35, fp);  // too small to see from far: their mean
    if (sharp <= 0.0) return 1.0;
    // The waves focus the sun to thin bright lines over the floor, cells of them under a metre
    // across (as on sand in the photos, C:/dev/_assets/reference/water): none at the surface,
    // sharpest about a metre and a half under it, then wider and fainter the deeper (the lines
    // overlap, the water spreads them): at 4 to 5 m still plain, at 11 m a faint flicker.
    float focus = smoothstep(0.05, 1.2, depth) * exp(-max(depth - 1.5, 0.0) * 0.12);
    float width = 1.0 + 0.2 * max(depth - 1.5, 0.0);
    vec2  q = p.xz * 1.3;
    // (Bent by a slow noise: the cells' straight edges become the curved lines of real caustics.)
    q      += 0.45 * (vec2(owNoise(q * 0.6 + uShadingTime * 0.08), owNoise(q * 0.6 + vec2(17.3, 5.1) - uShadingTime * 0.07)) - 0.5);
    float a = owCellEdge(q + vec2(uShadingTime * 0.07, uShadingTime * 0.05));
    float b = owCellEdge(q * 1.37 + vec2(-uShadingTime * 0.06, 0.4));
    float c = pow(1.0 - smoothstep(0.0, 0.12 * width, a), 2.0) + pow(1.0 - smoothstep(0.0, 0.10 * width, b), 2.0);
    // Its mean stays one (the light is moved about, not made): c's own mean for lines that wide
    // (measured: 0.19 at width 1, about as the width), the cells' middles at 0.7.
    float mean = 0.19 * pow(width, 0.95);
    return 1.0 + strength * sharp * focus * 0.3 * (c / mean - 1.0);
}

float owCaustics(vec3 p) {
    return owCausticFocus(p, -p.y, uShadingParams[5].w);
}

// ---- Water --------------------------------------------------------------------------------------

#include "ocean_waves.glsl"

// The swells' part of the water's slope at the pixel (none without them, OceanSurface), from where
// its water is at rest and how much of their height the depth lets through (both handed on by the
// vertex shader); with the fold of the face there and the slope's variance dropped as sub-pixel.
// (Also the fold a moment before, and the shore's numbers: set-up, breaking, depth, significant height.)
vec2 owSwellSlope(float fp, out vec2 rest, out float shoal, out float fold, out vec3 before, out float lost, out vec4 all) {
    rest   = v_TexCoord;
    shoal  = v_LightUV.x;
    fold   = 1.0;
    before = vec3(1.0);
    lost   = 0.0;
    all    = vec4(0.0, 0.0, 1e3, 0.0);
    if (uWaveCount <= 0) return vec2(0.0);
    vec3 n;
    owSwellSurface(rest, uShadingTime, shoal, fp, n, fold, before, lost, all);
    return -n.xz / max(n.y, 0.2);
}

// The slope of the water's surface at p (dh/dx, dh/dz), and how much of it was dropped as finer
// than a pixel (it goes into the roughness instead).
vec2 owWaveSlope(vec2 p, float t, float fp, out float lost) {
    vec4  w     = uShadingParams[2];
    vec2  wind  = length(uShadingParams[3].xy) > 0.0 ? normalize(uShadingParams[3].xy) : vec2(0.8, 0.6);
    float chop  = uShadingParams[3].z;
    vec2  slope = vec2(0.0);
    lost        = 0.0;
    float len   = max(w.y, 1.0);
    float amp   = w.x;
    // Eight trains of waves, each shorter and a little off the wind's way (alternately).
    for (int i = 0; i < 8; ++i) {
        float fi  = float(i);
        float ang = (fi * 0.61 - 2.0) * (0.35 + 0.25 * chop) * (mod(fi, 2.0) * 2.0 - 1.0);
        vec2  dir = mat2(cos(ang), sin(ang), -sin(ang), cos(ang)) * wind;
        float k   = 6.2831 / len;
        float c   = sqrt(9.81 / k) * w.z;  // deep water: longer waves run faster
        float ph  = k * dot(dir, p) - k * c * t + fi * 1.7;
        // Pointed crests, flat troughs (choppy water): the slope of a sharpened sine.
        float s   = cos(ph) * (1.0 + chop * 0.6 * sin(ph));
        float vis = 1.0 - smoothstep(0.25, 1.0, fp * 4.0 / len);  // shorter than a few pixels: gone
        slope    += dir * (amp * s * vis);
        lost     += amp * amp * (1.0 - vis);
        len      *= 0.62;
        amp      *= 0.92;
    }
    // Ripples on the waves: noise carried by the wind.
    float vis = 1.0 - smoothstep(0.03, 0.2, fp);
    vec2  q   = p * 1.9 + wind * t * 1.1;
    float e   = 0.12;
    float n0  = owFbm(q, 3), nx = owFbm(q + vec2(e, 0.0), 3), nz = owFbm(q + vec2(0.0, e), 3);
    slope    += vec2(nx - n0, nz - n0) / e * (0.09 * w.x / 0.12) * vis;
    // Unresolved ripple energy follows the square of the visible slope amplitude.
    float amplitude = w.x / 0.12;
    lost     += (1.0 - vis) * 0.01 * amplitude * amplitude;
    return slope;
}

// The ripples and the foam the game's map lays on the water here (height, foam, slope x, slope z),
// faded out towards the map's edges; nothing off it.
// The ripples' grid holds only waves longer than about two of its cells; the short ones that ride
// on them, and make a ring catch the light, are put back by steepening what is there.
const float kOwRippleSteep = 2.6;

vec4 owWaterMap(vec2 p) {
    if (uHasShadingMap != 1) return vec4(0.0);
    if (uShadingParams[4].x > 0.5) {
        vec2 halfCell = 0.5 / (vec2(textureSize(uOwShadingMap, 0)) * uShadingMapRect.zw);
        p = clamp(p, uShadingParams[5].xy + halfCell, uShadingParams[5].zw - halfCell);
    }
    vec2 uv = (p - uShadingMapRect.xy) * uShadingMapRect.zw;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return vec4(0.0);
    vec2  e    = min(uv, 1.0 - uv);
    float edge = smoothstep(0.0, uShadingParams[4].x > 0.5 ? 0.04 : 0.12, min(e.x, e.y));
    return textureLod(uOwShadingMap, uv, 0.0) * edge;
}

const float kOwWaterIor = 1.333;

bool owInsidePool(vec2 p) {
    return all(greaterThanEqual(p, uShadingParams[5].xy)) && all(lessThanEqual(p, uShadingParams[5].zw));
}

float owWaterFresnel(float cosIn, float cosOut, float eta) {
    float rs = (eta * cosIn - cosOut) / max(eta * cosIn + cosOut, 1e-4);
    float rp = (cosIn - eta * cosOut) / max(cosIn + eta * cosOut, 1e-4);
    return 0.5 * (rs * rs + rp * rp);
}

// Sub-centimetre standing waves supplement the resolved field. Using cosine modes keeps
// their normal derivative zero at the pool walls; the same modes also refract sunlight.
vec3 owPoolFineWaves(vec2 p, float footprint, out float lost) {
    vec2 extent = uShadingParams[5].zw - uShadingParams[5].xy;
    vec2 local = p - uShadingParams[5].xy;
    vec3 kx = PI * vec3(12.0, 21.0, 30.0) / extent.x;
    vec3 kz = PI * vec3(11.0, 19.0, 24.0) / extent.y;
    vec3 k = sqrt(kx * kx + kz * kz);
    vec3 omega = sqrt(9.81 * k);
    vec3 keep = 1.0 - smoothstep(vec3(1.4), vec3(3.0), k * footprint);
    vec3 amplitudes = uShadingParams[2].x * vec3(1.0, 0.8, 0.54) / k;
    vec3 a = amplitudes * keep * cos(omega * uShadingTime + vec3(1.5, 4.2, 2.7));
    vec3 cx = cos(kx * local.x);
    vec3 cz = cos(kz * local.y);
    vec3 unresolved = amplitudes * k * (1.0 - keep);
    lost = 0.25 * dot(unresolved, unresolved);
    return vec3(dot(a, cx * cz), -dot(a * kx, sin(kx * local.x) * cz), -dot(a * kz, cx * sin(kz * local.y)));
}

// Walk the refracted ray to the opaque depth buffer. Keep it inside the pool so a ray near
// the rim cannot pick up a foreground object or pavement on the other side of the wall.
bool owPoolRefract(vec3 p, vec3 ray, out vec2 uv, out float path) {
    if (ray.y > -0.02) return false;
    vec2 direction = sign(ray.xz);
    vec2 rim = mix(uShadingParams[5].xy, uShadingParams[5].zw, step(vec2(0.0), direction));
    vec2 wall = (rim - p.xz) * direction / max(abs(ray.xz), vec2(1e-5));
    if (abs(ray.x) < 1e-5) wall.x = 20.0;
    if (abs(ray.z) < 1e-5) wall.y = 20.0;
    float limit = min(8.0, min(wall.x, wall.y) + 0.012);
    if (limit <= 0.015) return false;
    vec4 start = uSsrViewProj * vec4(p, 1.0);
    vec4 delta = uSsrViewProj * vec4(ray, 0.0);
    float lo = 0.0;
    for (int i = 1; i <= 6; ++i) {
        float f = float(i) / 6.0;
        float hi = limit * f * f;
        vec4 clip = start + delta * hi;
        if (clip.w <= 0.0) return false;
        vec2 at = clip.xy / clip.w * 0.5 + 0.5;
        if (any(lessThanEqual(at, vec2(0.0))) || any(greaterThanEqual(at, vec2(1.0)))) return false;
        float scene = ssrSceneAhead(at);
        if (scene <= start.w - 0.015) return false;
        if (clip.w >= scene) {
            for (int j = 0; j < 3; ++j) {
                float mid = 0.5 * (lo + hi);
                vec4 sampleClip = start + delta * mid;
                vec2 sampleUv = sampleClip.xy / sampleClip.w * 0.5 + 0.5;
                float sampleDepth = ssrSceneAhead(sampleUv);
                if (sampleDepth <= start.w - 0.015) return false;
                if (sampleClip.w >= sampleDepth) {
                    hi = mid;
                    at = sampleUv;
                } else {
                    lo = mid;
                }
            }
            uv = at;
            path = hi;
            return true;
        }
        lo = hi;
    }
    return false;
}

vec2 owPoolSunHit(vec2 xz, float receiverY, vec3 incoming) {
    vec4 wave = owWaterMap(xz);
    float unused;
    vec3 fine = owPoolFineWaves(xz, 0.0, unused);
    vec2 slope = wave.zw + fine.yz;
    vec3 normal = normalize(vec3(-slope.x, 1.0, -slope.y));
    vec3 ray = refract(incoming, normal, 1.0 / kOwWaterIor);
    float depth = max(uShadingParams[4].y + wave.x + fine.x - receiverY, 0.0);
    return xz + ray.xz * (depth / max(-ray.y, 0.2));
}

// Estimate concentration from the area change of a patch of refracted sunlight at the receiver.
// The finite difference resolves only wavelengths present in the simulated field.
float owPoolCaustic(vec3 receiver, vec3 light, float fp, float strength) {
    float depth = uShadingParams[4].y - receiver.y;
    float visible = (1.0 - smoothstep(0.08, 0.32, fp)) * smoothstep(0.03, 0.20, depth);
    if (strength <= 0.0 || visible <= 0.0 || uHasShadingMap != 1) return 1.0;

    vec3 flatRay = refract(-light, vec3(0.0, 1.0, 0.0), 1.0 / kOwWaterIor);
    vec2 source = receiver.xz - flatRay.xz * (depth / -flatRay.y);
    if (!owInsidePool(source)) return 1.0;
    source += clamp(receiver.xz - owPoolSunHit(source, receiver.y, -light), vec2(-0.35), vec2(0.35));
    if (!owInsidePool(source)) return 1.0;

    vec2 cell = 1.0 / (vec2(textureSize(uOwShadingMap, 0)) * uShadingMapRect.zw);
    vec2 span = max(cell, vec2(fp * 0.5));
    vec2 lo = max(source - span, uShadingParams[5].xy);
    vec2 hi = min(source + span, uShadingParams[5].zw);
    vec2 dx = (owPoolSunHit(vec2(hi.x, source.y), receiver.y, -light) -
               owPoolSunHit(vec2(lo.x, source.y), receiver.y, -light)) / max(hi.x - lo.x, 1e-4);
    vec2 dz = (owPoolSunHit(vec2(source.x, hi.y), receiver.y, -light) -
               owPoolSunHit(vec2(source.x, lo.y), receiver.y, -light)) / max(hi.y - lo.y, 1e-4);
    float area = abs(dx.x * dz.y - dx.y * dz.x);
    float focus = clamp(1.0 / max(area, 0.24), 0.45, 3.0);
    float foam = clamp(owWaterMap(source).y, 0.0, 1.0);
    return mix(1.0, focus, visible * strength * (1.0 - 0.8 * foam));
}

// How much of the water's face is white for an amount of foam (0 none, 1 a sheet of it): a little
// foam is a lace of the thickest bubbles only, more fills in between. The lace drifts and turns
// slowly, two scales of it over each other, so that nothing sits printed on the water.
float owFoamCover(vec2 p, float amount, float fp) {
    if (amount <= 0.002) return 0.0;
    float s = max(uShadingDetailScale, 0.1);
    float pat;
    if (uHasShadingDetail == 1) {
        vec2 q1 = p / s + vec2(uShadingTime * 0.011, -uShadingTime * 0.007);
        vec2 q2 = mat2(0.8, 0.6, -0.6, 0.8) * p / (s * 0.43) + vec2(-uShadingTime * 0.017, uShadingTime * 0.013);
        pat     = 0.62 * texture(uOwDetail, q1).r + 0.38 * texture(uOwDetail, q2).r;
    } else {
        pat = owFbm(p * 1.3 + vec2(uShadingTime * 0.25, -uShadingTime * 0.18), 3);
    }
    float a     = clamp(amount, 0.0, 1.5);
    float lo    = 1.0 - 0.8 * min(a, 1.0);
    float sharp = smoothstep(lo, lo + 0.18, pat + 0.3 * max(a - 1.0, 0.0));
    // From far the lace is finer than a pixel: its mean share instead.
    float far = smoothstep(0.02, 0.12, fp / s);
    return mix(sharp, min(a, 1.0) * 0.6, far);
}

vec3 owSkyIrradiance(vec3 n) {
    if (uHasIBLCubemaps == 1) return texture(uIrradianceMap, n).rgb * uIBLIntensity;
    return uSkyColor * uIBLIntensity;
}

// The surface seen from under the water. Straight overhead, inside a window of about 48.6 deg
// either side (Snell: n 1.333 to 1), the sky comes through, bent; past it, no light gets out and the
// surface is a mirror of the water below (total internal reflection), dark with the deep's colour.
// The sun is a bright spot in the window, rippling with the waves.
vec4 owShadeWaterBelow(vec3 p, vec3 v, float dist, float fp) {
    float lost, swellLost, shoal, fold;
    vec2  rest;
    vec3  before;
    vec4  all;
    vec2  slope;
    if (uShadingParams[4].x > 0.5) {
        slope = owPoolFineWaves(p.xz, fp, lost).yz;
    } else {
        slope = owWaveSlope(p.xz, uShadingTime, fp, lost) + owSwellSlope(fp, rest, shoal, fold, before, swellLost, all);
        lost += swellLost;
    }
    vec4  wm    = owWaterMap(p.xz);
    slope      += wm.zw * (uShadingParams[4].x > 0.5 ? 1.0 : kOwRippleSteep);
    vec3  n     = normalize(vec3(-slope.x, 1.0, -slope.y));  // the wave's face, up
    vec3  nd    = -n;                                         // ... from below
    if (dot(nd, v) < 0.02) nd = normalize(nd + v * (0.02 - dot(nd, v)));
    float rough = clamp(uShadingParams[3].w + sqrt(lost) * 1.6, 0.02, 0.35);
    vec3  l        = normalize(uLightDirection);
    float sunSeen  = uLightIntensity * cloudShade(p);
    vec3  sunLight = uLightColor * sunSeen;
    vec3  lit      = owSkyIrradiance(vec3(0.0, 1.0, 0.0)) / PI + sunLight * max(l.y, 0.0) / PI;
    // The water under the surface as the mirror shows it: the light it scatters, from the deep.
    vec3  deep = uShadingParams[1].rgb * lit * 0.3;
    vec3  t    = refract(-v, nd, kOwWaterIor);
    bool tir   = dot(t, t) < 1e-6;
    bool pool  = uShadingParams[4].x > 0.5;
    if (tir && !pool) return vec4(safeRadiance(deep), 1.0);
    // Out through the window: the sky along the bent ray, less what the surface turns back.
    float cosT = clamp(dot(t, pool ? -nd : n), 0.0, 1.0);
    float F    = pool ? (tir ? 1.0 : owWaterFresnel(clamp(dot(nd, v), 0.0, 1.0), cosT, kOwWaterIor))
                      : 0.02 + 0.98 * pow(1.0 - cosT, 5.0);
    if (tir) t = -nd;  // A valid lookup direction; its transmitted contribution is zero.
    vec3  sky  = uHasIBLCubemaps == 1 ? textureLod(uPrefilteredMap, t, sqrt(rough) * uMaxPrefilteredLod).rgb * uIBLIntensity : uSkyColor * uIBLIntensity;
    vec3  sun  = sunLight * (pow(max(dot(t, l), 0.0), 600.0) * 30.0);
    if (pool && F > 0.025) {
        vec3 r = reflect(-v, nd);
        if (r.y < 0.0) {
            vec4 seen = screenReflection(p, nd, r, rough);
            if (seen.a > 0.0 && !any(isnan(seen.rgb)) && !any(isinf(seen.rgb))) deep = mix(deep, seen.rgb, seen.a);
        }
    }
    vec3  col  = (1.0 - F) * (sky + sun) + F * deep;
    // Foam floating on it: from below, grey-white patches that hold back the light.
    float cover = owFoamCover(p.xz - (uShadingParams[4].x > 0.5 ? 0.12 * wm.zw : vec2(0.0)), wm.y, fp);
    col         = mix(col, lit * 0.55, cover * 0.85);
    return vec4(safeRadiance(col), 1.0);
}

// Sun glitter (the "glitter path" of the sun on rippled water): ripples finer than the waves
// drawn, a few centimetres long, tilt little facets every way, and each one turned just so sends
// the sun to the eye as a point of light; the glint is made of those points, more of them where it
// is strong. The water is cut into cells a few pixels across (finer near, coarser far, two sizes
// blended), each with a facet drawn from the ripples' slopes (a Gaussian of sigma) and drawn again
// a few times a second; a cell whose facet lies within reach of the sun shows a round point. What
// it returns multiplies the smooth glint: on average 1 (the light the same, gathered into points).
uint owPcg(uint v) {
    uint s = v * 747796405u + 2891336453u;
    uint w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
    return (w >> 22u) ^ w;
}
float owCellHash(ivec2 c, uint k) {
    return float(owPcg(uint(c.x) * 1597334677u ^ uint(c.y) * 3812015801u ^ owPcg(k))) * (1.0 / 4294967296.0);
}
float owGlitterAt(vec2 xz, vec2 need, float sigma, float cell, float t) {
    const float reach = 0.4;   // how near a facet must be to the slope needed, in sigmas
    const float spotR = 0.12;  // the point's radius (Gaussian), in cells
    vec2  q   = xz / cell;
    ivec2 c   = ivec2(floor(q));
    // (Each cell's facet is drawn again 4 times a second, at its own moments, and fades in and out.)
    float ph  = owCellHash(c, 11u);
    float tt  = t * 4.0 + ph;
    uint  k   = uint(int(floor(tt)) & 0x7fffffff);
    float u1  = max(owCellHash(c, k * 3u + 1u), 1e-7), u2 = owCellHash(c, k * 3u + 2u);
    vec2  s   = sigma * sqrt(-2.0 * log(u1)) * vec2(cos(6.2831853 * u2), sin(6.2831853 * u2));
    float d   = length(s - need) / (reach * sigma);
    float hit = 1.0 - smoothstep(0.6, 1.0, d);
    if (hit <= 0.0) return 0.0;
    vec2  at  = q - vec2(c) - 0.5 - 0.25 * (vec2(owCellHash(c, k * 3u + 3u), owCellHash(c, k * 3u + 5u)) - 0.5);
    float spot  = exp(-dot(at, at) / (2.0 * spotR * spotR)) / (6.2831853 * spotR * spotR);
    float twink = 1.5 * sin(3.14159265 * fract(tt));
    // How often a cell's facet is within reach: the Gaussian's density at the slope needed times
    // the reach's area (0.8 of it, for the soft edge), so that the mean of hit / often is 1.
    float often = exp(-dot(need, need) / (2.0 * sigma * sigma)) * (0.8 * reach * 0.8 * reach) * 0.5;
    return hit * spot * twink / max(often, 1e-4);
}
float owGlitter(vec3 p, vec3 n, vec3 h, float alpha, float fp, float t) {
    float sigma = max(alpha * 0.7, 0.008);
    float share = smoothstep(0.012, 0.03, sigma);  // (a calm mirror keeps the sun whole)
    if (share <= 0.0) return 1.0;
    // The slope a facet needs to face the sun's half-way vector, in the surface's own frame.
    vec3  tx   = normalize(cross(n, vec3(0.0, 0.0, 1.0)));
    vec3  tz   = cross(tx, n);
    vec2  need = vec2(dot(h, tx), dot(h, tz)) / max(dot(h, n), 1e-3);
    // Cells about three pixels across, never under 3 cm, in steps of two blended.
    float lev  = max(log2(fp * 3.0 / 0.03), 0.0);
    float c0   = 0.03 * exp2(floor(lev));
    float g    = mix(owGlitterAt(p.xz, need, sigma, c0, t), owGlitterAt(p.xz + 17.3, need, sigma, c0 * 2.0, t + 0.37), fract(lev));
    return mix(1.0, min(g, 400.0), share);
}

vec4 owShadeWater() {
    vec3  p     = v_FragPos;
    vec3  eye   = v_ViewPos;
    vec3  toEye = eye - p;
    float dist  = length(toEye);
    vec3  v     = toEye / max(dist, 1e-4);
    float fp    = owFootprint(p);
    bool pool = uShadingParams[4].x > 0.5;
    float restHeight = p.y;
    if (pool && owInsidePool(eye.xz)) restHeight = uShadingParams[4].y + owWaterMap(eye.xz).x;
    if (eye.y < restHeight) return owShadeWaterBelow(p, v, dist, fp);
    float lost, swellLost, shoal, fold;
    vec2  rest;
    vec3  before;
    vec4  all;
    vec2  slope;
    if (uShadingParams[4].x > 0.5) {
        slope = owPoolFineWaves(p.xz, fp, lost).yz;
    } else {
        slope = owWaveSlope(p.xz, uShadingTime, fp, lost) + owSwellSlope(fp, rest, shoal, fold, before, swellLost, all);
        lost += swellLost;
    }
    vec4  wm    = owWaterMap(p.xz);  // the ripples and foam of what goes on in it
    slope      += wm.zw * (uShadingParams[4].x > 0.5 ? 1.0 : kOwRippleSteep);
    vec3  n     = normalize(vec3(-slope.x, 1.0, -slope.y));
    if (dot(n, v) < 0.02) n = normalize(n + v * (0.02 - dot(n, v)));  // no face of a wave turned from the eye
    vec3 transmitted = pool ? refract(-v, n, 1.0 / kOwWaterIor) : -v;
    float NoV   = clamp(dot(n, v), 1e-3, 1.0);
    float rough = clamp(uShadingParams[3].w + sqrt(lost) * 1.6 + 0.08 * smoothstep(200.0, 3000.0, dist), 0.02, 0.35);

    // What lies under the surface: the floor as drawn so far, seen through the water. The wave
    // bends the ray more the more water it goes through (a floor 4 m down swims, one at the ankles
    // hardly moves): how deep it is straight down first, then the bent look.
    vec2  size  = vec2(textureSize(uGlassBehind, 0));
    vec2  uv    = gl_FragCoord.xy / size;
    float surfW = 1.0 / gl_FragCoord.w;
    float straightW = ssrSceneAhead(uv);
    vec2 bent = uv;
    float path = 0.0;
    vec3 receiver = p;
    if (pool) {
        if (uGlassBehindOn == 1) {
            path = clamp((straightW - surfW) * dist / max(surfW, 1e-3), 0.0, 8.0);
            if (isnan(path)) path = 0.0;
            receiver = p - v * path;
            vec2 refractedUv;
            float refractedPath;
            if (owPoolRefract(p, transmitted, refractedUv, refractedPath)) {
                bent = refractedUv;
                path = refractedPath;
                receiver = p + transmitted * path;
            }
        }
    } else {
        float thick = straightW > surfW ? clamp((straightW - surfW) * dist / max(surfW, 1e-3) * abs(v.y), 0.0, 4.0) : 0.0;
        if (isnan(thick)) thick = 4.0;
        bent += n.xz * (uShadingParams[1].w * (0.25 + 0.5 * thick) / max(surfW, 1.0));
        bent = clamp(bent, vec2(0.001), vec2(0.999));
        float behindW = ssrSceneAhead(bent);
        if (!(behindW > surfW)) {
            bent = uv;
            behindW = straightW;
        }
        path = clamp((behindW - surfW) * dist / max(surfW, 1e-3), 0.0, 400.0);
        if (isnan(path)) path = 400.0;
    }
    float depth = pool ? max(p.y - receiver.y, 0.0) : path * abs(v.y);
    vec3  absorb = uShadingParams[0].rgb;
    float scat   = uShadingParams[0].w;
    // The floor comes through as much as the water did not absorb or turn aside its light (a + b),
    // and most of what was turned aside goes on nearly the same way: clear water bends the floor
    // (the waves above) but does not blur it; it is lost into the water's colour (scatterIn) instead.
    vec3  through  = exp(-absorb * (path + depth)) * (exp(-scat * (path + depth)) + 0.85 * (1.0 - exp(-scat * (path + depth))));
    vec3  floorSeen = uGlassBehindOn == 1 ? textureLod(uGlassBehind, bent, 0.0).rgb : vec3(0.0);
    if (any(isnan(floorSeen)) || any(isinf(floorSeen))) floorSeen = vec3(0.0);

    // The sun on the water: where it is in shade (a bridge, a cloud) it neither glints nor lights
    // the water from inside.
    vec3  l       = normalize(uLightDirection);
    float sunSeen = uLightIntensity * cloudShade(p);
    if (uShadowsEnabled > 0.5 && uUseCSM == 1 && sunSeen > 0.0) {
        float viewDepth = abs((uView * vec4(p, 1.0)).z);
        sunSeen *= 1.0 - CalculateCascadedShadow(p, viewDepth, vec3(0.0, 1.0, 0.0), l) * sunShadowStrength();
    }
    vec3 sunLight = uLightColor * sunSeen;
    if (pool && uGlassBehindOn == 1 && sunSeen > 0.0 && l.y > 0.0 && owInsidePool(receiver.xz) && depth > 0.05) {
        float direct = clamp(sunSeen * l.y, 0.0, 1.0);
        if (uShadowsEnabled > 0.5 && uUseCSM == 1) {
            float viewDepth = abs((uView * vec4(receiver, 1.0)).z);
            direct *= 1.0 - CalculateCascadedShadow(receiver, viewDepth, vec3(0.0, 1.0, 0.0), l) * sunShadowStrength();
        }
        floorSeen *= owPoolCaustic(receiver, l, fp, direct * uShadingParams[4].z);
    }

    // Light scattered back up out of the water: the sky's and the sun's, in the water's colour,
    // as much more as the path is longer (the deep sea's blue; nothing where it is shallow).
    // Under cover (a wood's crowns, a roof) the baked light says how much of the sky is seen from
    // here: the water is lit by that, and mirrors the sky only as much (the rest: what stands round,
    // as bright as the light there). Out in the open, the sky as it is.
    vec3  skyUp  = owSkyIrradiance(vec3(0.0, 1.0, 0.0));
    float skySeen = 1.0;
    vec3  roundAbout = vec3(0.0);
    {
        vec4  cr, cg, cb, cs;
        float wP = probeCoefficients4(p, vec3(0.0, 1.0, 0.0), cr, cg, cb, cs);
        if (wP > 0.0 && uProbeSlabs >= 4) {
            // A world volume: the sky as much as it is seen from here, and the bounce.
            vec3 amb   = vec3(cr.x, cg.x, cb.x);
            vec3 up    = max(amb + vec3(cr.z, cg.z, cb.z), amb * 0.1);
            skySeen    = mix(1.0, probeSeen(cs, vec3(0.0, 1.0, 0.0)), wP);
            skyUp      = skyUp * skySeen + up * wP;
            roundAbout = amb * (wP / PI);
        } else if (wP > 0.0 && uProbeSkyRef > 0.0) {
            vec3 amb   = vec3(cr.x, cg.x, cb.x);
            vec3 up    = max(amb + vec3(cr.z, cg.z, cb.z), amb * 0.1);  // (facing up: the y term of dot(c.yzw, n))
            skySeen    = mix(1.0, clamp(probeLuma(amb) / uProbeSkyRef, 0.0, 1.0), wP);
            skyUp      = mix(skyUp, up, wP);
            roundAbout = amb * (wP / PI);
        }
    }
    vec3  lit      = skyUp / PI + sunLight * max(l.y, 0.0) / PI;
    vec3  ext      = absorb + vec3(uShadingParams[0].w);
    vec3  scatterIn = uShadingParams[1].rgb * lit * (uShadingParams[0].w / ext) * (1.0 - exp(-ext * path));

    // The sky and the scene mirrored.
    vec3  r = reflect(-v, n);
    r.y     = max(r.y, 0.015);
    r       = normalize(r);
    vec3 mirrored = uHasIBLCubemaps == 1 ? textureLod(uPrefilteredMap, r, sqrt(rough) * uMaxPrefilteredLod).rgb * uIBLIntensity : uSkyColor * uIBLIntensity;
    mirrored      = mirrored * skySeen + roundAbout * (1.0 - skySeen);
#ifndef SE_FEW_TEXTURES
    // Beyond the short contact ray the opposite bank can still be on screen.
    // Project to its depth twice, rejecting the shore hidden behind the observer
    // or by a foreground object. Use an angular footprint for the distant image.
    float reach = uShadingParams[4].w;
    if (!pool && reach > kSsrFurthest && uSsrOn != 0 && r.y < 0.65) {
        // An off-screen bank obscures the horizon. Approximate its diffuse
        // return from the incident light when the depth buffer has a nearer object.
        vec4 bank = uShadingParams[5];
        if (bank.w > 0.0) {
            float horizon = smoothstep(bank.w * 0.48, bank.w * 1.28, r.y);
            mirrored = mix(lit * bank.rgb, mirrored, horizon);
        }
        vec4 origin = uSsrViewProj * vec4(p, 1.0);
        vec4 stepClip = uSsrViewProj * vec4(r, 0.0);
        float t = reach * 0.5;
        float trust = 1.0;
        for (int i = 0; i < 2; ++i) {
            vec4 point = origin + stepClip * t;
            vec2 at = point.xy / max(point.w, 0.01) * 0.5 + 0.5;
            float ahead = ssrSceneAhead(clamp(at, vec2(0.0), vec2(1.0)));
            float nextT = (ahead - origin.w) / max(stepClip.w, 0.01);
            if (nextT > 0.0 && ahead > kSsrFurthest && nextT < reach) t = nextT;
            else trust = 0.0;
        }
        vec3 across;
        float edge;
        if (trust > 0.0 && ssrHistory(p + r * t, t * max(rough * rough, 0.008), across, edge)) {
            float weight = edge * (1.0 - smoothstep(reach * 0.8, reach, t)) * smoothstep(0.0, 4.0, t);
            mirrored = mix(mirrored, across, weight);
        }
    }
#endif
    vec4 seen     = screenReflection(p, n, r, min(rough, 0.3));
    if (seen.a > 0.0 && !any(isnan(seen.rgb))) mirrored = mix(mirrored, seen.rgb, seen.a);
    float F = pool ? owWaterFresnel(NoV, clamp(dot(-transmitted, n), 0.0, 1.0), 1.0 / kOwWaterIor)
                   : 0.02 + 0.98 * pow(1.0 - NoV, 5.0);

    // The sun's glint.
    vec3  h     = normalize(l + v);
    float NoL   = max(dot(n, l), 0.0);
    // Ripples finer than any drawn (the wind's capillary waves, centimetres) widen it into the
    // glitter path, made of points (owGlitter): their slopes as the small waves' (open water with
    // swells), a third as much on sheltered water (a pool: nearer a mirror).
    float sc    = uShadingParams[2].x * (uWaveCount > 0 ? 1.4 : 0.5) / 0.7;
    float a     = sqrt(max(rough * rough, 0.0015) * max(rough * rough, 0.0015) + sc * sc);
    float Fs    = 0.02 + 0.98 * pow(1.0 - max(dot(v, h), 0.0), 5.0);
    vec3  glint = sunLight * (D_GGX(max(dot(n, h), 0.0), a) * V_SmithGGXCorrelated(NoV, NoL, a) * Fs * NoL);
    glint       = min(glint, uLightColor * (uLightIntensity * 40.0));
    if (max(glint.r, max(glint.g, glint.b)) > 1e-3 * uLightIntensity) glint *= owGlitter(p, n, h, a, fp, uShadingTime);  // (most of the water: no glint to break up)

    // Foam: where the water runs thin over sand and rock and round anything standing in it (the
    // swash coming and going with the swell), on a few crests, and what the game's map says goes on
    // (a wake, a splash, someone wading). The lace of bubbles shows more of itself the more foam.
    float foamAmt = uShadingParams[2].w;
    float swash   = 0.5 + 0.5 * sin(uShadingTime * 0.9 + dot(p.xz, vec2(0.21, 0.13)));
    float shore   = 1.0 - smoothstep(0.0, 0.32 + 0.25 * swash, depth + 0.12 * (owNoise(p.xz * 0.7 + uShadingTime * 0.3) - 0.5));
    float crest   = smoothstep(0.88, 0.97, owFbm(p.xz * 0.06 + uShadingParams[3].xy * uShadingTime * 0.04, 4)) * smoothstep(0.82, 0.96, owNoise(p.xz * 0.9 + uShadingTime * 0.6));
    float crestShare = 0.45;
    if (uWaveCount > 0) {
        // With swells, foam where they make it. Whitecaps: where a crest's face folds over it
        // spills white, and the foam stays on the water it fell on, fading over a few seconds as
        // the crest runs on (the same water, as it was a moment ago: its fold then); broken into
        // patches along the crest by noise. Surf: where the depth has cut the waves down they are
        // breaking, white on their crests and fronts.
        crest = 0.0;
        float f0 = uWaveShape.z;
        if (f0 > -1e8) {
            // (A spilling crest is a sheet of white: past full, so the lace fills in.)
            float w = 1.4 * smoothstep(f0 + 0.04, f0 - 0.03, fold);
            w = max(w, 0.9 * smoothstep(f0 + 0.04, f0 - 0.03, before.x));
            w = max(w, 0.6 * smoothstep(f0 + 0.04, f0 - 0.03, before.y));
            w = max(w, 0.35 * smoothstep(f0 + 0.04, f0 - 0.03, before.z));
            crest = w * smoothstep(0.1, 0.45, owNoise(rest * 0.31 + 4.7) + 0.3 * w);
        }
        // Surf, where the shore's numbers say the depth breaks the waves (all.y): the white water
        // of each broken crest rides on its front (where the face is squeezed: its fold low) and is
        // left behind it as a lace fading over the next seconds; over the inner surf a scum of old
        // foam stays on the water between the waves.
        float surf;
        if (uWaveShoreOn == 1) {
            float brk  = smoothstep(0.08, 0.45, all.y);
            float bore = smoothstep(0.72, 0.38, fold);
            bore = max(bore, 0.75 * smoothstep(0.72, 0.38, before.x));
            bore = max(bore, 0.5 * smoothstep(0.72, 0.38, before.y));
            bore = max(bore, 0.3 * smoothstep(0.72, 0.38, before.z));
            surf = brk * (1.5 * bore + 0.3 * smoothstep(0.3, 0.75, all.y));
        } else {  // (the old cap: white where it cut the waves down)
            float rise = (p.y - uWaveShape.x) / max(shoal * uWaveShape.w, 0.05);
            surf = (1.0 - smoothstep(0.5, 0.95, shoal)) * step(0.02, shoal) * smoothstep(-0.2, 0.5, rise);
        }
        crest      = max(crest, surf);
        crestShare = 1.0;
    }
    float amount  = foamAmt * (shore * 1.1 * step(0.001, path) + crest * crestShare * (1.0 - smoothstep(300.0, 1200.0, dist))) + wm.y;
    float foam    = owFoamCover(p.xz - (pool ? 0.12 * wm.zw : vec2(0.0)), amount, fp);
    // Foam is white and rough: lit by the sky and the sun as it falls on the wave's face.
    vec3  foamLit = vec3(0.86) * (owSkyIrradiance(vec3(0.0, 1.0, 0.0)) / PI + sunLight * max(dot(n, l), 0.0) / PI);

    vec3 col = (1.0 - F) * (floorSeen * through + scatterIn) + F * mirrored + glint * (1.0 - foam);
    // Water stirred full of small bubbles under the foam: paler, milky, before it turns white.
    col     += foamLit * 0.18 * clamp(amount, 0.0, 1.0) * (1.0 - foam);
    col      = mix(col, foamLit, foam * 0.92);
    col      = safeRadiance(col);
    return vec4(col, 1.0);
}
