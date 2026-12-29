#version 430 core

// The log of the scene's luminance, averaged over each of this small target's cells (16 taps a
// cell): its smallest mip is then the picture's mean luminance (the geometric mean, which one
// bright lamp does not pull up). And beside it the same for the light on what is seen: the
// luminance of a grey card there, as a meter held in the scene reads it.
out vec4 FragColor;
in vec2 vTexCoord;

uniform sampler2D uTexture;
uniform vec2 uCell;  // one cell of this target, in the scene's texture coordinates
uniform int  uKnowsSurfaces;  // 1: the three below are this frame's
layout(binding = 1) uniform sampler2D  uDepth;
layout(binding = 2) uniform sampler2D  uAlbedo;    // white: not known (a texture has it)
layout(binding = 46) uniform usampler2D uSurface;  // packed_surface.glsl's

const vec3  kLuminance = vec3(0.2126, 0.7152, 0.0722);
const float kGreyCard  = 0.18;
const float kDarkest   = 0.04;  // under it a surface shows its gloss and the air more than its colour
const float kUnknown   = 0.15;  // what a pixel with no known colour counts for

// How much of the light it gets the surface at `at` gives back; 0: not known, or it mirrors (a metal).
float Reflectance(vec2 at) {
    float depth = textureLod(uDepth, at, 0.0).r;
    if (depth >= 1.0) return 0.0;
    uvec4 kept = texelFetch(uSurface, ivec2(at * vec2(textureSize(uSurface, 0))), 0);
    if (kept.x != 0u && abs(uintBitsToFloat(kept.x) - depth) < 1.5 / 16777216.0) {
        if (unpackUnorm4x8(kept.w).y > 0.5) return 0.0;
        return max(dot(pow(unpackUnorm4x8(kept.z).rgb, vec3(2.2)), kLuminance), kDarkest);
    }
    vec3 plain = textureLod(uAlbedo, at, 0.0).rgb;
    return min(plain.r, min(plain.g, plain.b)) > 0.98 ? 0.0 : max(dot(plain, kLuminance), kDarkest);
}

void main() {
    float sum = 0.0, lit = 0.0, known = 0.0;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            vec2 at = clamp(vTexCoord + uCell * (vec2(float(x), float(y)) + 0.5) * 0.25 - uCell * 0.5, vec2(0.0), vec2(0.99999));
            vec3 c  = texture(uTexture, at).rgb;
            if (any(isnan(c)) || any(isinf(c))) c = vec3(0.0);
            float seen = max(dot(c, kLuminance), 1e-4);
            float back = uKnowsSurfaces == 1 ? Reflectance(at) : 0.0;
            float w    = back > 0.0 ? 1.0 : kUnknown;
            sum += log(seen);
            lit += log(back > 0.0 ? seen * kGreyCard / back : seen) * w;
            known += w;
        }
    }
    // What is looked at counts for more than the top of the picture (the sky, a ceiling): the
    // mean is a weighted one, the weights kept beside it so that the mips average both.
    float weight = mix(1.0, 0.2, smoothstep(0.55, 0.95, vTexCoord.y));
    FragColor = vec4(sum / 16.0 * weight, weight, lit / 16.0 * weight, known / 16.0 * weight);
}