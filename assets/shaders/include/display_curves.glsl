// Curves from exposed linear Rec.709 to the screen's linear 0..1. All bring grey 0.18 to 0.18.
// Written against published papers and MIT code only: each block names its source.

const float kMiddleGrey = 0.18;

// --- The Academy's film look (ACES 1.x, RRT and Rec.709 ODT for 100 nits), in Stephen Hill's fit as published in
// Matt Pettineo and David Neubelt's Baking Lab (2016, MIT). The exposure factor brings grey back to 0.18.

const mat3 kAcesIn = mat3(0.59719, 0.07600, 0.02840, 0.35458, 0.90834, 0.13383, 0.04823, 0.01566, 0.83777);
const mat3 kAcesOut = mat3(1.60475, -0.10208, -0.00327, -0.53108, 1.10813, -0.07276, -0.07367, -0.00605, 1.07602);
const float kAcesGreyExposure = 1.4619;  // AcesFit(0.18 x this) = 0.18

vec3 AcesPublic(vec3 rgb) {
    vec3 v = kAcesIn * (rgb * kAcesGreyExposure);
    v = (v * (v + 0.0245786) - 0.000090537) / (v * (0.983729 * v + 0.4329510) + 0.238081);
    return clamp(kAcesOut * v, 0.0, 1.0);
}

// --- Toe, straight line and shoulder with controls: John Hable, "Filmic tonemapping with piecewise power curves"
// (2017, CC0). The controls are solved into these numbers on the CPU (ToeShoulderCurve.h).

uniform vec4 uCurveToe;       // ln of the scale, power, where it ends, what it is there
uniform vec4 uCurveShoulder;  // ln of the scale, power, where it starts, where it would end
uniform vec4 uCurveEnds;      // the shoulder's far height, the straight line's slope, exposure, white

vec3 ToeShoulderDisplay(vec3 rgb) {
    vec3 x        = min(max(rgb, 0.0) * uCurveEnds.z, uCurveEnds.w);
    vec3 toe      = exp(uCurveToe.x + uCurveToe.y * log(max(x, 1e-10)));
    vec3 straight = uCurveToe.w + uCurveEnds.y * (x - uCurveToe.z);
    vec3 shoulder = uCurveEnds.x - exp(uCurveShoulder.x + uCurveShoulder.y * log(uCurveShoulder.w - x));
    vec3 y = mix(mix(straight, toe, lessThan(x, vec3(uCurveToe.z))), shoulder, greaterThan(x, vec3(uCurveShoulder.z)));
    return clamp(y, 0.0, 1.0);
}

// --- Gran Turismo 7's operator, SDR form. Ported from gt7_tone_mapping.cpp 1.0, Copyright (c) 2025 Polyphony Digital Inc.,
// MIT licence (text in assets/shaders/include/LICENSE-gt7.txt). SIGGRAPH 2025, "Driving Toward Reality".

const float kGt7Peak = 2.5;  // the SDR white, 250 nits, in frame units of 100 nits
const mat3 kRec709To2020 = mat3(0.627404, 0.069097, 0.016391, 0.329283, 0.919540, 0.088013, 0.043313, 0.011362, 0.895595);
const mat3 kRec2020To709 = mat3(1.660491, -0.124550, -0.018151, -0.587641, 1.132900, -0.100579, -0.072850, -0.008349, 1.118730);
const mat3 kRec2020ToLms = mat3(1688.0, 683.0, 99.0, 2146.0, 2951.0, 309.0, 262.0, 462.0, 3688.0) / 4096.0;
const mat3 kLmsToRec2020 = mat3(3.43661, -0.79133, -0.0259499, -2.50645, 1.9836, -0.0989137, 0.0698454, -0.192271, 1.12486);
const mat3 kLmsToIctcp   = mat3(2048.0, 6610.0, 17933.0, 2048.0, -13613.0, -17390.0, 0.0, 7003.0, -543.0) / 4096.0;
const mat3 kIctcpToLms   = mat3(1.0, 1.0, 1.0, 0.00860904, -0.00860904, 0.560031, 0.11103, -0.11103, -0.320627);

// SMPTE ST 2084, light in units of 100 nits.
vec3 PqEncode(vec3 light) {
    vec3 y = pow(max(light, 0.0) * 0.01, vec3(0.1593017578125));
    return pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), vec3(78.84375));
}
vec3 PqDecode(vec3 code) {
    vec3 n = pow(clamp(code, 0.0, 1.0), vec3(1.0 / 78.84375));
    return 100.0 * pow(max(n - 0.8359375, 0.0) / (18.8515625 - 18.6875 * n), vec3(1.0 / 0.1593017578125));
}

vec3 Gt7Curve(vec3 x) {
    const float alpha = 0.25, middle = 0.538, straight = 0.444, toe = 1.280;
    const float k = (straight - 1.0) / (alpha - 1.0);
    vec3 shoulder = kGt7Peak * (straight + k) - kGt7Peak * k * exp((straight - x / kGt7Peak) / k);
    vec3 low      = mix(middle * pow(x / middle, vec3(toe)), x, smoothstep(0.0, middle, x));
    return mix(low, shoulder, greaterThanEqual(x, vec3(straight * kGt7Peak)));
}

vec3 Gt7Display(vec3 rgb) {
    const float blend = 0.6, fadeStart = 0.98, fadeEnd = 1.16;
    const float peakCode = 0.602559;  // PqEncode(2.5), intensity of the display's white
    vec3 light  = max(kRec709To2020 * rgb, 0.0) * kGt7Peak;
    vec3 ictcp  = kLmsToIctcp * PqEncode(kRec2020ToLms * light);
    vec3 bent   = Gt7Curve(light);
    float bentI = (kLmsToIctcp * PqEncode(kRec2020ToLms * bent)).x;
    float keep  = 1.0 - smoothstep(fadeStart, fadeEnd, ictcp.x / peakCode);
    vec3 kept   = max(kLmsToRec2020 * PqDecode(kIctcpToLms * vec3(bentI, ictcp.yz * keep)), 0.0);
    return clamp(kRec2020To709 * min(mix(bent, kept, blend), kGt7Peak) / kGt7Peak, 0.0, 1.0);
}

// --- Retina: own design. Brightness answers as a photoreceptor does (Naka and Rushton 1966), hue is held on a line of
// OKLab (Ottosson 2020, public domain matrices), and a strong light turns white because the screen has no colour left there.

const mat3 kRec709ToCone = mat3(0.4122214708, 0.2119034982, 0.0883024619, 0.5363325363, 0.6806995451, 0.2817188376,
                                0.0514459929, 0.1073969566, 0.6299787005);
const mat3 kConeToRec709 = mat3(4.0767416621, -1.2684380046, -0.0041960863, -3.3077115913, 2.6097574011, -0.7034186147,
                                0.2309699292, -0.3413193965, 1.7076147010);
const vec3 kConeToLightness = vec3(0.2104542553, 0.7936177850, -0.0040720468);
// End to end contrast at middle grey for a screen in a dim room (ITU-R BT.2390, system gamma 1.2).
const float kRetinaContrast = 1.2;
const float kRetinaKnee     = 3.0;  // p of the p-norm that yields to the screen's edge; over 3 a channel falls as light grows (0.5 % at 4)

const float kRetinaMost = 8.0;  // (a share of 0.9994: as good as no edge)
// How much of the colour (1: all) the screen can show at this brightness, up to kRetinaMost times what is asked.
float RetinaRoom(vec3 tint, float white) {
    vec3 c1 = 3.0 * (kConeToRec709 * tint), c2 = 3.0 * (kConeToRec709 * (tint * tint)), c3 = kConeToRec709 * (tint * tint * tint);
    float low = 0.0, high = kRetinaMost, atLow = 1.0 - white, atHigh = 1.0;
    for (int i = 0; i < 7; ++i) {
        float s    = 0.5 * (low + high);
        vec3  over = 1.0 + s * (c1 + s * (c2 + s * c3)) - white;
        float most = max(over.r, max(over.g, over.b));
        if (most > 0.0) { high = s; atHigh = most; }
        else            { low = s;  atLow = most; }
    }
    // (On the line between the two ends: no step from one interval to the next.)
    return high == kRetinaMost ? kRetinaMost : mix(low, high, clamp(-atLow / max(atHigh - atLow, 1e-6), 0.0, 1.0));
}

vec3 RetinaDisplay(vec3 rgb) {
    const float power = kRetinaContrast / (1.0 - kMiddleGrey);  // the response's own slope at grey is power x (1 - grey)
    vec3  cone      = pow(max(kRec709ToCone * max(rgb, 0.0), 1e-9), vec3(1.0 / 3.0));
    float lightness = dot(kConeToLightness, cone);
    vec3  tint      = cone / lightness - 1.0;
    float drive     = pow(lightness * lightness * lightness / kMiddleGrey, power) * kMiddleGrey / (1.0 - kMiddleGrey);
    float response  = drive / (1.0 + drive);
    float room      = RetinaRoom(tint, 1.0 / max(response, 1e-6));
    float share     = room * pow(1.0 + pow(room, kRetinaKnee), -1.0 / kRetinaKnee);
    vec3  shown     = 1.0 + share * tint;
    return clamp(response * (kConeToRec709 * (shown * shown * shown)), 0.0, 1.0);
}
