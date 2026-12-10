#version 430 core
// =============================================================================
// The light scattered twice and more (AtmospherePass, 32 x 32: across, the sun's
// height; up, the point's). Hillaire's way: the light scattered once towards a
// point from all round (L2), and the share of any light there that the air round
// it scatters back to it (f); each further order is the last times f, so all of
// them together are L2 / (1 - f). Made again only when the air changes.
// =============================================================================
#define ATM_TABLES
#include "../include/atmosphere.glsl"

in vec2 vTexCoord;
out vec4 FragColor;

void main() {
    vec2  uv    = gl_FragCoord.xy / 32.0;
    float muS   = atmFromSub(uv.x, 32.0) * 2.0 - 1.0;
    float r     = clamp(uAtmBottom + atmFromSub(uv.y, 32.0) * (uAtmTop - uAtmBottom), uAtmBottom + 0.01, uAtmTop - 0.01);
    vec3  ro    = vec3(0.0, r, 0.0);
    vec3  toSun = vec3(sqrt(max(1.0 - muS * muS, 0.0)), muS, 0.0);
    const float isotropic = 1.0 / (4.0 * ATM_PI);
    vec3 L2 = vec3(0.0), f = vec3(0.0);
    const int SIDE = 8, STEPS = 20;
    for (int i = 0; i < SIDE; ++i) {
        for (int j = 0; j < SIDE; ++j) {
            // Directions spread evenly over the sphere (even in the cosine and in the bearing).
            float cosT = 1.0 - 2.0 * (float(j) + 0.5) / float(SIDE);
            float sinT = sqrt(max(1.0 - cosT * cosT, 0.0));
            float phi  = 2.0 * ATM_PI * (float(i) + 0.5) / float(SIDE);
            vec3  rd   = vec3(cos(phi) * sinT, cosT, sin(phi) * sinT);
            float tTop = atmHit(ro, rd, uAtmTop), tBot = atmHit(ro, rd, uAtmBottom);
            float tEnd = tBot >= 0.0 ? tBot : max(tTop, 0.0);
            float dt   = tEnd / float(STEPS);
            vec3  T    = vec3(1.0);
            for (int k = 0; k < STEPS; ++k) {
                vec3      p     = ro + rd * ((float(k) + 0.5) * dt);
                AtmMedium m     = atmMediumAt(length(p));
                vec3      stepT = exp(-m.extinct * dt);
                vec3      ext   = max(m.extinct, vec3(1e-7));
                vec3      S     = atmSunAt(p, toSun) * m.scatter * isotropic;
                L2 += T * (S - S * stepT) / ext;
                f  += T * (m.scatter - m.scatter * stepT) / ext;
                T  *= stepT;
            }
            if (tBot >= 0.0) {
                vec3  p   = ro + rd * tBot;
                float muG = dot(normalize(p), toSun);
                L2 += T * atmTransmittance(uAtmBottom, muG) * max(muG, 0.0) * uAtmGround / ATM_PI;
            }
        }
    }
    // (Each direction's share of the sphere, times the isotropic phase: the mean over them.)
    L2 /= float(SIDE * SIDE);
    f  /= float(SIDE * SIDE);
    FragColor = vec4(L2 / max(vec3(1.0) - f, vec3(1e-3)), 1.0);
}
