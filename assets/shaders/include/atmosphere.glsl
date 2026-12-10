// =============================================================================
// A planet's air, worked out from what is in it (Hillaire 2020, "A Scalable and
// Production Ready Sky and Atmosphere Rendering Technique"; the table layouts
// are Bruneton's, 2017): molecules that scatter blue all round (Rayleigh), haze
// that scatters every colour forwards (Mie), ozone that takes out orange and
// green. All of it thins with height over a round planet, so the horizon looks
// through forty times the air the zenith does, and the night side of the
// planet's shadow rises in the east at dusk.
//
// Lengths in kilometres, coefficients per kilometre, positions from the
// planet's middle. Light in the renderer's own units: uAtmSun is the sun's light
// above the air; what reaches the ground is that times the air's transmittance.
// =============================================================================
#ifndef ATMOSPHERE_GLSL
#define ATMOSPHERE_GLSL

uniform float uAtmBottom;          // km: the ground's radius (6360)
uniform float uAtmTop;             // km: where the air ends (6460)
uniform vec3  uAtmRayleigh;        // molecules: scattering per km at the ground
uniform float uAtmRayleighHeight;  // km over which they thin to 1/e
uniform vec3  uAtmMieScatter;      // haze: scattering per km at the ground
uniform vec3  uAtmMieExtinct;      // ... and scattering plus absorption
uniform float uAtmMieHeight;       // km
uniform float uAtmMieG;            // how much of it goes forwards (0: all round .. 1: straight on)
uniform vec3  uAtmOzone;           // ozone: absorption per km where it is thickest (25 km up)
uniform vec3  uAtmGround;          // the ground's albedo, as the air sees it from far off

const float ATM_PI = 3.14159265358979;

// ---- what is in the air at a height ------------------------------------------------------------
struct AtmMedium {
    vec3 rayleigh;  // scattering by molecules
    vec3 mie;       // scattering by haze
    vec3 scatter;   // both
    vec3 extinct;   // all the light taken out of a beam, scattered or absorbed
};

AtmMedium atmMediumAt(float r) {
    float     h  = max(r - uAtmBottom, 0.0);
    float     dm = exp(-h / uAtmMieHeight);
    AtmMedium m;
    m.rayleigh = uAtmRayleigh * exp(-h / uAtmRayleighHeight);
    m.mie      = uAtmMieScatter * dm;
    m.scatter  = m.rayleigh + m.mie;
    // (Ozone lies in a layer round 25 km, thinning to nothing 15 km either side.)
    m.extinct = m.rayleigh + uAtmMieExtinct * dm + uAtmOzone * max(0.0, 1.0 - abs(h - 25.0) / 15.0);
    return m;
}

float atmRayleighPhase(float c) { return 3.0 / (16.0 * ATM_PI) * (1.0 + c * c); }
// Cornette and Shanks: Henyey-Greenstein's forward lobe with the (1 + c^2) of a small sphere.
float atmMiePhase(float c, float g) {
    float k = 3.0 / (8.0 * ATM_PI) * (1.0 - g * g) / (2.0 + g * g);
    return k * (1.0 + c * c) / pow(max(1.0 + g * g - 2.0 * g * c, 1e-4), 1.5);
}

// The nearest distance >= 0 along the ray to the sphere of radius R round the planet's middle;
// -1 when it misses (or only lies behind).
float atmHit(vec3 ro, vec3 rd, float R) {
    float b = dot(ro, rd), c = dot(ro, ro) - R * R;
    float d = b * b - c;
    if (d < 0.0) return -1.0;
    float s = sqrt(d);
    if (-b - s >= 0.0) return -b - s;
    if (-b + s >= 0.0) return -b + s;
    return -1.0;
}

// A table's texel centres at its edges: 0..1 to the middles of its first and last texels.
float atmToSub(float u, float size) { return (u * (size - 1.0) + 0.5) / size; }
float atmFromSub(float u, float size) { return (u * size - 0.5) / (size - 1.0); }

// ---- the transmittance table: from height r, at cosine mu to the zenith, out of the air -----------
const vec2 ATM_TRANSMITTANCE_SIZE = vec2(256.0, 64.0);

vec2 atmTransmittanceUv(float r, float mu) {
    float H    = sqrt(uAtmTop * uAtmTop - uAtmBottom * uAtmBottom);
    float rho  = sqrt(max(r * r - uAtmBottom * uAtmBottom, 0.0));
    float disc = r * r * (mu * mu - 1.0) + uAtmTop * uAtmTop;
    float d    = max(-r * mu + sqrt(max(disc, 0.0)), 0.0);
    float dMin = uAtmTop - r, dMax = rho + H;
    return vec2(atmToSub((d - dMin) / max(dMax - dMin, 1e-6), ATM_TRANSMITTANCE_SIZE.x), atmToSub(rho / H, ATM_TRANSMITTANCE_SIZE.y));
}

void atmTransmittanceRMu(vec2 uv, out float r, out float mu) {
    float xMu = atmFromSub(uv.x, ATM_TRANSMITTANCE_SIZE.x), xR = atmFromSub(uv.y, ATM_TRANSMITTANCE_SIZE.y);
    float H   = sqrt(uAtmTop * uAtmTop - uAtmBottom * uAtmBottom);
    float rho = H * xR;
    r         = sqrt(rho * rho + uAtmBottom * uAtmBottom);
    float dMin = uAtmTop - r, dMax = rho + H;
    float d    = dMin + xMu * (dMax - dMin);
    mu         = d == 0.0 ? 1.0 : clamp((H * H - rho * rho - d * d) / (2.0 * r * d), -1.0, 1.0);
}

#ifdef ATM_TABLES
uniform sampler2D uAtmTransmittance;  // 256 x 64
uniform sampler2D uAtmMultiScatter;   // 32 x 32

vec3 atmTransmittance(float r, float mu) { return textureLod(uAtmTransmittance, atmTransmittanceUv(r, mu), 0.0).rgb; }

// The light scattered twice and more, per unit of scattering, at height r with the sun at
// cosine muS to the zenith (Hillaire's table: the whole series summed as a geometric one).
vec3 atmMultiScatter(float r, float muS) {
    vec2 uv = vec2(atmToSub(muS * 0.5 + 0.5, 32.0), atmToSub(clamp((r - uAtmBottom) / (uAtmTop - uAtmBottom), 0.0, 1.0), 32.0));
    return textureLod(uAtmMultiScatter, uv, 0.0).rgb;
}

// The sun as the air lets it through to a point: none once the planet stands in the way.
vec3 atmSunAt(vec3 p, vec3 toSun) {
    float r   = length(p);
    float muS = dot(p / r, toSun);
    // (The planet's shadow, softened over the sun's own half-degree.)
    float sinHorizon = uAtmBottom / r;
    float cosHorizon = -sqrt(max(1.0 - sinHorizon * sinHorizon, 0.0));
    float seen       = smoothstep(cosHorizon - 0.0045, cosHorizon + 0.0045, muS);
    return atmTransmittance(r, muS) * seen;
}

// ---- along a ray --------------------------------------------------------------------------------
struct AtmRay {
    vec3 L;  // light scattered into it towards the eye (per unit of the sun's light above the air)
    vec3 T;  // the share of what lies behind that comes through
};

// From ro (km, from the planet's middle) along rd to tMax km (or out of the air, or to the ground),
// in `steps` steps that grow with distance (most of the air on a level line is in its first
// kilometres). sunLit 1: the sun's own scattering; the twice-and-more scattered light always.
// ground: what the ground under the ray reflects, when the ray ends on it.
AtmRay atmIntegrate(vec3 ro, vec3 rd, float tMax, vec3 toSun, int steps, bool ground) {
    AtmRay res;
    res.L = vec3(0.0);
    res.T = vec3(1.0);
    float tTop = atmHit(ro, rd, uAtmTop);
    float tBot = atmHit(ro, rd, uAtmBottom);
    if (tTop < 0.0 && length(ro) > uAtmTop) return res;
    float tEnd    = tBot >= 0.0 ? tBot : tTop;
    bool  onGround = tBot >= 0.0 && tBot <= tMax;
    tEnd           = min(tEnd, tMax);
    if (tEnd <= 0.0) return res;
    float c  = dot(rd, toSun);
    float pR = atmRayleighPhase(c), pM = atmMiePhase(c, uAtmMieG);
    float tA = 0.0;
    for (int i = 0; i < steps; ++i) {
        float f  = float(i + 1) / float(steps);
        float tB = tEnd * f * f;
        float t  = mix(tA, tB, 0.3);
        float dt = tB - tA;
        tA       = tB;
        vec3      p = ro + rd * t;
        float     r = length(p);
        AtmMedium m = atmMediumAt(r);
        vec3  stepT = exp(-m.extinct * dt);
        float muS   = dot(p / r, toSun);
        vec3  S     = atmSunAt(p, toSun) * (m.rayleigh * pR + m.mie * pM) + atmMultiScatter(r, muS) * m.scatter;
        // (Integrated over the step as it dims along it: energy kept however long the step.)
        res.L += res.T * (S - S * stepT) / max(m.extinct, vec3(1e-7));
        res.T *= stepT;
    }
    if (ground && onGround) {
        vec3  p   = ro + rd * tBot;
        vec3  up  = normalize(p);
        float muS = dot(up, toSun);
        res.L += res.T * atmTransmittance(uAtmBottom, muS) * max(muS, 0.0) * uAtmGround / ATM_PI;
    }
    return res;
}
#endif

// ---- the sky seen from one height: 192 x 108, the sun's bearing along u -------------------------
// v: the zenith at 0, the horizon at 0.5 (rows crowded towards it), straight down at 1.
const vec2 ATM_SKYVIEW_SIZE = vec2(192.0, 108.0);

vec2 atmSkyViewUv(float r, float viewMu, float lightViewCos, bool hitsGround) {
    float vHorizon = sqrt(max(r * r - uAtmBottom * uAtmBottom, 0.0));
    float beta     = acos(clamp(vHorizon / r, -1.0, 1.0));
    float zha      = ATM_PI - beta;  // from the zenith to the horizon
    vec2  uv;
    float a = acos(clamp(viewMu, -1.0, 1.0));
    if (!hitsGround) {
        float k = 1.0 - sqrt(max(1.0 - a / zha, 0.0));
        uv.y    = k * 0.5;
    } else {
        uv.y = sqrt(max((a - zha) / beta, 0.0)) * 0.5 + 0.5;
    }
    uv.x = sqrt(clamp(-lightViewCos * 0.5 + 0.5, 0.0, 1.0));
    return vec2(atmToSub(uv.x, ATM_SKYVIEW_SIZE.x), atmToSub(uv.y, ATM_SKYVIEW_SIZE.y));
}

#endif
