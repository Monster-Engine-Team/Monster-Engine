// The light a bake left for a surface (BakedLight.h): over pi, so that the surface's colour times it is
// what the surface sends back. With it how that light leans, for a normal map's normals: along the
// surface's own normal what is read is the light as stored, whatever the lean says.
#ifndef BAKED_LIGHT_GLSL
#define BAKED_LIGHT_GLSL

layout(binding = 46) uniform sampler2D      uBakedLight;
layout(binding = 47) uniform sampler2DArray uBakedLean;
uniform int   uBakedKind;         // BakedLean
uniform int   uBakedCubic;
uniform int   uBakedHoldsAll;     // BakedLight::HoldsSunAndLamps
uniform int   uBakedReflections;
uniform float uBakedScaleUp;      // the pre-exposure

// The cubic B-spline out of four bilinear reads: its sixteen weights fall into four groups, each read
// between two texels, nearer the heavier one. `at`: the low places in xy, the high in zw; `low`: the low
// ones' weight.
void bakedSpline(vec2 uv, vec2 size, out vec4 at, out vec2 low) {
    vec2 p = uv * size - 0.5, f = fract(p), f2 = f * f, f3 = f2 * f;
    vec2 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0, w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0, w3 = f3 / 6.0;
    low = w0 + w1;
    vec2 base = floor(p) + 0.5;
    at = vec4((base - 1.0 + w1 / low) / size, (base + 1.0 + w3 / (1.0 - low)) / size);
}
vec4 bakedLightAt(vec4 at, vec2 low) {
    return mix(mix(textureLod(uBakedLight, at.zw, 0.0), textureLod(uBakedLight, at.xw, 0.0), low.x),
               mix(textureLod(uBakedLight, at.zy, 0.0), textureLod(uBakedLight, at.xy, 0.0), low.x), low.y);
}
vec4 bakedLeanAt(vec4 at, vec2 low, float layer) {
    return mix(mix(textureLod(uBakedLean, vec3(at.zw, layer), 0.0), textureLod(uBakedLean, vec3(at.xw, layer), 0.0), low.x),
               mix(textureLod(uBakedLean, vec3(at.zy, layer), 0.0), textureLod(uBakedLean, vec3(at.xy, layer), 0.0), low.x), low.y);
}

// How much light a surface facing n gets, over the mean of all facings, where the light's first
// harmonics over its mean are `lean`: the curved profile that keeps both and never falls below zero.
float bakedShape(vec3 lean, vec3 n) {
    float size2 = dot(lean, lean);
    if (size2 < 1e-8) return 1.0;
    float size = sqrt(size2), k = min(size, 1.0);
    float q = max(0.5 + 0.5 * dot(lean, n) / size, 0.0), p = 1.0 + 2.0 * k, a = (1.0 - k) / (1.0 + k);
    return a + (1.0 - a) * (p + 1.0) * pow(q, p);
}
// (Held off zero, or a texel lit from behind would be multiplied without end.)
const float kBakedLeastShape = 0.02;
float bakedTurned(vec3 lean, vec3 own, vec3 n) { return (bakedShape(lean, n) + kBakedLeastShape) / (bakedShape(lean, own) + kBakedLeastShape); }

// `light` along n, on a surface whose own normal is `own`.
vec3 bakedAlong(vec3 light, vec4 lean0, vec4 lean1, vec4 lean2, vec3 own, vec3 n) {
    if (uBakedKind == 1) {
        vec3  to   = lean0.rgb * 2.0 - 1.0;
        float size = max(length(to), 1e-4);
        return light * (1.0 - lean0.a + lean0.a * (max(dot(to, n) / size, 0.0) + kBakedLeastShape) / (max(dot(to, own) / size, 0.0) + kBakedLeastShape));
    }
    if (uBakedKind == 2) return light * bakedTurned(lean0.rgb * 2.0 - 1.0, own, n);
    if (uBakedKind == 3) {
        vec3 x = lean0.rgb * 2.0 - 1.0, y = lean1.rgb * 2.0 - 1.0, z = lean2.rgb * 2.0 - 1.0;
        return light * vec3(bakedTurned(vec3(x.r, y.r, z.r), own, n), bakedTurned(vec3(x.g, y.g, z.g), own, n), bakedTurned(vec3(x.b, y.b, z.b), own, n));
    }
    return light;
}

// rgb: the light on a surface facing n; a: 1 where it has any baked. `at`: its place in the map; -1: none;
// -2: the light is its vertices' own, in the four after it.
vec4 bakedLight(vec2 at, vec4 light, vec4 lean0, vec4 lean1, vec4 lean2, vec3 own, vec3 n) {
    if (at.x < 0.0 && at.x > -1.5) return vec4(0.0);
    if (at.x >= 0.0) {
        lean0 = lean1 = lean2 = vec4(0.0);
        if (uBakedCubic == 1) {
            vec4 places;
            vec2 low;
            bakedSpline(at, vec2(textureSize(uBakedLight, 0)), places, low);
            light = bakedLightAt(places, low);
            if (uBakedKind != 0) lean0 = bakedLeanAt(places, low, 0.0);
            if (uBakedKind == 3) lean1 = bakedLeanAt(places, low, 1.0), lean2 = bakedLeanAt(places, low, 2.0);
        } else {
            light = textureLod(uBakedLight, at, 0.0);
            if (uBakedKind != 0) lean0 = textureLod(uBakedLean, vec3(at, 0.0), 0.0);
            if (uBakedKind == 3) lean1 = textureLod(uBakedLean, vec3(at, 1.0), 0.0), lean2 = textureLod(uBakedLean, vec3(at, 2.0), 0.0);
        }
    }
    return vec4(max(bakedAlong(light.rgb, lean0, lean1, lean2, own, n), vec3(0.0)) * uBakedScaleUp, 1.0);
}

#endif
