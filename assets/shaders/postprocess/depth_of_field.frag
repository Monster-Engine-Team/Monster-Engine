#version 430 core

// A lens focused at one distance: what is nearer or further is a blur, a disc the wider the
// further from the plane in focus. Each point gathers the points round it whose own disc reaches
// it; what is behind a sharp thing does not spread over it.

in vec2 vTexCoord;
out vec4 FragColor;

layout(binding = 0) uniform sampler2D uScene;
layout(binding = 1) uniform sampler2D uDepth;
uniform vec4  uProj;     // x, y: the projection's [2][2] and [3][2]
uniform float uFocus;    // m to what is in focus
uniform float uRange;    // m either side of it that are sharp
uniform float uMaxBlur;  // the widest disc, as a share of the picture's height (0.012 is a portrait lens)
uniform float uNearShare;  // of the widest disc, for what is nearer than the focus (1: as a lens does)

float ahead(vec2 uv) { return uProj.y / (textureLod(uDepth, uv, 0.0).r * 2.0 - 1.0 + uProj.x); }

// The disc of a point this far ahead, 0..1 of the widest.
float disc(float d) {
    float off = abs(d - uFocus) - uRange;
    return clamp(off / max(uFocus * 0.75, 0.5), 0.0, 1.0) * (d < uFocus ? uNearShare : 1.0);
}

void main() {
    vec3  here  = textureLod(uScene, vTexCoord, 0.0).rgb;
    float dHere = ahead(vTexCoord);
    float cHere = disc(dHere);
    vec2  size  = vec2(textureSize(uScene, 0));
    vec2  reach = vec2(size.y / size.x, 1.0) * uMaxBlur;
    float grain = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    vec3  sum   = here;
    float total = 1.0;
    const int kTaps = 24;
    for (int i = 0; i < kTaps; ++i) {
        // A disc filled evenly (the golden angle), turned from pixel to pixel.
        float r   = sqrt((float(i) + 0.5) / float(kTaps));
        float phi = 2.39996323 * float(i) + 6.2831853 * grain;
        vec2  uv  = vTexCoord + vec2(cos(phi), sin(phi)) * r * reach;
        if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) continue;
        float d = ahead(uv), c = disc(d);
        // It reaches here if its own disc is this wide; and, behind this point, no further than
        // this point's own blur lets it (a sharp thing is not smeared by what is behind it).
        float w = smoothstep(r - 0.12, r + 0.12, d > dHere + 0.05 ? min(c, cHere) : c);
        vec3  s = textureLod(uScene, uv, 0.0).rgb;
        if (any(isnan(s)) || any(isinf(s))) continue;
        sum   += s * w;
        total += w;
    }
    FragColor = vec4(sum / total, 1.0);
}
