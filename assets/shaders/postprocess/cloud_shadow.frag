#version 430 core
// =============================================================================
// The shade the clouds and the smoke cast (CloudPass): for each point of a square
// of a level plane under them, how much of the sun gets down to it through what
// is above, and how high up what stops it is. A point of the world looks along
// the sun's rays to where they cross that plane and reads there
// (cloud_shade.glsl): the same for every point on one ray, so one flat map serves
// the ground, the walls and what moves between them.
//
// Drawn twice, into two maps: the sky's layer over kilometres (uWhat 0), and the
// volumes near the eye (banks of cloud, bodies of smoke) over a few hundred
// metres (uWhat 1). Each is marched only where it is: the layer between its base
// and its top, a volume between where the ray goes into its box and where it
// comes out, with the same density the picture of it is drawn from, so that a
// cloud's shadow has that cloud's shape.
// =============================================================================
#include "../include/cloud_density.glsl"

in vec2 vTexCoord;
out vec4 FragColor;

uniform int   uWhat;        // 0: the layer; 1: the volumes
uniform vec2  uMapMiddle;   // world x, z of the map's middle
uniform float uMapSide;     // m across
uniform vec2  uMapY;        // the plane's height, and the top of everything above it
uniform vec3  uToSun;
uniform int   uSkyHasIt;    // 1: what the cloud scatters comes with the sky's light (CloudySky), and is no part of the sun's

void main() {
    vec2  xz   = uMapMiddle + (vTexCoord - 0.5) * uMapSide;
    vec3  from = vec3(xz.x, uMapY.x, xz.y);
    // What is on the ray: how much (tau), and its first two moments in height over the plane.
    float tau = 0.0, m1 = 0.0, m2 = 0.0;
    if (uWhat == 0) {
        float thick = uMapY.y - uMapY.x;
        float sunUp = max(uToSun.y, 0.06);
        float len   = min(thick / sunUp, thick * 6.0);
        const int kSteps = 20;
        float dl = len / float(kSteps);
        for (int i = 0; i < kSteps; ++i) {
            vec3  p = from + uToSun * (dl * (float(i) + 0.5));
            float d = layerDensity(p, 1.0) * uDensity * dl;
            float h = p.y - uMapY.x;
            tau += d, m1 += d * h, m2 += d * h * h;
        }
    } else {
        // (One over the ray's direction, no part of it a division by nothing.)
        vec3 dir = uToSun;
        dir.x = abs(dir.x) < 1e-4 ? 1e-4 : dir.x;
        dir.z = abs(dir.z) < 1e-4 ? 1e-4 : dir.z;
        vec3 inv = 1.0 / dir;
        for (int v = 0; v < uVolCount && v < MAX_CLOUD_VOLUMES; ++v) {
            // Where the ray is inside this volume's box.
            vec3  t0 = (uVolMin[v].xyz - from) * inv, t1 = (uVolMax[v].xyz - from) * inv;
            vec3  lo = min(t0, t1), hi = max(t0, t1);
            float a  = max(max(lo.x, lo.y), max(lo.z, 0.0)), b = min(min(hi.x, hi.y), hi.z);
            if (b <= a) continue;
            const int kIn = 12;
            float dl = (b - a) / float(kIn);
            for (int i = 0; i < kIn; ++i) {
                vec3  p = from + uToSun * (a + dl * (float(i) + 0.5));
                float d = volDensity(v, p, 0.5) * uVolMin[v].w * dl;
                float h = p.y - uMapY.x;
                tau += d, m1 += d * h, m2 += d * h * h;
            }
        }
    }
    // What gets through. Light that goes straight through thins as Beer's law says; what has
    // been scattered on its way down gets through much more of a cloud than that, and a little
    // comes round it from the sky: under the thickest cloud the ground is dim, never black.
    float through = exp(-tau * 0.7);
    float light   = uSkyHasIt == 1 ? through : mix(0.10, 1.0, max(through, 0.28 * exp(-tau * 0.16)));
    float mid     = tau > 1e-5 ? m1 / tau : 0.0;
    float spread  = tau > 1e-5 ? sqrt(max(m2 / tau - mid * mid, 0.0)) : 0.0;
    float dark    = 1.0 - light;
    FragColor = vec4(light, mid * dark, spread * dark, 1.0);
}
