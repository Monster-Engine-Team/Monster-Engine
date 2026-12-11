#version 430 core

out vec4 FragColor;
in vec2 vTexCoord;

uniform sampler2D uHDRTexture;
uniform float uExposure;
uniform float uGamma;
uniform int uOutputCurve;
uniform int uTonemapOperator;
// Exposure that follows the picture, as an eye or a camera does: the scene's mean luminance,
// eased over time (a 1 x 1 texture the pass keeps), is brought to uKey. Off (0): uExposure alone.
uniform sampler2D uAdaptedLuminance;
uniform float uAutoExposure;
uniform float uKey;
uniform float uMinExposure;
uniform float uMaxExposure;
// Local exposure, as an eye adapts to the part of the view it looks at (a lit sign at night is read,
// not a white blot): the picture split into a base (the light of its neighbourhood, edges kept)
// and the detail on it; the base's distance from middle grey scaled by uLocalContrast (x over
// middle grey, y under it; 1 1: off), the detail kept. The base is the bilateral grid's mean for
// the pixel's own brightness, blended with the plain blurred luminance (uBlurredShare).
uniform sampler2D uLogLuminance;  // the auto exposure's 64 x 64 log luminance (natural log x weight, weight)
uniform sampler2D uLumGrid;       // (cells x bins) x cells, sum and weight of log2 luminance
uniform int uGridCells;
uniform int uGridBins;
uniform float uGridRange;
uniform vec2 uLocalContrast;
uniform float uBlurredShare;

// ACES Filmic Tone Mapping
vec3 ACESFilm(vec3 x) {
    float a = 2.51;
    float b = 0.03;
    float c = 2.43;
    float d = 0.59;
    float e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

// Reinhard
vec3 Reinhard(vec3 x) {
    return x / (x + vec3(1.0));
}

// Uncharted 2 filmic
vec3 Uncharted2Tonemap(vec3 x) {
    float A = 0.15;
    float B = 0.50;
    float C = 0.10;
    float D = 0.20;
    float E = 0.02;
    float F = 0.30;
    return ((x * (A * x + C * B) + D * E) / (x * (A * x + B) + D * F)) - E / F;
}

vec3 Uncharted2(vec3 color) {
    float W = 11.2;
    float exposureBias = 2.0;
    vec3 curr = Uncharted2Tonemap(exposureBias * color);
    vec3 whiteScale = 1.0 / Uncharted2Tonemap(vec3(W));
    return curr * whiteScale;
}

// Neutral (simple S-curve)
vec3 Neutral(vec3 x) {
    const float a = 0.22;
    const float b = 0.30;
    const float c = 0.10;
    const float d = 0.20;
    const float e = 0.01;
    const float f = 0.30;
    return ((x * (a * x + c * b) + d * e) / (x * (a * x + b) + d * f)) - e / f;
}

// AgX (simplified version)
vec3 AgXDefaultContrastApprox(vec3 x) {
    vec3 x2 = x * x;
    vec3 x4 = x2 * x2;
    return + 15.5     * x4 * x2
           - 40.14    * x4 * x
           + 31.96    * x4
           - 6.868    * x2 * x
           + 0.4298   * x2
           + 0.1191   * x
           - 0.00232;
}

vec3 AgX(vec3 color) {
    const mat3 agxInsetMat = mat3(
        0.842479, 0.0423516, 0.0423516,
        0.0784336, 0.878469, 0.0784336,
        0.0792237, 0.0791789, 0.879142
    );
    
    const mat3 agxOutsetMat = mat3(
        1.19687, -0.0528016, -0.0528016,
        -0.0980208, 1.15190, -0.0980208,
        -0.0990297, -0.0989611, 1.15107
    );
    
    vec3 col = agxInsetMat * color;
    col = clamp(col, 0.0, 1.0);
    col = AgXDefaultContrastApprox(col);
    col = agxOutsetMat * col;
    return clamp(col, 0.0, 1.0);
}

// Uchimura 2017 ("HDR theory and practice", the Gran Turismo Sport curve): a toe (power c below
// m), a straight line through the mid tones (no loss of colour there, unlike a curve that bends
// everywhere), and a shoulder easing to the peak P. Per channel.
vec3 Uchimura(vec3 x) {
    const float P = 1.0, a = 1.0, m = 0.22, l = 0.4, c = 1.33, b = 0.0;
    float l0 = ((P - m) * l) / a;
    float S0 = m + l0;
    float S1 = m + a * l0;
    float C2 = (a * P) / (P - S1);
    float CP = -C2 / P;
    vec3 w0 = vec3(1.0) - smoothstep(0.0, m, x);
    vec3 w2 = step(vec3(m + l0), x);
    vec3 w1 = vec3(1.0) - w0 - w2;
    vec3 T = m * pow(x / m, vec3(c)) + b;
    vec3 S = P - (P - S1) * exp(CP * (x - S0));
    vec3 L = m + a * (x - m);
    return clamp(T * w0 + L * w1 + S * w2, 0.0, 1.0);
}

// Khronos PBR Neutral (2024): the base colour of a lit white surface reaches the screen as it
// is up to 0.76, hue kept; only what is brighter is compressed, towards white.
vec3 PbrNeutral(vec3 color) {
    const float startCompression = 0.8 - 0.04;
    const float desaturation     = 0.15;
    float x      = min(color.r, min(color.g, color.b));
    float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
    color -= offset;
    float peak = max(color.r, max(color.g, color.b));
    if (peak < startCompression) return color;
    const float d = 1.0 - startCompression;
    float newPeak = 1.0 - d * d / (peak + d - startCompression);
    color *= newPeak / peak;
    float g = 1.0 - 1.0 / (desaturation * (peak - newPeak) + 1.0);
    return mix(color, vec3(newPeak), g);
}

void main() {
    vec3 hdr = texture(uHDRTexture, vTexCoord).rgb;
    if (any(isnan(hdr)) || any(isinf(hdr))) hdr = vec3(0.0);
    float exposure = uExposure;
    float seen     = 1.0;
    if (uAutoExposure > 0.5) {
        seen = max(texelFetch(uAdaptedLuminance, ivec2(0), 0).r, 1e-3);
        exposure *= clamp(uKey / seen, uMinExposure, uMaxExposure);
    }
    if (uAutoExposure > 0.5 && any(notEqual(uLocalContrast, vec2(1.0)))) {
        float logLum  = log2(max(dot(hdr, vec3(0.2126, 0.7152, 0.0722)), 1e-6));
        float at      = clamp((logLum - log2(seen)) / uGridRange + 0.5, 0.0, 1.0) * float(uGridBins - 1);
        float bin     = min(floor(at), float(uGridBins - 2));
        vec2  inCell  = clamp(vTexCoord * float(uGridCells), vec2(0.5), vec2(float(uGridCells) - 0.5));
        vec2  atlas   = vec2(float(uGridCells * uGridBins), float(uGridCells));
        vec2  g0      = texture(uLumGrid, (vec2(bin * float(uGridCells), 0.0) + inCell) / atlas).rg;
        vec2  g1      = texture(uLumGrid, (vec2((bin + 1.0) * float(uGridCells), 0.0) + inCell) / atlas).rg;
        vec2  grid    = mix(g0, g1, clamp(at - bin, 0.0, 1.0));
        vec2  wide    = textureLod(uLogLuminance, vTexCoord, 2.0).rg;
        float blurred = wide.r / max(wide.g, 1e-4) * 1.442695;
        float near    = grid.g > 1e-3 ? grid.r / grid.g : blurred;
        float base    = mix(near, blurred, uBlurredShare) + log2(exposure);
        float centred = base - log2(max(uKey, 1e-4));
        exposure *= exp2(centred * ((centred > 0.0 ? uLocalContrast.x : uLocalContrast.y) - 1.0));
    }
    hdr *= exposure;
    
    vec3 ldr;
    switch (uTonemapOperator) {
        case 0: ldr = ACESFilm(hdr); break;
        case 1: ldr = Reinhard(hdr); break;
        case 2: ldr = Uncharted2(hdr); break;
        case 3: ldr = Neutral(hdr); break;
        case 4: ldr = AgX(hdr); break;
        case 5: ldr = Uchimura(hdr); break;
        case 6: ldr = PbrNeutral(hdr); break;
        default: ldr = ACESFilm(hdr); break;
    }
    
    // The screen's own encoding. 1: sRGB's (the swapchain is UNORM with the sRGB colour space,
    // so the display decodes exactly this: linear 0.18 grey reaches the screen as grey, code 118).
    // 0: a plain power with uGamma, the engine's older look (1.161: mid grey near code 58).
    if (uOutputCurve == 1)
        ldr = mix(ldr * 12.92, 1.055 * pow(ldr, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), ldr));
    else
        ldr = pow(ldr, vec3(1.0 / uGamma));
    
    FragColor = vec4(ldr, 1.0);
}
