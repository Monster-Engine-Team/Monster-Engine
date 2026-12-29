#version 430 core

// =============================================================================
// Dust in the air, at full resolution, added over the picture: specks that
// catch the light where it falls on them (a sunbeam through a window, a lamp's
// cone) and are not seen in the shade. Which there are, where, and the light on
// each: dust.vert. Here, how much of its speck a pixel shows: a point of light
// about a pixel wide, where nothing in the picture stands before it.
// =============================================================================

flat in vec3 vSpeck;
flat in vec3 vLight;
out vec4 FragColor;

#include "../include/dust.glsl"

uniform sampler2D uDepthTexture;
uniform mat4      uInvViewProj;
uniform vec3      uCameraPos;
uniform vec2      uScreen;

vec3 alongPixel(vec2 uv, float depth) {
    vec4 p = uInvViewProj * vec4(vec3(uv, depth) * 2.0 - 1.0, 1.0);
    return p.xyz / p.w - uCameraPos;
}

void main() {
    vec2  uv   = gl_FragCoord.xy / uScreen;
    vec3  ray  = alongPixel(uv, texture(uDepthTexture, uv).r);
    float len  = length(ray);
    vec3  dir  = ray / max(len, 1e-4);
    float away = dot(vSpeck, dir);
    if (away <= kDustNearest || away >= min(len - 0.02, kDustReach)) discard;
    // How wide a pixel is a metre away: from the ray through the next pixel across.
    float pixel = length(normalize(alongPixel(uv + vec2(1.0 / uScreen.x, 0.0), 1.0)) - dir);
    float off   = length(vSpeck - dir * away) / max(pixel * away, 1e-5);  // in pixels from the speck
    float seen  = exp(-off * off * 2.5);
    vec3  light = vLight * seen;
    if (seen <= 0.02 || any(isnan(light)) || any(isinf(light))) discard;
    FragColor = vec4(min(light, vec3(8.0)), 0.0);
}
