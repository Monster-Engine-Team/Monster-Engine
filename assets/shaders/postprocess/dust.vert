#version 430 core
// dust.vert - the specks of dust in the air (dust.frag), one triangle a speck, no vertices of their own.
// They hang in the world, not on the screen: a grid of cells round the eye (VolumetricPass::DrawDust gives
// the box of cells the view can hold), each with one speck or none (the more dust, the more of them),
// each speck drifting a little about its place. The light on a speck is worked out here, once: the sun's
// where the shadow cascades let it through, each lamp's where its shadow map (or, without one, the
// shapes that stand still: traced_shadow.glsl) does.

flat out vec3 vSpeck;  // from the eye
flat out vec3 vLight;

#include "../include/air_light.glsl"
#include "../include/traced_shadow.glsl"
#include "../include/dust.glsl"

uniform float uDust;       // how much dust (a lived-in room 1)
uniform vec2  uScreen;     // the picture's size in pixels
uniform mat4  uViewProj;
uniform ivec3 uCellsFrom;  // the box's first cell
uniform ivec3 uCells;      // ... and how many each way

const float kHalfWidth = 2.0;  // pixels round its middle: more than a speck shows over (dust.frag)

vec4 hash4(ivec3 c) {
    uvec3 v = uvec3(c + ivec3(4096));
    uint  h = v.x * 0x8da6b343u ^ v.y * 0xd8163841u ^ v.z * 0xcb1ab31fu;
    vec4  r;
    for (int i = 0; i < 4; ++i) {
        h ^= h >> 16;
        h *= 0x7feb352du;
        h ^= h >> 15;
        h *= 0x846ca68bu;
        h ^= h >> 16;
        r[i] = float(h & 0xffffffu) / 16777216.0;
    }
    return r;
}

// The light falling on a speck at p, as it is sent towards the eye (along -dir).
vec3 lightAt(vec3 p, vec3 dir) {
    vec3 sum = vec3(0.0);
    if (uSunIntensity > 0.0) sum += uSunColor * uSunIntensity * (4.0 * PI * phase(dot(dir, uToSun), 0.5)) * sunVisible(p);
    for (int i = 0; i < uLightCount && i < MAX_LIGHTS; ++i) {
        float strength = uLightColor[i].w;
        vec3  to       = p - uLightPosRange[i].xyz;
        float range    = max(uLightPosRange[i].w, 0.01);
        float d2       = max(dot(to, to), 0.01);
        if (strength <= 0.0 || d2 >= range * range) continue;
        float f   = d2 / (range * range);
        float w   = clamp(1.0 - f * f, 0.0, 1.0);
        vec3  out1 = to * inversesqrt(d2);
        float lit = cone(i, out1) * w * w;
        if (lit <= 0.0) continue;
        if (uLightExtra[i].x > 0.5 && uSpotShadowCount > 0) lit *= lampVisible(i, p);
        else if (occludedStatic(p, uLightPosRange[i].xyz - out1 * 0.05)) continue;
        sum += uLightColor[i].rgb * (strength * lit / d2) * (4.0 * PI * phase(dot(dir, -out1), 0.5));
    }
    return sum;
}

void main() {
    vSpeck      = vLight = vec3(0.0);
    gl_Position = vec4(2.0, 2.0, 2.0, 1.0);  // (no speck: the three corners at one place, off the picture)
    int   at    = gl_VertexID / 3;
    ivec3 cell  = uCellsFrom + ivec3(at % uCells.x, (at / uCells.x) % uCells.y, at / (uCells.x * uCells.y));
    vec4  h     = hash4(cell);
    if (h.w >= clamp(0.22 * uDust, 0.0, 0.9)) return;  // of the cells, those that hold a speck
    // Somewhere in the middle of its cell, wandering a few millimetres.
    vec3 wander = 0.012 * vec3(sin(uTime * (0.21 + 0.17 * h.x) + 6.28 * h.y), sin(uTime * (0.13 + 0.11 * h.y) + 6.28 * h.z),
                               sin(uTime * (0.17 + 0.15 * h.z) + 6.28 * h.x));
    vec3  m     = (vec3(cell) + 0.2 + 0.6 * h.xyz) * kDustCell + wander;
    vec3  om    = m - uCameraPos;
    float away  = length(om);
    vec4  clip  = uViewProj * vec4(m, 1.0);
    vec2  half_ = 2.0 * kHalfWidth / uScreen;
    if (away <= kDustNearest || away >= kDustReach || clip.w <= 0.0 || any(greaterThan(abs(clip.xy), clip.w * (1.0 + half_)))) return;
    // Brighter or dimmer speck by speck, and fading in from the far end.
    float size = 0.35 + 0.9 * fract(h.x * 13.7 + h.z * 7.1);
    vLight     = lightAt(m, om / away) * (0.08 * size * (1.0 - smoothstep(0.7 * kDustReach, kDustReach, away)));
    if (vLight == vec3(0.0)) return;
    vSpeck      = om;
    vec2 corner = vec2(gl_VertexID % 3 == 1 ? 3.0 : -1.0, gl_VertexID % 3 == 2 ? 3.0 : -1.0);
    gl_Position = vec4(clip.xy + corner * half_ * clip.w, 0.0, clip.w);
}
