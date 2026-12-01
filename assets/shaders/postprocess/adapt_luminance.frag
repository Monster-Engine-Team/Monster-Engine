#version 430 core

// The luminance the eye is adapted to: eased from what it was to what the picture now shows.
out vec4 FragColor;
in vec2 vTexCoord;

uniform sampler2D uLogLuminance;  // its last mip: the mean of the logs
uniform sampler2D uPrevious;      // 1 x 1
uniform float uLastMip;
uniform float uBlend;             // 0..1 of the way this frame (more when going darker to brighter)
uniform float uBlendDown;

void main() {
    vec2  mean = textureLod(uLogLuminance, vec2(0.5), uLastMip).rg;  // weighted log, and the weights
    float now  = exp(mean.r / max(mean.g, 1e-4));
    float was  = texelFetch(uPrevious, ivec2(0), 0).r;
    if (isnan(was) || isinf(was) || was <= 0.0) was = now;
    FragColor = vec4(was + (now - was) * (now > was ? uBlend : uBlendDown));
}