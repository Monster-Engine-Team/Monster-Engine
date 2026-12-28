#version 430 core

// What the air between the eye and the scene scatters towards the eye (rgb), and how much of the scene comes through
// it (a), at half resolution, for volumetric_resolve.frag and volumetric_composite.frag.
//
// The air's optical depth from the eye to any place on the ray has a closed form (a haze the same everywhere, a fog that
// thins with height), and so has the share of the light each step scatters: what comes through before it less what comes
// through after it (Hillaire 2015). However few the steps, an even light gives L (1 - e^-depth).
// The light from all round is gi::AirLight's volume, what a cell sends to the eye already in it.

in vec2 vTexCoord;
out vec4 FragColor;

#include "../include/air_light.glsl"
#include "../include/air_volume_grid.glsl"

uniform int       uSkyNear;     // 1: over the sky only the stepped air (the sky drawn holds what lies beyond)
uniform sampler3D uAirToEye;    // rgb: what the air there sends to the eye of the light from all round; a: 1 known
uniform int       uAirLightOn;  // 0: uAmbient everywhere
uniform vec3      uAirAxis;     // the way the eye looks
uniform int       uLampSteps;   // along a lamp's part of the ray; half as many without a shadow map

const float kLevel   = 1e-3;  // under this change of the fog's exponent along the ray, the ray is as good as level
const float kNearest = 0.1;   // m: a lamp is no nearer to the ray than its own size
const float kMost    = 16.0;  // as the composite expects it

// The integral of exp(-falloff * max(y, 0)) over y, from 0.
float fogRise(float y) { return y < 0.0 ? y : (1.0 - exp(-y * uFogFalloff)) / uFogFalloff; }

// The air's optical depth from the eye to t metres along dir.
float depthTo(vec3 dir, float t) {
    float haze = uDensity * t;
    if (uFogDensity <= 0.0) return haze;
    float y = uCameraPos.y - uFogBase, climb = dir.y * t;
    if (abs(climb) * uFogFalloff < kLevel) return haze + uFogDensity * t * exp(-max(y + 0.5 * climb, 0.0) * uFogFalloff);
    return haze + uFogDensity * (fogRise(y + climb) - fogRise(y)) / dir.y;
}
float through(vec3 dir, float t) { return exp(-depthTo(dir, t)); }

vec3 fromAllRound(vec3 dir, float t) {
    if (uAirLightOn == 0) return uAmbient;
    float depth = t * dot(dir, uAirAxis);
    vec4  light = texture(uAirToEye, vec3(vTexCoord, airSliceOf(depth)));
    return mix(uAmbient, light.rgb, light.a * (1.0 - smoothstep(0.85, 1.0, depth / uAirSlices.z)));
}

// The sun and the light from all round over the first `near` metres, in steps; past them to `whole` neither shadow nor volume.
vec3 sunAndAround(vec3 dir, float near, float whole, float jitter) {
    vec3  sun    = uSunColor * uSunIntensity * phase(dot(dir, uToSun), uAnisotropy), sum = vec3(0.0);
    float before = 1.0;
    int   steps  = max(uSteps, 1);
    for (int i = 0; i < steps; ++i) {
        float after = through(dir, near * float(i + 1) / float(steps));
        float t     = near * (float(i) + jitter) / float(steps);
        vec3  p     = uCameraPos + dir * t, light = fromAllRound(dir, t);
        if (uSunIntensity > 0.0) light += sun * sunVisible(p) * cloudShadeAir(p);
        sum   += light * (before - after);
        before = after;
    }
    return whole > near ? sum + (uAmbient + sun) * (before - through(dir, whole)) : sum;
}

// Cuts from..to (m along the ray) to what of it is in the lamp's cone; false: nothing. The cone's surface is where
// (axis.p)^2 = cos^2 |p|^2, a quadratic in t; of its two halves the one along the axis.
bool toCone(int i, vec3 toEye, vec3 dir, inout float from, inout float to) {
    float w = uLightDirCone[i].w, cosOuter = w - 2.0;
    if (w < 0.5 || cosOuter <= 0.0) return true;
    float eyeOn = dot(uLightDirCone[i].xyz, toEye), dirOn = dot(uLightDirCone[i].xyz, dir), c2 = cosOuter * cosOuter;
    float a     = dirOn * dirOn - c2, b = eyeOn * dirOn - c2 * dot(toEye, dir), c = eyeOn * eyeOn - c2 * dot(toEye, toEye);
    float root  = b * b - a * c;
    if (abs(a) < 1e-5) return true;  // (along the cone's own side: left whole, cone() darkens what is out)
    if (root < 0.0) return a > 0.0;
    root = sqrt(root);
    float first = min((-b - root) / a, (-b + root) / a), last = max((-b - root) / a, (-b + root) / a);
    if (a < 0.0) {
        if (eyeOn + dirOn * 0.5 * (first + last) < 0.0) return false;
        from = max(from, first), to = min(to, last);
    } else if (dirOn > 0.0) from = max(from, last);
    else to = min(to, first);
    return to > from;
}

// One lamp over the part of the ray in its range and cone, cut evenly: 1 / distance^2 over each piece in
// closed form, times the air, its cone, its reach and its shadow at one place in the piece.
vec3 lampLight(int i, vec3 dir, float end, float jitter) {
    float strength = uLightColor[i].w, range = max(uLightPosRange[i].w, 0.01);
    vec3  toEye  = uCameraPos - uLightPosRange[i].xyz;
    float along  = dot(toEye, dir), apart2 = dot(toEye, toEye) - along * along;
    if (strength <= 0.0 || apart2 >= range * range) return vec3(0.0);
    float inside = sqrt(range * range - apart2);
    float from   = max(-along - inside, 0.0), to = min(-along + inside, end);
    if (to <= from || !toCone(i, toEye, dir, from, to)) return vec3(0.0);
    bool  shadowed = uLightExtra[i].x > 0.5 && uSpotShadowCount > 0;
    int   pieces   = max(shadowed ? uLampSteps : uLampSteps / 2, 1);
    float apart    = sqrt(max(apart2, kNearest * kNearest)), sum = 0.0;
    float before   = atan((from + along) / apart);
    for (int k = 0; k < pieces; ++k) {
        float after = atan((mix(from, to, float(k + 1) / float(pieces)) + along) / apart);
        float t     = mix(from, to, (float(k) + jitter) / float(pieces));
        vec3  p     = uCameraPos + dir * t, away = p - uLightPosRange[i].xyz;
        float d2    = max(dot(away, away), kNearest * kNearest), reach = d2 / (range * range);
        float window = clamp(1.0 - reach * reach, 0.0, 1.0);
        float lit    = cone(i, away * inversesqrt(d2)) * window * window;
        if (shadowed && lit > 0.0) lit *= lampVisible(i, p);
        sum   += (after - before) * lit * airAt(p.y) * through(dir, t);
        before = after;
    }
    return uLightColor[i].rgb * (strength * sum / (apart * 4.0 * PI));
}

void main() {
    float depth = texture(uDepthTexture, vTexCoord).r;
    bool  sky   = depth >= 1.0;
    vec4  at    = uInvViewProj * vec4(vec3(vTexCoord, depth) * 2.0 - 1.0, 1.0);
    vec3  way   = at.xyz / at.w - uCameraPos;
    float len   = length(way);
    vec3  dir   = way / max(len, 1e-6);
    float end   = sky ? uFarDistance : min(len, uFarDistance);
    float near  = min(end, uMaxDistance), whole = sky && uSkyNear == 1 ? near : end;
    // Another place in each step from pixel to pixel and from frame to frame: the resolve takes their mean.
    float jitter = fract(noise(gl_FragCoord.xy) + 0.61803399 * floor(uTime * 60.0 + 0.5));

    vec3 light = sunAndAround(dir, near, whole, jitter);
    for (int i = 0; i < uLightCount && i < MAX_LIGHTS; ++i) light += lampLight(i, dir, end, jitter);
    if (any(isnan(light)) || any(isinf(light))) light = vec3(0.0);
    FragColor = vec4(min(light, vec3(kMost)), through(dir, whole));
}
