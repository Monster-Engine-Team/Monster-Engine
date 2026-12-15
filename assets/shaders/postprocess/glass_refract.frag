#version 430 core
// What is behind the glass, seen through it bent (Unreal's DistortApplyScreenPS): the picture as it
// was before any glass, read where the glass's offsets say (the sum of every pane over the pixel,
// SceneRenderer::RenderGlassPass). Where no glass is, nothing is written. Behind rough glass, read
// blurred: from the mip of the picture whose blur matches the spread of light gone through glass so
// rough over the distance from the glass to what is behind it.
#include "../include/blue_noise.glsl"
uniform sampler2D uBehind;   // the picture so far, before the glass (the blurred mips, uRough 1)
uniform sampler2D uDistort;  // xy: the offset in uv; z: the panes' lobe variance, summed; w: how many panes
uniform sampler2D uClosest;  // the nearest pane's distance from the eye, metres
uniform int       uRough;    // 1: rough glass in view (the mips and uClosest were made)
uniform vec2      uTanHalf;  // the tangent of half the field of view, across and up
uniform float     uMaxMip;   // a blur of at most 5 % of the screen's width
uniform uint      uFrame;
out vec4 FragColor;

// Unreal's (Substrate.ush): the variance, square centimetres per centimetre gone, of the light let
// through by a surface this rough; none for a smooth one.
float VarianceFromRoughness(float r) {
    float r2 = r * r, r3 = r2 * r, r4 = r2 * r2;
    return clamp(-0.000332564 * r - 0.0168059 * r2 + 0.115569 * r3 - 0.0526336 * r4, 0.0, 1.0);
}

void main() {
    vec4 d = texelFetch(uDistort, ivec2(gl_FragCoord.xy), 0);
    if (d.w <= 0.0 || (dot(d.xy, d.xy) == 0.0 && d.z <= 0.0)) discard;
    vec2  size = vec2(textureSize(uDistort, 0));
    vec2  uv0  = gl_FragCoord.xy / size, uv = uv0 + d.xy;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) uv = uv0;
    float mip = 0.0;
    if (uRough == 1 && d.z > 0.0) {
        float scene   = min(textureLod(uBehind, uv, 0.0).a, textureLod(uBehind, uv, 4.0).a);
        float glass   = texelFetch(uClosest, ivec2(gl_FragCoord.xy), 0).r;
        float throughCm = max(0.0, scene - glass) * 100.0;
        // (Substrate's lobe variance back to a roughness.)
        float rough   = clamp(pow(max(0.0, d.z / (1.0 + d.z)), 1.0 / 1.1), 0.0, 1.0);
        float spreadCm = sqrt(VarianceFromRoughness(rough)) * throughCm;
        vec2  pixelCm2 = 100.0 * scene * uTanHalf / size;
        float spreadPx = spreadCm / max(min(pixelCm2.x, pixelCm2.y), 1e-6);
        // The read moved by blue noise over a third of the spread, to hide the coarse mips' texels.
        vec2  rnd = fract(blueNoise(ivec2(gl_FragCoord.xy)) + float(uFrame % 8u) * vec2(0.7548776662, 0.5698402910));
        uv  += (rnd - 0.5) * 0.3 * spreadPx / size;
        mip  = min(log2(max(spreadPx, 1e-6) / 2.0), uMaxMip);
    }
    FragColor = vec4(textureLod(uBehind, clamp(uv, vec2(0.0), vec2(1.0)), max(mip, 0.0)).rgb, 1.0);
}
