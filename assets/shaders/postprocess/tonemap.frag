#version 430 core
#include "../include/display_curves.glsl"
#include "../include/local_exposure.glsl"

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
uniform vec2 uRegionAmounts;  // SE_LOCAL_EXPOSURE: as uLocalContrast, by regions (local_exposure.glsl)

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

// AgX: the stops from -12.47 to +4.03 round 1 laid over 0..1, then its contrast; the display's 2.2 taken
// off again at the end, for the encoding below. (Without the stops a linear colour went through a curve
// made for their logarithm: the shade all black.)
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
    col = clamp((log2(max(col, vec3(1e-10))) + 12.47393) / 16.5, 0.0, 1.0);
    col = AgXDefaultContrastApprox(col);
    col = agxOutsetMat * col;
    return pow(clamp(col, 0.0, 1.0), vec3(2.2));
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

// Film: the Academy's rendering (ACES 1.0) with a stock of its own, as Unreal's default. Its colours
// are mixed in ACEScg, so that a strong light goes to white by way of a paler colour of its own rather
// than to yellow, cyan or magenta. Its steps: strong bright colours made a little wider than sRGB
// holds; blue kept from turning violet; the glow of saturated shade; reds drawn in; the curve on the
// logarithm of each channel, 0.18 to 0.18; back to the screen's colours, blue put back.
// The matrices are the published ones multiplied out (sRGB D65 to ACES by Bradford), columns first.
const mat3 kToAcescg  = mat3(0.6131915, 0.0702069, 0.0206189, 0.3395121, 0.9163358, 0.1095673, 0.0473663, 0.0134500, 0.8696067);
const mat3 kWider     = mat3(1.3701991, -0.0834471, -0.0257998, -0.3292051, 1.0971185, -0.0986568, -0.0636683, -0.0108619, 1.2039829);
const mat3 kBlueIn    = mat3(0.9631836, 0.0, 0.0, 0.0, 0.8984765, 0.0, 0.0368164, 0.1015235, 1.0);
const mat3 kToAces    = mat3(0.6954522, 0.0447946, -0.0055259, 0.1406787, 0.8596711, 0.0040252, 0.1638691, 0.0955343, 1.0015007);
const mat3 kFromAces  = mat3(1.4514393, -0.0765538, 0.0083161, -0.2365107, 1.1762297, -0.0060324, -0.2149286, -0.0996759, 0.9977163);
const mat3 kFilmOut   = mat3(1.7716613, -0.1353734, -0.0249505, -0.6976575, 1.2802354, -0.1447631, -0.0741376, -0.1448503, 1.1699533);
const vec3 kAcescgLum = vec3(0.2722287, 0.6740818, 0.0536895);

// The stock: the curve's slope in its straight part, how much of the height its toe and its shoulder
// take, and how far over 1 the shoulder heads (what is brightest reaches white).
const float kFilmSlope = 0.88, kFilmToe = 0.55, kFilmShoulder = 0.26, kFilmWhite = 0.04;

vec3 FilmCurve(vec3 x) {
    const float grey = -0.7447275;  // log10(0.18)
    const float toe  = 1.0 - kFilmToe, shoulder = 1.0 + kFilmWhite - kFilmShoulder;
    // Where the toe ends, for 0.18 to come out as it went in, and where the shoulder begins.
    const float bend     = 0.18 / toe - 1.0;
    const float toeEnds  = grey - 0.5 * log((1.0 + bend) / (1.0 - bend)) * toe / kFilmSlope;
    const float lineUp   = toe / kFilmSlope - toeEnds;
    const float shoulderBegins = kFilmShoulder / kFilmSlope - lineUp;

    vec3 stops = log2(max(x, vec3(1e-10))) * 0.30103;
    vec3 line  = kFilmSlope * (stops + lineUp);
    vec3 low   = 2.0 * toe / (1.0 + exp(-2.0 * kFilmSlope / toe * (stops - toeEnds)));
    vec3 high  = 1.0 + kFilmWhite - 2.0 * shoulder / (1.0 + exp(2.0 * kFilmSlope / shoulder * (stops - shoulderBegins)));
    low  = mix(line, low, lessThan(stops, vec3(toeEnds)));
    high = mix(line, high, greaterThan(stops, vec3(shoulderBegins)));
    // (The two overlap with this stock: from one to the other between them.)
    float from = min(toeEnds, shoulderBegins), to = max(toeEnds, shoulderBegins);
    return mix(low, high, smoothstep(vec3(from), vec3(to), stops));
}

vec3 Film(vec3 color) {
    vec3 c = kToAcescg * color;

    float lum    = max(dot(c, kAcescgLum), 1e-10);
    vec3  chroma = c / lum - 1.0;
    c = mix(c, kWider * c, (1.0 - exp2(-4.0 * dot(chroma, chroma))) * (1.0 - exp2(-4.0 * lum * lum)));
    c = kToAces * (kBlueIn * c);

    float most = max(c.r, max(c.g, c.b)), least = min(c.r, min(c.g, c.b));
    float saturation = (max(most, 1e-10) - max(least, 1e-10)) / max(most, 1e-2);
    float spread = sqrt(max(c.b * (c.b - c.g) + c.g * (c.g - c.r) + c.r * (c.r - c.b), 0.0));
    float bright = (c.r + c.g + c.b + 1.75 * spread) / 3.0;
    float s = (saturation - 0.4) / 0.2, t = max(1.0 - abs(0.5 * s), 0.0);
    float glow = 0.05 * 0.5 * (1.0 + sign(s) * (1.0 - t * t));
    c *= 1.0 + glow * clamp(0.08 / max(bright, 1e-6) - 0.5, 0.0, 1.0);

    float hue = spread > 0.0 ? degrees(atan(1.7320508 * (c.g - c.b), 2.0 * c.r - c.g - c.b)) : 0.0;
    float red = smoothstep(0.0, 1.0, 1.0 - abs(2.0 * hue / 135.0));
    c.r += red * red * saturation * (0.03 - c.r) * 0.18;

    c = max(kFromAces * c, 0.0);
    c = FilmCurve(mix(vec3(dot(c, kAcescgLum)), c, 0.96));
    c = max(mix(vec3(dot(c, kAcescgLum)), c, 0.93), 0.0);
    return clamp(kFilmOut * c, 0.0, 1.0);
}

void main() {
    vec3 hdr = texture(uHDRTexture, vTexCoord).rgb;
    if (any(isnan(hdr)) || any(isinf(hdr))) hdr = vec3(0.0);
    float exposure = uExposure;
    float seen     = 1.0;
    if (uAutoExposure > 0.5) {
        // In a dark interior the metering pass can measure down to 1e-4.
        // Retain the legacy floor for scenes using the usual exposure range.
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
    hdr *= RegionExposure(hdr, exposure, uRegionAmounts, vTexCoord);
    
    vec3 ldr;
    switch (uTonemapOperator) {
        case 0: ldr = ACESFilm(hdr); break;
        case 1: ldr = Reinhard(hdr); break;
        case 2: ldr = Uncharted2(hdr); break;
        case 3: ldr = Neutral(hdr); break;
        case 4: ldr = AgX(hdr); break;
        case 5: ldr = Uchimura(hdr); break;
        case 6: ldr = PbrNeutral(hdr); break;
        case 7: ldr = Film(hdr); break;
        case 8: ldr = AcesPublic(hdr); break;
        case 9: ldr = ToeShoulderDisplay(hdr); break;
        case 10: ldr = Gt7Display(hdr); break;
        case 11: ldr = RetinaDisplay(hdr); break;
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
