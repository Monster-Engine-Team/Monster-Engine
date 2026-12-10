#version 430 core
// =============================================================================
// The transmittance table (AtmospherePass, 256 x 64): from a height, along a
// direction over the horizon, the share of the light that gets out of the air.
// Made again only when the air changes.
// =============================================================================
#include "../include/atmosphere.glsl"

in vec2 vTexCoord;
out vec4 FragColor;

void main() {
    float r, mu;
    atmTransmittanceRMu(gl_FragCoord.xy / ATM_TRANSMITTANCE_SIZE, r, mu);
    vec3  ro    = vec3(0.0, r, 0.0);
    vec3  rd    = vec3(sqrt(max(1.0 - mu * mu, 0.0)), mu, 0.0);
    float t     = max(atmHit(ro, rd, uAtmTop), 0.0);
    vec3  depth = vec3(0.0);
    const int N = 40;
    float dt    = t / float(N);
    for (int i = 0; i < N; ++i) depth += atmMediumAt(length(ro + rd * ((float(i) + 0.5) * dt))).extinct * dt;
    FragColor = vec4(exp(-depth), 1.0);
}
