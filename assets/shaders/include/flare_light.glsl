// A pixel's light as the lens flares take it (lens_flare_pick.comp, lens_flare_blur.vert): less towards the picture's edges.
vec3 flareLight(sampler2D picture, vec2 uv) {
    vec2  p = uv - 0.5;
    float x = clamp(1.0 - dot(p, p), 0.0, 1.0);
    return textureLod(picture, uv, 0.0).rgb * (x * x);
}

// The exposure the picture will get after this (BloomPass::SetFlareExposure): set, and with the auto exposure the adapted
// luminance brought to the key, within its range (key, least and most exposure).
float flareExposure(sampler2D adapted, float set, float automatic, vec3 keyRange) {
    return automatic > 0.5 ? set * clamp(keyRange.x / max(texelFetch(adapted, ivec2(0), 0).r, 1e-3), keyRange.y, keyRange.z) : set;
}
