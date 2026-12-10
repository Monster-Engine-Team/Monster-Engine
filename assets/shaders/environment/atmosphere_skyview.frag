#version 430 core
// =============================================================================
// The sky as the eye sees it from its height (AtmospherePass, 192 x 108, every
// frame): across, the bearing from the sun's (more columns by it); up, from the
// zenith to the horizon and on down to the ground under the eye (more rows by
// the horizon). The ground below the horizon is the planet's, lit and seen
// through the air: where nothing of the world's stands, the horizon meets it as
// it meets the sea, with no line ruled between them.
// =============================================================================
#define ATM_TABLES
#include "../include/atmosphere.glsl"

in vec2 vTexCoord;
out vec4 FragColor;

uniform float uAtmCameraR;  // km from the planet's middle
uniform vec3  uAtmToSun;    // world
uniform vec3  uAtmSunLight; // the sun's light above the air
uniform vec3  uAtmToMoon;
uniform vec3  uAtmMoonLight;

void main() {
    vec2  uv = gl_FragCoord.xy / ATM_SKYVIEW_SIZE;
    float x  = atmFromSub(uv.x, ATM_SKYVIEW_SIZE.x), y = atmFromSub(uv.y, ATM_SKYVIEW_SIZE.y);
    float r  = uAtmCameraR;
    float vHorizon = sqrt(max(r * r - uAtmBottom * uAtmBottom, 0.0));
    float beta     = acos(clamp(vHorizon / r, -1.0, 1.0));
    float zha      = ATM_PI - beta;
    float a;
    if (y < 0.5) {
        float k = 1.0 - 2.0 * y;
        a       = zha * (1.0 - k * k);
    } else {
        float k = 2.0 * y - 1.0;
        a       = zha + beta * k * k;
    }
    float c  = 1.0 - 2.0 * x * x;  // the cosine of the bearing from the sun's
    float sa = sin(a);
    vec3  rd = vec3(sa * c, cos(a), sa * sqrt(max(1.0 - c * c, 0.0)));
    vec3  ro = vec3(0.0, r, 0.0);
    // The sun along +x, at its height.
    float sunMu = clamp(uAtmToSun.y, -1.0, 1.0);
    vec3  L     = atmIntegrate(ro, rd, 1e9, vec3(sqrt(max(1.0 - sunMu * sunMu, 0.0)), sunMu, 0.0), 30, true).L * uAtmSunLight;
    if (dot(uAtmMoonLight, uAtmMoonLight) > 0.0) {
        // The moon on its own bearing, turned into the sun's frame.
        vec2  s  = normalize(uAtmToSun.xz + vec2(1e-6, 0.0)), m = normalize(uAtmToMoon.xz + vec2(1e-6, 0.0));
        float cb = dot(s, m), sb = s.x * m.y - s.y * m.x;
        float mu = clamp(uAtmToMoon.y, -1.0, 1.0), h = sqrt(max(1.0 - mu * mu, 0.0));
        L += atmIntegrate(ro, rd, 1e9, vec3(h * cb, mu, h * sb), 30, true).L * uAtmMoonLight;
    }
    FragColor = vec4(L, 1.0);
}
