#version 430 core
// =============================================================================
// The air between the eye and what it sees (AtmospherePass, 32 x 32 x 32, every
// frame, one slice a draw): across and up the screen, and out from the eye to
// uAtmAerialKm, the slices closer near the eye (the slice's distance goes as the
// square of its number). rgb: the light the air scatters towards the eye over
// that distance; a: the share of what lies behind that comes through.
// =============================================================================
#define ATM_TABLES
#include "../include/atmosphere.glsl"

in vec2 vTexCoord;
out vec4 FragColor;

uniform float uAtmCameraR;
uniform vec3  uAtmToSun;
uniform vec3  uAtmSunLight;
uniform vec3  uAtmToMoon;
uniform vec3  uAtmMoonLight;
uniform mat4  uInvViewRot;    // clip space to a world direction (the view's rotation and projection only)
uniform float uAtmAerialKm;
uniform int   uSlice;

void main() {
    vec2  uv   = gl_FragCoord.xy / 32.0;
    vec4  far  = uInvViewRot * vec4(uv * 2.0 - 1.0, 1.0, 1.0);
    vec3  rd   = normalize(far.xyz / far.w);
    float w    = (float(uSlice) + 0.5) / 32.0;
    float d    = uAtmAerialKm * w * w;
    vec3  ro   = vec3(0.0, uAtmCameraR, 0.0);
    int   n    = clamp(uSlice + 2, 4, 16);
    AtmRay a   = atmIntegrate(ro, rd, d, uAtmToSun, n, false);
    vec3   L   = a.L * uAtmSunLight;
    if (dot(uAtmMoonLight, uAtmMoonLight) > 0.0) L += atmIntegrate(ro, rd, d, uAtmToMoon, n, false).L * uAtmMoonLight;
    FragColor = vec4(L, dot(a.T, vec3(1.0 / 3.0)));
}
