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
    
    // A plain sky: no hills or trees of the panorama's on the horizon (a view over the sea).
    if (uSkyOpen > 0.0) {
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
