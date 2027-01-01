#version 430 core

// =============================================================================
// Volumetric light, at half resolution: what the air between the eye and the
// scene scatters towards the eye (rgb), and how much of the scene still comes
// through it (a). volumetric_composite.frag lays it over the picture.
//
// The air: a haze of the same density everywhere, and a fog that thins with
// height (thickest at uFogBase, falling by e every 1 / uFogFalloff metres).
// The sun, in steps along the view ray, where the shadow cascades let it
// through: shafts through a window, the shade of a wall. Lamps, each summed
// along the ray in closed form; those with a shadow map are stepped through
// it, so that what stands in a lamp's cone cuts a shaft of dark into it.
// =============================================================================

in vec2 vTexCoord;
out vec4 FragColor;

#include "../include/air_light.glsl"

// 1: over a pixel of sky only the stepped air near the eye. The sky drawn already holds the air
// beyond (AtmospherePass), and the clouds over it are given this same near air (CloudPass).
uniform int uSkyNear;

// The light from round about, where the air is: the screen probes' voxels seen from a grid fixed to
// the view (gi::FogGiVolume, Lumen's translucency volume), in place of one ambient colour everywhere.
// Two bands of spherical harmonics: the ambient band, and the directional one weighed over the three
// colours by it (Lumen's GetTranslucencyGIVolumeLighting). What comes towards the eye along `way` (from
// the eye to the point) by the air's phase: the harmonics against the phase's own, 1 and its
// anisotropy times the way (VolumetricFog.usf's RotatedHGZonalHarmonic), none below zero.
layout(binding = 6) uniform sampler3D uFogGi;
layout(binding = 7) uniform sampler3D uFogGiDirectional;
uniform int  uFogGiOn;
uniform mat4 uFogGiViewProj;
uniform vec2 uFogGiRange;  // near, far (m ahead of the eye)
vec3 ambientAt(vec3 p, vec3 way) {
    if (uFogGiOn == 0) return uAmbient;
    vec4 c = uFogGiViewProj * vec4(p, 1.0);
    if (c.w <= 0.0 || c.w >= uFogGiRange.y) return uAmbient;
    vec3 at      = clamp(vec3(c.xy / c.w * 0.5 + 0.5, log(max(c.w, uFogGiRange.x) / uFogGiRange.x) / log(uFogGiRange.y / uFogGiRange.x)), vec3(0.0), vec3(1.0));
    vec3 ambient = textureLod(uFogGi, at, 0.0).rgb;
    vec3 towards = textureLod(uFogGiDirectional, at, 0.0).rgb;  // y, z, x
    vec3 tint    = ambient / (dot(ambient, vec3(0.3, 0.59, 0.11)) + 1e-5);
    // Undo pi * Y00 and project the signed first band onto the phase function.
    float lean = dot(towards, vec3(-way.y, way.z, -way.x));
    return max(ambient * 1.12837917 + tint * (1.95441 * uAnisotropy * lean), vec3(0.0));
}

void main() {
    float depth = texture(uDepthTexture, vTexCoord).r;
    vec4  wp    = uInvViewProj * vec4(vTexCoord * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec3  ray   = wp.xyz / wp.w - uCameraPos;
    float len   = length(ray);
    vec3  dir   = ray / max(len, 1e-4);
    bool  sky   = depth >= 0.99999;
    float whole = sky ? (uSkyNear == 1 ? min(uMaxDistance, uFarDistance) : uFarDistance) : min(len, uFarDistance);
    float dist  = min(whole, uMaxDistance);

    int   steps   = clamp(uSteps, 4, 48);
    float stepLen = dist / float(steps);
    // Where the steps start: spread over the pixels, and moved on by the golden ratio each frame
    // (uTime goes on a 60th a frame), so that the frames volumetric_resolve.frag keeps cover the
    // step between them evenly.
    float jitter  = fract(noise(gl_FragCoord.xy) + 0.61803399 * floor(uTime * 60.0 + 0.5));
    float sunPhase = phase(dot(dir, uToSun), uAnisotropy);
    vec3  sun      = uSunColor * uSunIntensity * sunPhase;

    // The sun and the ambient light, in steps, through air that changes with height.
    vec3  scatter = vec3(0.0);
    float trans   = 1.0;
    for (int i = 0; i < steps; ++i) {
        vec3  p   = uCameraPos + dir * ((float(i) + jitter) * stepLen);
        float air = airAt(p.y);
        if (air <= 0.0) continue;
        vec3  in1 = ambientAt(p, dir);
        // (Under a cloud the air is in its shade too: the sun comes down between them in shafts.)
        if (uSunIntensity > 0.0) in1 += sun * sunVisible(p) * cloudShadeAir(p);
        float through = exp(-air * stepLen);
        // What this step scatters, seen through what lies before it and half of itself.
        scatter += trans * in1 * (1.0 - through);
        trans   *= through;
    }
    // Past the stepped part: the same air to the far distance, without the sun's shadow (the
    // haze over a far shore, the sky's horizon).
    if (whole > dist) {
        vec3  from = uCameraPos + dir * dist;
        float tau  = uDensity * (whole - dist) + fogDepth(from, dir, whole - dist);
        float through = exp(-tau);
        scatter += trans * (uAmbient + sun) * (1.0 - through);
        trans   *= through;
    }

    // Each lamp along the whole ray at once: the integral of 1/d^2 over the part of the ray
    // inside its range, times how much of that part its cone, its window and its shadow leave.
    for (int i = 0; i < uLightCount && i < MAX_LIGHTS; ++i) {
        float strength = uLightColor[i].w;
        if (strength <= 0.0) continue;
        vec3  c     = uLightPosRange[i].xyz;
        float range = max(uLightPosRange[i].w, 0.01);
        vec3  oc    = uCameraPos - c;
        float b     = dot(oc, dir);
        float h2    = dot(oc, oc) - b * b;
        if (h2 >= range * range) continue;            // the ray passes outside its reach
        float half1 = sqrt(range * range - h2);
        float ta    = max(-b - half1, 0.0), tb = min(-b + half1, min(len, uFarDistance));
        if (sky) tb = min(-b + half1, uFarDistance);
        if (tb <= ta) continue;
        float h     = sqrt(max(h2, 0.01));
        float sum   = (atan((tb + b) / h) - atan((ta + b) / h)) / h;
        bool  shadowed = uLightExtra[i].x > 0.5 && uSpotShadowCount > 0;
        int   taps  = shadowed ? 8 : 4;
        float cover = 0.0, weight = 0.0, air = 0.0;
        for (int k = 0; k < taps; ++k) {
            float t  = mix(ta, tb, (float(k) + (shadowed ? jitter : 0.5)) / float(taps));
            vec3  p  = uCameraPos + dir * t;
            vec3  to = p - c;
            float d2 = max(dot(to, to), 0.01);
            float f  = d2 / (range * range);
            float w  = clamp(1.0 - f * f, 0.0, 1.0);
            float close = 1.0 / d2;  // where the light is strong counts for more of the sum
            float lit  = cone(i, to * inversesqrt(d2)) * w * w;
            if (shadowed && lit > 0.0) lit *= lampVisible(i, p);
            cover  += lit * close;
            weight += close;
            air    += airAt(p.y);
        }
        cover /= max(weight, 1e-6);
        air   /= float(taps);
        float before = exp(-airAt(uCameraPos.y) * 0.5 * (ta + tb));  // the air between the eye and that stretch
        scatter += uLightColor[i].rgb * (strength * air * (1.0 / (4.0 * PI)) * sum * cover * before);
    }

    if (any(isnan(scatter)) || any(isinf(scatter))) scatter = vec3(0.0);
    FragColor = vec4(min(scatter, vec3(16.0)), clamp(trans, 0.0, 1.0));
}
