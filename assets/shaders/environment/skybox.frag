#version 430 core

out vec4 FragColor;

in vec3 v_TexCoords;

uniform samplerCube uSkybox;
uniform float uExposure;
// Each is 0 unless the renderer sets it, and 0 means the panorama as it was taken.
uniform float uSkyDim;      // 1 - IBLData::SkyIntensity: 1 is a black sky
uniform float uSkyOpen;     // IBLData::SkyOpen: 1 draws a plain sky down to a level horizon in place of the panorama; 2 the panorama with the sun over it
uniform vec3  uSkyZenith;   // the plain sky straight up, at the horizon, and below it (linear, HDR)
uniform vec3  uSkyHorizon;
uniform vec3  uSkyBelow;
// 1: written as light (linear, HDR) for the post-process chain to expose and tone map with the
// rest of the picture. 0 (not set): exposed, tone mapped and gamma corrected here, as before.
uniform float uSkyLinear;
// The plain sky's sun: the way to it and its light (zero: none drawn).
uniform vec3  uSunToward;
uniform vec3  uSunLight;
// Stars over a sky the game made: a bright star's peak light (0: none).
uniform float uStars;

// The air worked out on the GPU (AtmospherePass): when on, the sky is its sky table, the sun's
// disc its light over its half-degree as the air lets it through, and the rest above is unused.
#define ATM_TABLES
#include "../include/atmosphere.glsl"
uniform int       uAtmOn;
uniform sampler2D uAtmSkyView;
uniform float     uAtmCameraR;
uniform vec3      uAtmToSun;
uniform vec3      uAtmSunLight;   // the sun's own light above the air (BindSky: not the scattered light's scale)
uniform float     uAtmSunRadius;  // rad

float starHash(vec3 p) {
    return fract(sin(dot(p, vec3(12.9898, 78.233, 37.719))) * 43758.5453);
}

// Stars fixed to the sky's directions: the sphere cut as a cube's six faces, each in a grid of
// cells; one cell in twenty-five holds a star, at a point away from the cell's edges (none cut
// in half where cells meet), most of them faint, a few bright, a little warm or cool. Each is
// about a pixel and a half wide at a 60 degree view on a 1080-line screen.
vec3 starField(vec3 d) {
    vec3  a = abs(d);
    vec2  uv;
    float face;
    if (a.x >= a.y && a.x >= a.z) {
        uv   = d.yz / a.x;
        face = d.x > 0.0 ? 0.0 : 1.0;
    } else if (a.y >= a.z) {
        uv   = d.xz / a.y;
        face = d.y > 0.0 ? 2.0 : 3.0;
    } else {
        uv   = d.xy / a.z;
        face = d.z > 0.0 ? 4.0 : 5.0;
    }
    vec2  g    = (uv * 0.5 + 0.5) * 180.0;
    vec2  cell = floor(g);
    vec3  key  = vec3(cell, face);
    if (starHash(key) < 0.96) return vec3(0.0);
    vec2  at   = cell + 0.25 + 0.5 * vec2(starHash(key + 3.1), starHash(key + 7.7));
    vec2  off  = g - at;
    float glow = exp(-dot(off, off) / (0.16 * 0.16));
    float mag  = pow(starHash(key + 11.3), 6.0);
    vec3  tint = mix(vec3(1.0, 0.84, 0.66), vec3(0.74, 0.84, 1.0), starHash(key + 19.9));
    return tint * glow * (0.08 + mag);
}

vec3 atmSky(vec3 d) {
    float r  = uAtmCameraR;
    vec3  ro = vec3(0.0, r, 0.0);
    vec2  dh = d.xz, sh = uAtmToSun.xz;
    float lightViewCos = dot(dh, dh) > 1e-10 && dot(sh, sh) > 1e-10 ? dot(normalize(dh), normalize(sh)) : 1.0;
    bool  ground       = atmHit(ro, d, uAtmBottom) >= 0.0;
    vec3  L            = textureLod(uAtmSkyView, atmSkyViewUv(r, d.y, lightViewCos, ground), 0.0).rgb;
    // The sun's disc: its light spread over its half-degree, darker towards its rim (more so in
    // blue: the limb is seen through more of the sun's own gas), dimmed and reddened by the air.
    float ang = acos(clamp(dot(d, uAtmToSun), -1.0, 1.0));
    if (!ground && ang < uAtmSunRadius * 2.0) {
        float x    = clamp(ang / uAtmSunRadius, 0.0, 1.0);
        float mu   = sqrt(max(1.0 - x * x, 0.0));
        vec3  u    = vec3(0.40, 0.52, 0.66);
        vec3  limb = (1.0 - u * (1.0 - mu)) / (1.0 - u / 3.0);
        float aa   = max(fwidth(ang), 1e-5);
        float edge = 1.0 - smoothstep(uAtmSunRadius - aa, uAtmSunRadius + aa, ang);
        vec3  disc = uAtmSunLight / (ATM_PI * uAtmSunRadius * uAtmSunRadius) * atmSunAt(ro, uAtmToSun) * limb * edge;
        // (Far past what the buffer may hold: brought down whole, so a red sun stays red.)
        float m = max(disc.r, max(disc.g, disc.b));
        if (m > 12.0) disc *= 12.0 / m;
        L += disc;
    }
    // Stars, through the air over them.
    if (uStars > 0.0 && d.y > 0.0) L += starField(d) * uStars * atmTransmittance(r, d.y);
    return L;
}

// ACES tone mapping
vec3 ACESFilm(vec3 x) {
    float a = 2.51;
    float b = 0.03;
    float c = 2.43;
    float d = 0.59;
    float e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

// Interleaved Gradient Noise for dithering - Jimenez 2014
float interleavedGradientNoise(vec2 screenPos) {
    vec3 magic = vec3(0.06711056, 0.00583715, 52.9829189);
    return fract(magic.z * fract(dot(screenPos, magic.xy)));
}

// Triangular dither for better color distribution
float triangularDither(float noise) {
    float n = noise * 2.0 - 1.0;
    return sign(n) * (1.0 - sqrt(1.0 - abs(n))) * 0.5;
}

void main() {
    vec3 color = texture(uSkybox, v_TexCoords).rgb;

    if (uAtmOn == 1) {
        color = atmSky(normalize(v_TexCoords));
    } else if (uSkyOpen > 0.0) {
        // A plain sky: no hills or trees of the panorama's on the horizon (a view over the sea).
        vec3 d   = normalize(v_TexCoords);
        vec3 sky = d.y >= 0.0 ? mix(uSkyHorizon, uSkyZenith, pow(clamp(d.y, 0.0, 1.0), 0.45))
                              : mix(uSkyHorizon, uSkyBelow, clamp(-d.y * 8.0, 0.0, 1.0));
        // 2: the panorama is the sky itself, worked out from the air (the game made it): as it is.
        if (uSkyOpen > 1.5) sky = color;
        // The sun where the light comes from: a disc, the glare round it, a wide warm bloom of sky.
        if (dot(uSunLight, uSunLight) > 0.0 && d.y > -0.05) {
            float c = max(dot(d, normalize(uSunToward)), 0.0);
            sky += uSunLight * (smoothstep(0.99990, 0.99996, c) * 6.0 + pow(c, 900.0) * 0.9 + pow(c, 40.0) * 0.06);
        }
        color    = mix(color, sky, clamp(uSkyOpen, 0.0, 1.0));
        // (Fewer near the horizon, where the air between is thickest.)
        if (uStars > 0.0 && d.y > 0.0) color += starField(d) * (uStars * smoothstep(0.0, 0.25, d.y));
    }

    if (uSkyLinear > 0.5) {
        // The panorama's sun is brighter than the buffer can hold (it would be written as
        // infinity, and drawn black): as bright as anything else may be, no more.
        if (any(isnan(color)) || any(isinf(color))) color = vec3(12.0);
        FragColor = vec4(clamp(color * (1.0 - clamp(uSkyDim, 0.0, 1.0)), vec3(0.0), vec3(12.0)), 1.0);
        return;
    }

    // Apply exposure
    color *= uExposure * (1.0 - clamp(uSkyDim, 0.0, 1.0));

    // Tone mapping
    color = ACESFilm(color);
    
    // Gamma correction
    color = pow(color, vec3(1.0 / 2.2));
    
    // Dithering to reduce sky banding
    float noise = interleavedGradientNoise(gl_FragCoord.xy);
    float dither = triangularDither(noise);
    color += vec3(dither / 255.0);
    
    FragColor = vec4(color, 1.0);
}
