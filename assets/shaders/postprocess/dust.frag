#version 430 core

// =============================================================================
// Dust in the air, at full resolution, added over the picture: specks that
// catch the light where it falls on them (a sunbeam through a window, a lamp's
// cone) and are not seen in the shade. They hang in the world, not on the
// screen: a grid of cells round the eye, each holding one speck or none (the
// more dust, the more of them), each speck drifting a little about its place.
// The view ray is walked through the cells for a few metres; a speck it passes
// within a pixel of shows as a point of the light at that speck: the sun's
// where the shadow cascades let it through, each lamp's where its shadow map
// (or, without one, the shapes that stand still: traced_shadow.glsl) does.
// =============================================================================

in vec2 vTexCoord;
out vec4 FragColor;

#include "../include/air_light.glsl"
#include "../include/traced_shadow.glsl"

uniform float uDust;    // how much dust (a lived-in room 1)
uniform vec2  uScreen;  // the picture's size in pixels

const float kCell  = 0.12;  // m: one speck at most in each cell
const float kReach = 3.5;   // m: the specks further than this are too small to see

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
    if (uDust <= 0.0) discard;
    float depth = texture(uDepthTexture, vTexCoord).r;
    vec4  wp    = uInvViewProj * vec4(vTexCoord * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec3  ray   = wp.xyz / wp.w - uCameraPos;
    float len   = length(ray);
    vec3  dir   = ray / max(len, 1e-4);
    float reach = min(len - 0.02, kReach);
    if (reach <= 0.3) discard;
    // How wide a pixel is a metre away: from the ray through the next pixel across.
    vec4  wq    = uInvViewProj * vec4((vTexCoord + vec2(1.0 / uScreen.x, 0.0)) * 2.0 - 1.0, 1.0, 1.0);
    vec3  dq    = normalize(wq.xyz / wq.w - uCameraPos);
    float pixel = length(dq - dir);

    // The cells along the ray (3D DDA), from the eye to `reach`.
    vec3  g     = uCameraPos / kCell;
    ivec3 cell  = ivec3(floor(g));
    ivec3 step1 = ivec3(sign(dir));
    vec3  delta = abs(1.0 / max(abs(dir), vec3(1e-6))) * kCell;
    vec3  next  = (vec3(cell) + max(vec3(step1), vec3(0.0)) - g) * kCell / dir;
    next        = mix(next, vec3(1e9), lessThan(abs(dir), vec3(1e-6)));
    float share = clamp(0.22 * uDust, 0.0, 0.9);  // of the cells, those that hold a speck
    vec3  sum   = vec3(0.0);
    float t     = 0.0;
    for (int i = 0; i < 96 && t < reach; ++i) {
        vec4 h = hash4(cell);
        if (h.w < share) {
            // The speck: somewhere in the middle of its cell, wandering a few millimetres.
            vec3 wander = 0.012 * vec3(sin(uTime * (0.21 + 0.17 * h.x) + 6.28 * h.y), sin(uTime * (0.13 + 0.11 * h.y) + 6.28 * h.z),
                                       sin(uTime * (0.17 + 0.15 * h.z) + 6.28 * h.x));
            vec3  m  = (vec3(cell) + 0.2 + 0.6 * h.xyz) * kCell + wander;
            vec3  om = m - uCameraPos;
            float tm = dot(om, dir);
            if (tm > 0.3 && tm < reach) {
                float off = length(om - dir * tm) / max(pixel * tm, 1e-5);  // in pixels from the speck
                float seen = exp(-off * off * 2.5);
                if (seen > 0.02) {
                    // Brighter or dimmer speck by speck, and fading in from the far end.
                    float size = 0.35 + 0.9 * fract(h.x * 13.7 + h.z * 7.1);
                    sum += lightAt(m, dir) * (0.08 * size * seen * (1.0 - smoothstep(0.7 * kReach, kReach, tm)));
                }
            }
        }
        // To the next cell.
        if (next.x < next.y && next.x < next.z) {
            t = next.x, next.x += delta.x, cell.x += step1.x;
        } else if (next.y < next.z) {
            t = next.y, next.y += delta.y, cell.y += step1.y;
        } else {
            t = next.z, next.z += delta.z, cell.z += step1.z;
        }
    }
    if (any(isnan(sum)) || any(isinf(sum))) sum = vec3(0.0);
    FragColor = vec4(min(sum, vec3(8.0)), 0.0);
}
