#version 430 core

// The luminance the eye is adapted to: eased from what it was to what the picture now shows.
out vec4 FragColor;
in vec2 vTexCoord;

uniform sampler2D uLogLuminance;  // its last mip: the mean of the logs
uniform sampler2D uPrevious;      // 1 x 1
uniform float uLastMip;
uniform int   uSpares;             // 1: what is lit brightest is not let burn out
uniform float uBlend;             // 0..1 of the way this frame (more when going darker to brighter)
uniform float uBlendDown;

const int   kBins = 64;
const float kFrom = -14.0, kStep = 0.375;  // stops: the light from 2^-14 to 2^10
const float kBright = 0.95;                // of what is seen: the light that a twentieth of it goes over
const float kOver = 1.0, kGives = 1.5;     // stops: how far over middle grey a grey there may come, and at most how much is given up for it

// The brightest of the light on what is seen (a log), by how it is spread over the picture.
float BrightLight() {
    float bins[kBins];
    for (int i = 0; i < kBins; ++i) bins[i] = 0.0;
    ivec2 size  = textureSize(uLogLuminance, 1);
    float whole = 0.0;
    for (int y = 0; y < size.y; ++y) {
        for (int x = 0; x < size.x; ++x) {
            vec2 light = texelFetch(uLogLuminance, ivec2(x, y), 1).ba;
            if (light.y <= 0.0) continue;
            bins[clamp(int((light.x / light.y * 1.442695 - kFrom) / kStep), 0, kBins - 1)] += light.y;
            whole += light.y;
        }
    }
    float under = 0.0;
    for (int i = 0; i < kBins; ++i) {
        if (under + bins[i] >= whole * kBright) return (kFrom + (float(i) + (whole * kBright - under) / max(bins[i], 1e-6)) * kStep) / 1.442695;
        under += bins[i];
    }
    return kFrom / 1.442695;
}

void main() {
    vec2  mean = textureLod(uLogLuminance, vec2(0.5), uLastMip).ba;  // weighted log of the light, and the weights
    float mid  = mean.r / max(mean.g, 1e-4);
    if (uSpares == 1) mid += clamp(BrightLight() - mid - kOver * 0.693147, 0.0, kGives * 0.693147);
    float now  = exp(mid);
    float was  = texelFetch(uPrevious, ivec2(0), 0).r;
    if (isnan(was) || isinf(was) || was <= 0.0) was = now;
    FragColor = vec4(was + (now - was) * (now > was ? uBlend : uBlendDown));
}