// =============================================================================
// The light in the air, shared by the passes that read it (volumetric.frag: the
// air's own glow; dust.frag: the specks in it): the frame's depth, the sun and
// its shadow cascades, the lamps and their shadow maps, how thick the air is.
// =============================================================================
#ifndef AIR_LIGHT_GLSL
#define AIR_LIGHT_GLSL

uniform sampler2D      uDepthTexture;    // the scene's depth
uniform sampler2DArray uShadowCascades;
layout(binding = 3) uniform sampler2DArrayShadow uSpotShadowMap;
#include "light_profile.glsl"

uniform mat4  uInvViewProj;
uniform mat4  uView;
uniform vec3  uCameraPos;

uniform vec3  uToSun;
uniform vec3  uSunColor;
uniform float uSunIntensity;
uniform int   uUseCSM;
uniform mat4  uCascadeMatrices[4];
uniform float uCascadeSplits[4];
uniform int   uCascadeCount;

uniform float uDensity;       // haze: scattering per metre, everywhere
uniform float uFogDensity;    // fog: scattering per metre at uFogBase
uniform float uFogFalloff;    // per metre of height
uniform float uFogBase;       // world height where the fog is thickest
uniform float uAnisotropy;    // how much the air scatters forwards (0: all round)
uniform float uMaxDistance;   // m: the ray is stepped this far
uniform float uFarDistance;   // m: and the fog is summed (unshadowed) to here, for the sky and what is far
uniform int   uSteps;
uniform vec3  uAmbient;       // light from all round that the air scatters (the sky's, the room's)
uniform float uTime;

#define MAX_LIGHTS 32
#define MAX_SPOT_SHADOWS 8
uniform int  uLightCount;
uniform vec4 uLightPosRange[MAX_LIGHTS];  // xyz: position, w: range
uniform vec4 uLightColor[MAX_LIGHTS];     // rgb: colour, w: intensity times how much of it the air takes
uniform vec4 uLightDirCone[MAX_LIGHTS];   // xyz: a spot's direction, w: 0 all round, else 2 + cos(half angle)
uniform vec4 uLightExtra[MAX_LIGHTS];     // x: 0 no shadow map, else 1 + its layer; z, w: a beam's core (point_lights.glsl)
uniform int  uSpotShadowCount;
uniform mat4 uSpotShadowMatrix[MAX_SPOT_SHADOWS];

const float PI = 3.14159265;

float noise(vec2 p) {  // interleaved gradient noise (Jimenez 2014)
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

float phase(float cosTheta, float g) {
    float d = 1.0 + g * g - 2.0 * g * cosTheta;
    return (1.0 - g * g) / (4.0 * PI * d * sqrt(max(d, 1e-4)));
}

float airAt(float y) { return uDensity + uFogDensity * exp(-max(y - uFogBase, 0.0) * uFogFalloff); }

// The fog along a ray of length d from `from` going `dir`, summed exactly (it only changes with
// height): the optical depth of the part that thins with height.
float fogDepth(vec3 from, vec3 dir, float d) {
    if (uFogDensity <= 0.0 || d <= 0.0) return 0.0;
    float h0   = max(from.y - uFogBase, 0.0);
    float rise = dir.y * uFogFalloff * d;
    float k    = abs(rise) > 1e-4 ? (1.0 - exp(-rise)) / rise : 1.0;
    return uFogDensity * exp(-h0 * uFogFalloff) * k * d;
}

#include "cloud_shade.glsl"

#include "sun_reach.glsl"

float sunVisible(vec3 p) {
    if (uUseCSM == 0) return 1.0;
    if (sunReachDark(vec4(p, 0.05))) return 0.0;
    float viewDepth = abs((uView * vec4(p, 1.0)).z);
    int   cascade   = uCascadeCount - 1;
    for (int i = 0; i < uCascadeCount; ++i) {
        if (viewDepth < uCascadeSplits[i]) { cascade = i; break; }
    }
    vec4 sc = uCascadeMatrices[cascade] * vec4(p, 1.0);
    vec3 pc = sc.xyz / sc.w * 0.5 + 0.5;
    if (pc.x < 0.0 || pc.x > 1.0 || pc.y < 0.0 || pc.y > 1.0 || pc.z < 0.0 || pc.z > 1.0) return 1.0;
    // Air samples need only depth precision slack. Surface bias lets sunlight through roofs.
    return pc.z - 0.000005 > texture(uShadowCascades, vec3(pc.xy, float(cascade))).r ? 0.0 : 1.0;
}

float lampVisible(int i, vec3 p) {
    float layer1 = uLightExtra[i].x;
    if (layer1 < 0.5 || uSpotShadowCount == 0) return 1.0;
    int  layer = int(layer1 + 0.5) - 1;
    vec4 sc    = uSpotShadowMatrix[layer] * vec4(p, 1.0);
    if (sc.w <= 0.0) return 1.0;
    vec3 q = sc.xyz / sc.w * 0.5 + 0.5;
    if (q.x <= 0.0 || q.x >= 1.0 || q.y <= 0.0 || q.y >= 1.0 || q.z >= 1.0) return 1.0;
    // (Faded as the lamp's map is: point_lights.glsl's shadowFade.)
    float fade = 1.0 - (layer1 - floor(layer1 + 0.5)) / 0.45;
    return mix(1.0, texture(uSpotShadowMap, vec4(q.xy, float(layer), q.z - 0.0006)), fade);
}

float cone(int i, vec3 fromLight) {
    float w = uLightDirCone[i].w;
    if (w < 0.5) return 1.0;
    float c        = dot(uLightDirCone[i].xyz, fromLight);
    float cosOuter = w - 2.0;
    if (uLightExtra[i].z > 3.5) return c >= cosOuter ? lightProfile(uLightExtra[i].z - 4.0, uLightDirCone[i].xyz, fromLight) : 0.0;  // (as spotCone)
    float cosInner = mix(cosOuter, 1.0, 0.45);
    float t        = clamp((c - cosOuter) / max(cosInner - cosOuter, 1e-4), 0.0, 1.0);
    float s        = t * t * (3.0 - 2.0 * t);
    float kind     = uLightExtra[i].z;
    if (kind > 1.5) {  // a beam with a core: as spotCone in point_lights.glsl
        float cosCore = uLightExtra[i].w - 2.0;
        float cosHot  = mix(cosCore, 1.0, 0.45);
        float u       = clamp((c - cosCore) / max(cosHot - cosCore, 1e-4), 0.0, 1.0);
        s             = mix(s * (kind - 2.0), 1.0, u * u * (3.0 - 2.0 * u));
    }
    return s;
}

#endif
