#version 430 core

// local_gi_first.frag's picture smoothed over its neighbours of the same surface (as far ahead,
// facing the same way). A shade drawn by a ray to each of a few patches has an edge a patch; at a
// quarter of the picture's size those edges showed on the floor as steps.

in vec2 vTexCoord;
layout(location = 0) out vec4 FragColor;
layout(location = 1) out vec4 OutOpen;
layout(location = 2) out vec4 OutLater;
layout(binding = 2) uniform sampler2D uLater;  // rgb the later bounces

layout(binding = 0) uniform sampler2D uFirst;  // rgb the light, a how far ahead
layout(binding = 1) uniform sampler2D uOpen;   // r, a the shares that pass what moves; g, b the normal, folded
vec2 giOctFold(vec3 d) {
    d /= max(abs(d.x) + abs(d.y) + abs(d.z), 1e-9);
    vec2 e = d.xy;
    if (d.z < 0.0) e = (vec2(1.0) - abs(d.yx)) * vec2(d.x >= 0.0 ? 1.0 : -1.0, d.y >= 0.0 ? 1.0 : -1.0);
    return e * 0.5 + 0.5;
}
vec3 giOctDir(vec2 e) {
    e = e * 2.0 - 1.0;
    vec3 v = vec3(e, 1.0 - abs(e.x) - abs(e.y));
    if (v.z < 0.0) v.xy = (vec2(1.0) - abs(v.yx)) * vec2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
    return normalize(v);
}

void main() {
    ivec2 at   = ivec2(gl_FragCoord.xy), size = textureSize(uFirst, 0);
    vec4  mid  = texelFetch(uFirst, at, 0), midOpen = texelFetch(uOpen, at, 0);
    vec3  n    = giOctDir(midOpen.gb);
    vec4  sum  = vec4(0.0);
    vec3  later = vec3(0.0);
    float mirror = 0.0;
    float total = 0.0;
    for (int j = -2; j <= 2; ++j) {
        for (int i = -2; i <= 2; ++i) {
            ivec2 c  = clamp(at + ivec2(i, j), ivec2(0), size - 1);
            vec4  t  = texelFetch(uFirst, c, 0), o = texelFetch(uOpen, c, 0);
            float same = max(dot(giOctDir(o.gb), n), 0.0);
            float w  = exp(-float(i * i + j * j) / 3.0) * exp(-abs(t.a - mid.a) / (0.04 + 0.02 * mid.a)) * same * same * same * same;
            sum += vec4(t.rgb, o.r) * w, mirror += o.a * w, later += texelFetch(uLater, c, 0).rgb * w, total += w;
        }
    }
    sum /= max(total, 1e-6);
    FragColor = vec4(sum.rgb, mid.a);
    OutOpen   = vec4(sum.a, midOpen.gb, mirror / max(total, 1e-6));
    OutLater  = vec4(later / max(total, 1e-6), 1.0);
}
