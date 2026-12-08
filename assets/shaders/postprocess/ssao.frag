#version 430 core

// =============================================================================
// Ambient occlusion from the depth buffer, by horizons (GTAO: Jimenez et al.
// 2016, "Practical Real-Time Strategies for Accurate Indirect Occlusion").
//
// For each pixel, a few slices through the view direction; in each, the depth
// buffer is walked both ways and the highest point found on each side is the
// horizon that side; the sky a surface sees between its two horizons, weighted
// by the cosine to its normal, has a closed form. A surface with nothing near it
// sees all of its sky whatever its shape: a ball alone is not darkened at its
// rim (the hemisphere of samples this replaced counted the ball's own far side
// as something in the way).
// =============================================================================

out float FragColor;
in vec2 vTexCoord;

uniform sampler2D uDepthTexture;
uniform sampler2D uNormalTexture;
uniform sampler2D uNoiseTexture;   // kept for the pass that feeds it; the pattern here is worked out

uniform vec3 uSamples[64];         // (unused: the old kernel)
uniform mat4 uProjection;
uniform mat4 uInvProjection;       // (worked out once on the CPU, not for every sample)
uniform mat4 uView;
uniform vec2 uNoiseScale;
uniform float uRadius;             // m: how far something still shades
uniform float uBias;
uniform float uIntensity;
uniform int uKernelSize;

const float PI = 3.14159265;
const int   SLICES = 2;
const int   STEPS  = 6;

vec3 viewPosition(vec2 uv) {
    float depth = texture(uDepthTexture, uv).r;
    vec4  clip  = vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec4  view  = uInvProjection * clip;
    return view.xyz / view.w;
}

float noise(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }

void main() {
    float depth = texture(uDepthTexture, vTexCoord).r;
    if (depth >= 1.0) {
        FragColor = 1.0;
        return;
    }
    vec3 P = viewPosition(vTexCoord);
    vec3 N = texture(uNormalTexture, vTexCoord).rgb;
    if (length(N) < 0.1) {
        FragColor = 1.0;
        return;
    }
    // The G-buffer holds the world normal as it is, signed (it was read here as if packed into
    // 0..1, which turned every normal towards -1, -1, -1).
    N = normalize(mat3(uView) * normalize(N));
    vec3  V = normalize(-P);
    float radius = max(uRadius, 0.05);
    // The radius as it shows on the screen at this depth, in texture coordinates.
    vec2  reach = radius * vec2(uProjection[0][0], uProjection[1][1]) * 0.5 / max(-P.z, 0.05);
    if (max(reach.x, reach.y) < 0.002) {  // too far for it to cover a pixel or two
        FragColor = 1.0;
        return;
    }
    reach = min(reach, vec2(0.25));
    // The slices of a pixel are few; those of its 4 x 4 neighbours are turned to fall between
    // them (an ordered pattern), and the blur that follows averages the lot: 32 directions.
    const float order[16] = float[16](0.0, 8.0, 2.0, 10.0, 12.0, 4.0, 14.0, 6.0, 3.0, 11.0, 1.0, 9.0, 15.0, 7.0, 13.0, 5.0);
    ivec2 cell  = ivec2(gl_FragCoord.xy) & 3;
    float turn  = (order[cell.x + 4 * cell.y] + 0.5) / 16.0;
    float start = (order[(cell.y + 4 * cell.x + 5) & 15] + 0.5) / 16.0;
    float fadeRange = 0.6 * radius, fadeFrom = radius - fadeRange;

    float seen = 0.0;
    for (int slice = 0; slice < SLICES; ++slice) {
        float phi   = (float(slice) + turn) / float(SLICES) * PI;
        vec2  omega = vec2(cos(phi), sin(phi));
        vec3  dir   = vec3(omega, 0.0);
        vec3  ortho = dir - dot(dir, V) * V;
        vec3  axis  = normalize(cross(dir, V));
        vec3  projN = N - axis * dot(N, axis);
        float projLen = length(projN);
        if (projLen < 1e-4) continue;
        float cosN = clamp(dot(projN, V) / projLen, 0.0, 1.0);
        float n    = sign(dot(ortho, projN)) * acos(cosN);
        // Nothing seen yet: each horizon lies in the surface's own plane.
        float low0 = cos(n + PI * 0.5), low1 = cos(n - PI * 0.5);
        float hor0 = low0, hor1 = low1;
        for (int i = 0; i < STEPS; ++i) {
            float s   = (float(i) + start) / float(STEPS);
            vec2  off = omega * reach * (s * s + 0.02);  // closer together near the pixel
            vec3  d0  = viewPosition(vTexCoord + off) - P;
            vec3  d1  = viewPosition(vTexCoord - off) - P;
            float l0  = length(d0), l1 = length(d1);
            // What is further than the radius counts for less, then for nothing.
            float w0  = clamp((radius - l0) / fadeRange + fadeFrom / fadeRange * 0.0, 0.0, 1.0);
            float w1  = clamp((radius - l1) / fadeRange + fadeFrom / fadeRange * 0.0, 0.0, 1.0);
            hor0 = max(hor0, mix(low0, dot(d0 / max(l0, 1e-5), V), w0));
            hor1 = max(hor1, mix(low1, dot(d1 / max(l1, 1e-5), V), w1));
        }
        float h0 = -acos(clamp(hor1, -1.0, 1.0));
        float h1 =  acos(clamp(hor0, -1.0, 1.0));
        h0 = n + clamp(h0 - n, -PI * 0.5, PI * 0.5);
        h1 = n + clamp(h1 - n, -PI * 0.5, PI * 0.5);
        float arc0 = (cosN + 2.0 * h0 * sin(n) - cos(2.0 * h0 - n)) * 0.25;
        float arc1 = (cosN + 2.0 * h1 * sin(n) - cos(2.0 * h1 - n)) * 0.25;
        seen += projLen * (arc0 + arc1);
    }
    // Not cut at 1 here: one pixel's few slices read over and under what is true, and it is their
    // mean (the blur's) that is right. Cut before, the mean would come out too dark.
    FragColor = max(seen / float(SLICES), 0.0);
}
