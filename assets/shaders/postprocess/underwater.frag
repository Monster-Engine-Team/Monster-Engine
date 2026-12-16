#version 430 core

// The camera under water. Along each ray, as far as it goes through the water (to what it meets, or
// up to the surface), the light from what is seen is lost colour by colour (red first, blue last)
// and the water's own glow takes its place: what was lit near the surface glows brighter than what
// is deep, looking up is brighter than looking down. What is seen deep down was lit only by the
// sunlight that got that far. Shafts of sunlight come down through it from the waves, moving with
// them, fading with depth and distance.

in vec2 vTexCoord;
out vec4 FragColor;

layout(binding = 0) uniform sampler2D uScene;
layout(binding = 1) uniform sampler2D uDepth;
uniform mat4  uInvViewProj;
uniform vec3  uCameraPos;
uniform float uSurface;     // the surface's height
uniform vec3  uExtinction;  // 1/m along a ray
uniform vec3  uDown;        // 1/m of sunlight going down
uniform vec3  uGlow;        // the water's glow just under the surface
uniform float uShafts;
uniform float uSunShare;  // the light on what is seen: the sun's (1) or lamps' and torches' down there (0)
uniform vec3  uToSun;
uniform vec3  uSunLight;
uniform float uTime;

float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
float noise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + vec2(1.0, 0.0)), u.x), mix(hash(i + vec2(0.0, 1.0)), hash(i + vec2(1.0, 1.0)), u.x), u.y);
}
// Where the waves above gather the sunlight: bright threads in a net, moving with the swell.
float gathered(vec2 p) {
    float a = noise(p * 0.55 + vec2(uTime * 0.21, uTime * 0.13));
    float b = noise(p * 0.55 * 1.7 - vec2(uTime * 0.17, -uTime * 0.19) + 7.3);
    float n = abs(a + b - 1.0);  // ridges where the two cross the middle
    return pow(1.0 - clamp(n, 0.0, 1.0), 6.0);
}

void main() {
    vec3  scene = textureLod(uScene, vTexCoord, 0.0).rgb;
    float z     = textureLod(uDepth, vTexCoord, 0.0).r;
    vec4  w     = uInvViewProj * vec4(vTexCoord * 2.0 - 1.0, z * 2.0 - 1.0, 1.0);
    vec3  p     = w.xyz / w.w;
    vec3  ray   = p - uCameraPos;
    float dist  = z >= 0.99999 ? 1e4 : length(ray);
    vec3  dir   = normalize(ray);
    // The ray's way through the water: to what it meets, or up to the surface.
    float L = dist;
    if (dir.y > 1e-4) L = min(L, (uSurface - uCameraPos.y) / dir.y);
    L = max(L, 0.0);

    // What is seen: lit by the sunlight that got down to it, or by a lamp down there (the light's way
    // to it taken as the eye's: a torch in the hand), then dimmed along the ray. (All of it taken as
    // the sun's, a torch's beam at three metres down was black.)
    float seenDepth = max(uSurface - min(p.y, uSurface), 0.0);
    vec3  through   = exp(-uExtinction * L);
    vec3  lit       = mix(through, exp(-uDown * seenDepth), clamp(uSunShare, 0.0, 1.0));
    vec3  seen      = scene * (z >= 0.99999 ? vec3(1.0) : lit);

    // The glow of the water between: brighter near the surface and looking up toward it.
    float camDepth = max(uSurface - uCameraPos.y, 0.0);
    float up       = clamp(dir.y * 0.5 + 0.5, 0.0, 1.0);
    vec3  glow     = uGlow * exp(-uDown * camDepth) * mix(0.25, 1.35, up * up);

    // The sun's shafts: a few points along the ray, each lit where the waves over it gathered the
    // light (looked up along the way to the sun).
    vec3 shafts = vec3(0.0);
    if (uShafts > 0.0 && uToSun.y > 0.05) {
        const int kSteps = 10;
        float     reach  = min(L, 24.0);
        float     grain  = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
        vec3      sun    = normalize(uToSun);
        for (int i = 0; i < kSteps; ++i) {
            float t     = reach * (float(i) + grain) / float(kSteps);
            vec3  s     = uCameraPos + dir * t;
            float under = max(uSurface - s.y, 0.0);
            vec2  top   = s.xz + sun.xz / sun.y * under;  // where its sunlight came in
            float g     = gathered(top);
            shafts     += g * exp(-uDown * under) * exp(-uExtinction * t) * (reach / float(kSteps));
        }
        // (seen best looking toward the sun: light scattered forward)
        float toward = 0.4 + 0.6 * pow(max(dot(dir, sun), 0.0), 4.0);
        shafts      *= uSunLight * uGlow * (0.9 * uShafts * toward);
    }

    vec3 col = seen * through + glow * (1.0 - through) + shafts;
    if (any(isnan(col))) col = glow;
    FragColor = vec4(col, 1.0);
}
