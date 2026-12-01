#version 430 core

// Smooths bounce.frag's grain along one axis (run across, then down), without carrying light
// over an edge: a neighbour much nearer or further than the point is left out.

in vec2 vTexCoord;
out vec4 FragColor;

layout(binding = 0) uniform sampler2D uSource;
layout(binding = 1) uniform sampler2D uDepth;
uniform vec2 uStep;  // one texel of the source along the axis
uniform vec4 uProj;

float ahead(vec2 uv) { return uProj.y / (textureLod(uDepth, uv, 0.0).r * 2.0 - 1.0 + uProj.x); }

void main() {
    float here  = ahead(vTexCoord);
    vec3  sum   = vec3(0.0);
    float total = 0.0;
    for (int i = -5; i <= 5; ++i) {
        vec2  uv = vTexCoord + uStep * float(i);
        float w  = exp(-float(i * i) / 18.0) * exp(-abs(ahead(uv) - here) / (0.06 + 0.03 * here));
        sum   += textureLod(uSource, uv, 0.0).rgb * w;
        total += w;
    }
    FragColor = vec4(sum / max(total, 1e-4), 1.0);
}
