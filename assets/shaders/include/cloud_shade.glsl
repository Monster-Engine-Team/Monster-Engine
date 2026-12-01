#ifndef CLOUD_SHADE_GLSL
#define CLOUD_SHADE_GLSL
// =============================================================================
// The shade of the clouds and the smoke (CloudPass): how much of the sun comes
// through them to a point of the world.
//
// Two maps, each a square of a level plane: the layer's (the cumulus a kilometre
// up: kilometres across, coarse) and the volumes' (the banks and the bodies of
// smoke near the eye: a few hundred metres, fine). A point follows the sun's ray
// through itself to each plane and reads there
//   r   how much of the sun gets through everything on that ray,
//   g   how high up, on average, what stops it is (m over the plane), and
//   b   how far either side of that it spreads (m),
// g and b weighted by 1 - r so that they blend across texels as the shade does.
// From g and b a point knows how much of that is above itself: the ground under
// a bank is in its shade, a roof that stands out of the top of it is in the sun,
// and what is inside it is somewhere between.
// =============================================================================
layout(binding = 20) uniform sampler2DArray uCloudShadeMap;  // layer 0: the sky's layer; 1: the volumes
uniform vec4 uCloudShade;      // x: 1 where the layer's map is there; y: 1 where the volumes' is
uniform vec4 uCloudShadeSun;   // xyz: towards the sun
uniform vec4 uCloudShadeFar;   // the layer's map. x: the height of its plane; yz: its middle (world x, z); w: 1 / its side (m)
uniform vec4 uCloudShadeNear;  // the volumes' map, the same

// The map read smoothly: a cubic through the sixteen texels round the point, as four taps of the
// sampler's own blend. (Blended in straight lines a shadow's edge shows the texels as diamonds.)
vec4 cloudShadeSmooth(vec2 uv, float layer) {
    vec2 size = vec2(textureSize(uCloudShadeMap, 0).xy);
    vec2 x    = uv * size - 0.5;
    vec2 i    = floor(x), f = x - i;
    vec2 f2   = f * f, f3 = f2 * f;
    vec2 w0   = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;
    vec2 w1   = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
    vec2 w3   = f3 / 6.0;
    vec2 w2   = 1.0 - w0 - w1 - w3;
    vec2 g0   = w0 + w1, g1 = w2 + w3;
    vec2 h0   = (i - 0.5 + w1 / g0) / size, h1 = (i + 1.5 + w3 / g1) / size;
    return (textureLod(uCloudShadeMap, vec3(h0.x, h0.y, layer), 0.0) * g0.x + textureLod(uCloudShadeMap, vec3(h1.x, h0.y, layer), 0.0) * g1.x) * g0.y +
           (textureLod(uCloudShadeMap, vec3(h0.x, h1.y, layer), 0.0) * g0.x + textureLod(uCloudShadeMap, vec3(h1.x, h1.y, layer), 0.0) * g1.x) * g1.y;
}

// One map's word on a point. `fine`: read with the cubic (surfaces), or as the sampler blends
// (the many steps of a ray through the air).
float cloudShadeOf(vec4 map, float layer, vec3 p, bool fine) {
    vec3  q  = p + uCloudShadeSun.xyz * ((map.x - p.y) / uCloudShadeSun.y);
    vec2  uv = (q.xz - map.yz) * map.w + 0.5;
    vec2  e  = min(uv, 1.0 - uv);
    float in_ = clamp(min(e.x, e.y) * 12.0, 0.0, 1.0);  // out of the map: in the sun, the edge eased
    if (in_ <= 0.0) return 1.0;
    vec4  s  = fine ? cloudShadeSmooth(uv, layer) : textureLod(uCloudShadeMap, vec3(uv, layer), 0.0);
    float dark = clamp(1.0 - s.r, 0.0, 1.0);
    if (dark <= 0.002) return 1.0;
    // How much of what casts it is above the point.
    float mid   = s.g / dark, spread = s.b / dark;
    float h     = p.y - map.x;
    float above = 1.0 - smoothstep(mid - 1.7 * spread - 0.5, mid + 1.7 * spread + 0.5, h);
    return 1.0 - dark * above * in_;
}

float cloudShade(vec3 p) {
    if (uCloudShadeSun.y < 0.05) return 1.0;
    float s = 1.0;
    if (uCloudShade.x > 0.5) s *= cloudShadeOf(uCloudShadeFar, 0.0, p, true);
    if (uCloudShade.y > 0.5) s *= cloudShadeOf(uCloudShadeNear, 1.0, p, true);
    return s;
}
// The same for a step of a ray through the air: one tap a map.
float cloudShadeAir(vec3 p) {
    if (uCloudShadeSun.y < 0.05) return 1.0;
    float s = 1.0;
    if (uCloudShade.x > 0.5) s *= cloudShadeOf(uCloudShadeFar, 0.0, p, false);
    if (uCloudShade.y > 0.5) s *= cloudShadeOf(uCloudShadeNear, 1.0, p, false);
    return s;
}
// The layer's alone: what a bank or a body of smoke under the sky's clouds has of the sun.
float cloudShadeLayer(vec3 p) {
    if (uCloudShadeSun.y < 0.05 || uCloudShade.x < 0.5) return 1.0;
    return cloudShadeOf(uCloudShadeFar, 0.0, p, false);
}

#endif
