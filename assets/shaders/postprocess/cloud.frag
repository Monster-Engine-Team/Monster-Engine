#version 430 core
// =============================================================================
// Clouds and smoke that are there (CloudPass): volumes of droplets or soot whose
// density is cut from 3D noise (cloud_density.glsl), marched along each view ray
// from the eye to whatever the ray meets first. Seen from under them, from beside
// them or from inside (the march starts at the eye: in a cloud, the world goes
// white and comes back as it thins). What stands in a cloud is hidden by as much
// cloud as is before it; what stands before a cloud hides it.
//
// A layer of cloud between two heights, as wide as the sky, and up to twelve
// volumes in boxes of their own (banks of cloud, bodies of smoke), marched one
// after the other from the nearest: what the near ones let through lights the
// eye from the far ones.
//
// Light: the sun reaches a point through the cloud between them (a short march
// towards it), and is scattered forwards much more than back (two lobes: the
// bright rim round the sun, the darker far side). Light scattered more than
// once, which is most of what makes a cloud white, is the same sum again at
// lower orders: each fainter, reaching deeper, less forward. The sky lights it
// from all round, the top more than the base. Smoke is the same thing with most
// of the light kept instead of scattered: its colour is the share it gives back.
//
// Out: rgb the light sent to the eye, a what comes through.
// Half resolution; cloud_composite.frag lays it over the picture.
// =============================================================================
#include "../include/cloud_density.glsl"
#include "../include/cloud_shade.glsl"

in vec2 vTexCoord;
out vec4 FragColor;

layout(binding = 1) uniform sampler2D   uDepthTexture;
layout(binding = 4) uniform samplerCube uSky;
uniform int   uHasSky;
uniform float uSkyLod;        // the sky map's blurred level (what lights the cloud from all round)

uniform mat4  uInvViewProj;
uniform vec3  uCameraPos;
uniform vec3  uToSun;
uniform vec3  uSunLight;      // the sun's colour times its strength
uniform vec3  uAmbient;       // the sky's light where there is no sky map
uniform float uSkyDim;        // 1 - the sky's light now as a share of what its map holds (0: the map as it is)

uniform float uMaxDistance;   // m: the layer is marched no further than this
uniform float uFade;          // m over which a far cloud takes the sky's colour
// The air between the eye and the cloud (AtmospherePass's aerial table): when on, the cloud is
// dimmed by the air before it and that air's own light laid over it; past that, far off, the
// layer still fades to the sky drawn behind it (uFade), the air's own sky table then.
#include "../include/atmosphere.glsl"
layout(binding = 5) uniform sampler3D uAtmAerial;
layout(binding = 6) uniform sampler2D uAtmSkyView;
uniform int   uAtmAerialOn;
uniform float uAtmAerialKm;
uniform float uAtmCameraR;
uniform vec3  uAtmToSun;
// The near air (VolumetricPass's, rgb what it scatters, a what comes through), laid over the
// cloud as it was over the sky beside it: a cloud and the gap next to it seen through the same air.
layout(binding = 7) uniform sampler2D uLocalAir;
uniform int uLocalAirOn;

vec4 airTo(float far, float weight) {
    float km = far / weight * 0.001;
    return textureLod(uAtmAerial, vec3(vTexCoord, sqrt(clamp(km / uAtmAerialKm, 0.0, 1.0))), 0.0);
}
vec3 atmSkyThere(vec3 rd) {
    vec3  d  = vec3(rd.x, max(rd.y, 0.0), rd.z);
    vec2  dh = d.xz, sh = uAtmToSun.xz;
    float lv = dot(dh, dh) > 1e-10 && dot(sh, sh) > 1e-10 ? dot(normalize(dh), normalize(sh)) : 1.0;
    return textureLod(uAtmSkyView, atmSkyViewUv(uAtmCameraR, normalize(d).y, lv, false), 0.0).rgb;
}
uniform float uSunGain;
uniform int   uSteps, uLightSteps;
uniform float uStep;          // the layer's first step, as a share of its thickness
uniform float uGrow;          // how much longer each of the layer's steps is, per metre gone

float hg(float c, float g) {
    float g2 = g * g;
    return (1.0 - g2) / (4.0 * 3.14159265 * pow(1.0 + g2 - 2.0 * g * c, 1.5));
}
float phase(float c, float k) { return mix(hg(c, -0.22 * k), hg(c, 0.80 * k), 0.62); }
float dither(vec2 px) { return fract(52.9829189 * fract(dot(px, vec2(0.06711056, 0.00583715)))); }

float densAt(int v, vec3 p, float lod) { return v < 0 ? layerDensity(p, lod) : volDensity(v, p, lod); }
float baseAt(int v, vec3 p, float lod) { return v < 0 ? layerBase(p, lod) : volBase(v, p, lod); }

// What one ray gathers so far: the light sent to the eye, what still comes through, and where
// along the ray it was gathered (for the fade into the distance).
struct Ray {
    vec3  L;
    float T, far, weight;
};

// Light scattered once, twice, three and four times: how deep each reaches, how strong it is and how much of it goes forward.
const vec4 kReach = vec4(1.0, 0.42, 0.1764, 0.074088), kShare = vec4(1.0, 0.55, 0.3025, 0.166375), kForward = vec4(1.0, 0.5, 0.25, 0.125);

// The march through the layer (v = -1) or through volume v, between s.x and s.y along the ray.
void march(int v, vec2 s, vec3 ro, vec3 rd, float jit, float c, vec4 orders, vec3 skyUp, vec3 skyDown, inout Ray ray) {
    if (s.y <= s.x || ray.T <= 0.0) return;
    float thick, sigmaMax, scale, grow, base;
    vec3  albedo;
    int   steps;
    if (v < 0) {
        thick = uLayerY.y - uLayerY.x, sigmaMax = uDensity, scale = uScale, grow = uGrow, albedo = vec3(1.0);
        steps = uSteps;
        // Looked at from low near the horizon the ray crosses the layer over tens of kilometres:
        // the first step made as long as it takes for the steps (each `grow` longer a metre) to
        // reach the far end. Left short of it, a row of pixels that went through a gap in the
        // first few kilometres showed the sky beside one that met cloud: holes along the horizon.
        float span = s.y - s.x;
        base  = max(thick * uStep, grow > 0.0 ? span * grow / (pow(1.0 + grow, float(steps)) - 1.0) : span / float(steps));
    } else {
        thick = uVolMax[v].y - uVolMin[v].y, sigmaMax = uVolMin[v].w, scale = uVolShape[v].x, grow = 0.0, albedo = uVolColor[v].rgb;
        steps = max(uSteps / 2, 16);
        base  = max(thick * 0.02, (s.y - s.x) / float(steps));
    }
    float reach = thick * 0.45;
    float lstep = reach / float(max(uLightSteps, 1));
    float t     = s.x;
    for (int i = 0; i < steps; ++i) {
        float dt = min(base + (t - s.x) * grow, s.y - t);
        if (dt <= 1e-4) break;
        float at  = t + dt * jit;
        vec3  p   = ro + rd * at;
        // (A texel of the noise against what a pixel covers at this distance, and against the
        // step: read at points further apart than its texels, the noise gives a different cloud
        // to each pixel. The shape noise has 128 texels a period, a step is jittered over half.)
        float lod = clamp(max(log2(max(at * scale * 0.4, 1.0)), log2(max(dt * scale * 64.0, 1.0))), 0.0, 4.0);
        float d   = densAt(v, p, lod);
        if (d > 0.002) {
            float sigma = d * sigmaMax;
            // The cloud between here and the sun.
            float tau = 0.0;
            for (int j = 0; j < uLightSteps; ++j) {
                float far_ = lstep * (float(j) + 0.5) * (1.0 + 0.35 * float(j));
                tau += baseAt(v, p + uToSun * far_, lod + 1.0) * sigmaMax * lstep * (1.0 + 0.7 * float(j));
            }
            // Once scattered, and again and again: fainter, reaching deeper, less forward.
            float sun = dot(orders, exp(-tau * kReach));
            // And what is left after many more: no direction to it, reaching through the whole cloud
            // (why a cloud's shaded side and its base are grey, not black).
            sun += 0.05 * exp(-tau * 0.03);
            // (What stands under the sky's clouds has their shade on it.)
            if (v >= 0) sun *= cloudShadeLayer(p);
            float h   = v < 0 ? layerHeight(p) : volHeight(v, p);
            // A thin edge turned away from the sun scatters little back (the dark crease of a billow).
            float powder = mix(1.0, 1.0 - exp(-d * 9.0 - tau * 1.5), 0.55 * saturate(0.6 - c * 0.6));
            vec3  amb = mix(skyUp * 0.5 + skyDown * 0.35, skyUp, h) * mix(0.55, 1.0, exp(-d * 2.5));
            vec3  S   = (uSunLight * (sun * powder * uSunGain) + amb) * albedo * sigma;
            float Tr  = exp(-sigma * dt);
            vec3  Si  = (S - S * Tr) / sigma;
            ray.L += ray.T * Si;
            ray.far += at * ray.T * (1.0 - Tr);
            ray.weight += ray.T * (1.0 - Tr);
            ray.T *= Tr;
            if (ray.T < 0.012) {
                ray.T = 0.0;
                break;
            }
        }
        t += dt;
    }
}

// How far into a box the ray goes: x where it enters, y where it leaves (x >= y: it misses).
vec2 boxSpan(vec3 lo, vec3 hi, vec3 ro, vec3 rd) {
    vec3 inv = 1.0 / (abs(rd) + 1e-7) * sign(rd + 1e-9);
    vec3 a = (lo - ro) * inv, b = (hi - ro) * inv;
    vec3 n = min(a, b), f = max(a, b);
    return vec2(max(max(n.x, n.y), max(n.z, 0.0)), min(min(f.x, f.y), f.z));
}
vec2 layerSpan(vec3 ro, vec3 rd) {
    if (abs(rd.y) < 1e-5) return (ro.y > uLayerY.x && ro.y < uLayerY.y) ? vec2(0.0, uMaxDistance) : vec2(1.0, 0.0);
    float a = (uLayerY.x - ro.y) / rd.y, b = (uLayerY.y - ro.y) / rd.y;
    return vec2(max(min(a, b), 0.0), max(a, b));
}

void main() {
    float depth = texture(uDepthTexture, vTexCoord).r;
    vec2  ndc   = vTexCoord * 2.0 - 1.0;
    // (A point half way into the depth, not on the far plane: that one is 100 km off or further,
    // and its place in the world is too coarse a number to aim a ray by.)
    vec4  onRay = uInvViewProj * vec4(ndc, 0.0, 1.0);
    vec3  rd    = normalize(onRay.xyz / onRay.w - uCameraPos);
    vec3  ro    = uCameraPos;
    float scene = 1e9;
    if (depth < 0.9999995) {
        vec4 w = uInvViewProj * vec4(ndc, depth * 2.0 - 1.0, 1.0);
        scene  = length(w.xyz / w.w - ro);
    }
    vec3 skyUp = uAmbient, skyDown = uAmbient * 0.6, skyThere = uAmbient;
    if (uHasSky == 1) {
        skyUp    = textureLod(uSky, vec3(0.0, 1.0, 0.0), uSkyLod).rgb;
        skyDown  = textureLod(uSky, vec3(0.0, -1.0, 0.0), uSkyLod).rgb;
        skyThere = textureLod(uSky, vec3(rd.x, max(rd.y, 0.02), rd.z), max(uSkyLod - 3.0, 0.0)).rgb;
    }
    // (A night sky drawn darker than its map: the clouds lit and faded by it as it is drawn.)
    float skyGain = 1.0 - clamp(uSkyDim, 0.0, 1.0);
    skyUp    *= skyGain;
    skyDown  *= skyGain;
    skyThere *= skyGain;
    if (uAtmAerialOn == 1) skyThere = atmSkyThere(rd);  // (the sky the air draws there)
    float jit = dither(gl_FragCoord.xy);
    float c   = dot(rd, uToSun);
    vec4  orders = kShare * vec4(phase(c, kForward.x), phase(c, kForward.y), phase(c, kForward.z), phase(c, kForward.w));  // (one for the whole ray)
    Ray   ray = Ray(vec3(0.0), 1.0, 0.0, 0.0);

    vec2 ls = vec2(1.0, 0.0);
    if (uLayer == 1) {
        ls   = layerSpan(ro, rd);
        ls.y = min(min(ls.y, scene), ls.x + uMaxDistance);
    }
    // From under the layer, what stands on the ground is nearer than it: the volumes first.
    bool volumesFirst = uLayer == 0 || ro.y < uLayerY.x;
    if (!volumesFirst) march(-1, ls, ro, rd, jit, c, orders, skyUp, skyDown, ray);
    float layerFar = ray.far, layerWeight = ray.weight;
    for (int v = 0; v < uVolCount && v < MAX_CLOUD_VOLUMES; ++v) {
        vec2 s = boxSpan(uVolMin[v].xyz, uVolMax[v].xyz, ro, rd);
        s.y    = min(s.y, scene);
        march(v, s, ro, rd, jit, c, orders, skyUp, skyDown, ray);
    }
    if (volumesFirst) {
        float farWas = ray.far, weightWas = ray.weight;
        vec3  LWas   = ray.L;
        float TWas   = ray.T;
        march(-1, ls, ro, rd, jit, c, orders, skyUp, skyDown, ray);
        // Far off, the air between takes the layer towards the sky's own colour (what is near, a
        // bank or a body of smoke, keeps its own). The cloud stays as opaque as it is: made to let
        // the picture behind it through instead, the stars and the sun's disc shone through it.
        float w     = ray.weight - weightWas;
        vec3  layer = ray.L - LWas;
        // With the air worked out: each at its own distance (weighted by what it hides), its light
        // dimmed by the air in front of it and that air's own light where it hides what lay
        // behind (the sky drawn there held that light; the cloud took it away with the rest).
        if (uAtmAerialOn == 1) {
            if (weightWas > 0.0) {
                vec4 air = airTo(farWas, weightWas);
                LWas     = LWas * air.a + air.rgb * (1.0 - TWas);
            }
            if (w > 0.0) {
                vec4 air = airTo(ray.far - farWas, w);
                layer    = layer * air.a + air.rgb * (TWas - ray.T);
            }
        }
        if (w > 0.0 && uFade > 0.0) layer = mix(skyThere * (TWas - ray.T), layer, exp(-((ray.far - farWas) / w) / uFade));
        ray.L = LWas + layer;
    } else {
        if (uAtmAerialOn == 1 && ray.weight > 0.0) {
            vec4 air = airTo(ray.far, ray.weight);
            ray.L    = ray.L * air.a + air.rgb * (1.0 - ray.T);
        }
        if (layerWeight > 0.0 && uFade > 0.0) {
            // (From over the layer or inside it the same fade, on the layer's own share of the light.)
            float seen = exp(-(layerFar / layerWeight) / uFade);
            ray.L      = mix(ray.L, mix(skyThere * (1.0 - ray.T), ray.L, seen), 0.999);
        }
    }
    if (uLocalAirOn == 1) {
        vec4 near = textureLod(uLocalAir, vTexCoord, 0.0);
        ray.L     = ray.L * near.a + near.rgb * (1.0 - ray.T);
    }
    FragColor = vec4(ray.L, ray.T);
}
