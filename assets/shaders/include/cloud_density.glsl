#ifndef CLOUD_DENSITY_GLSL
#define CLOUD_DENSITY_GLSL
// =============================================================================
// Where there is cloud or smoke, and how much (CloudPass): shared by what draws
// them (cloud.frag) and by the map of the shade they cast (cloud_shadow.frag),
// so that a cloud's shadow is the shadow of that cloud.
//
// Two things are marched, by the same rules:
//   - the layer: cumulus over the whole sky between two heights. Flat underneath
//     where the air it rose in began to condense, heaped up from there in domes
//     that narrow as they go higher, cauliflower at the edges.
//   - volumes, each in its own box: a bank of cloud lying on the ground, or a
//     body of smoke (a blast's column, a burning engine's plume), each with its
//     own thickness, its own colour and its own age.
// The body comes from a slow noise cut at a level; finer noise then eats the edge.
// =============================================================================
layout(binding = 2) uniform sampler3D uShape;
layout(binding = 3) uniform sampler3D uDetail;

// The layer.
uniform int   uLayer;         // 1: there is one
uniform vec2  uLayerY;        // its base and its top
uniform float uCoverage;      // 0 a clear sky .. 1 overcast
uniform float uDensity;       // extinction per metre where the cloud is thickest
uniform float uScale;         // the shape noise repeats every 1 / uScale metres
uniform float uDetailScale;   // the detail noise, as many times finer
uniform vec3  uWind;          // m the noise has drifted

// The volumes, the nearest the eye first.
#define MAX_CLOUD_VOLUMES 12
uniform int  uVolCount;
uniform vec4 uVolMin[MAX_CLOUD_VOLUMES];    // xyz: the box's low corner; w: extinction per metre at the thickest
uniform vec4 uVolMax[MAX_CLOUD_VOLUMES];    // xyz: its high corner; w: how much of the box is filled, 0..1
uniform vec4 uVolShape[MAX_CLOUD_VOLUMES];  // x: the noise repeats every 1 / x metres; y: the detail, as many times finer; z: 0 a bank of cloud, 1 smoke; w: its own seed
uniform vec4 uVolColor[MAX_CLOUD_VOLUMES];  // rgb: the share of the light it scatters (cloud 1, soot 0.08); a: smoke's age, 0 new .. 1 gone
uniform vec4 uVolDrift[MAX_CLOUD_VOLUMES];  // xyz: m its noise has drifted (smoke: it boils upwards)

float remap(float x, float a, float b, float c, float d) { return c + (x - a) / (b - a) * (d - c); }
float saturate(float x) { return clamp(x, 0.0, 1.0); }

// The shape noise, read with the blend between its texels eased at both ends. (Blended in
// straight lines, as the sampler does it, a level cut through the noise shows the texels as
// facets: clouds made of blocks.)
vec4 shapeAt(vec3 q, float lod) {
    if (lod < 1.0) {
        vec3 size = vec3(textureSize(uShape, 0));
        vec3 x    = q * size + 0.5;
        vec3 i    = floor(x), f = x - i;
        f         = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
        q         = (i + f - 0.5) / size;
    }
    return textureLod(uShape, q, lod);
}
// (core > 0: only the strongest of the noise counts, its middles; 0.6 of it about the cores alone.)
float billows(vec3 q, float lod, float core) {
    vec4  n   = shapeAt(q, lod);
    float fbm = n.g * 0.625 + n.b * 0.25 + n.a * 0.125;
    float lo  = mix(0.60, 0.88, core);
    return saturate(remap(remap(n.r, fbm - 1.0, 1.0, 0.0, 1.0), lo, max(0.94, lo + 0.05), 0.0, 1.0));
}
float billows(vec3 q, float lod) { return billows(q, lod, 0.0); }
// The same noise as it is, without the cut that makes separate heaps of it: smoke is one body.
float roil(vec3 q, float lod) {
    vec4  n   = shapeAt(q, lod);
    float fbm = n.g * 0.625 + n.b * 0.25 + n.a * 0.125;
    return saturate(remap(remap(n.r, fbm - 1.0, 1.0, 0.0, 1.0), 0.45, 0.95, 0.0, 1.0));
}
// Finer noise eats the edge: wisps low down, hard billows above (h: 0 the base .. 1 the top).
float eaten(float d, vec3 q, float h, float lod, float much) {
    vec3  dn = textureLod(uDetail, q, lod).rgb;
    float hf = dn.r * 0.625 + dn.g * 0.25 + dn.b * 0.125;
    float e  = mix(hf, 1.0 - hf, saturate(h * 4.0));
    float e2 = textureLod(uDetail, q * 3.1 + 0.37, lod).g;  // once more, finer: the crumbs at the very edge
    e        = e * 0.75 + (1.0 - e2) * 0.25;
    return saturate(remap(d, e * much, 1.0, 0.0, 1.0));
}

// ---- the layer -------------------------------------------------------------------------------
float layerHeight(vec3 p) { return saturate((p.y - uLayerY.x) / (uLayerY.y - uLayerY.x)); }
const float kMostLift = 0.17;  // the most a cloud's base is raised by, as a share of the layer: 0.05 its own, 0.12 between its lobes
float layerBase(vec3 p, float lod) {
    float h = (p.y - uLayerY.x) / (uLayerY.y - uLayerY.x);
    if (uLayer == 0 || h <= 0.0 || h >= 1.0) return 0.0;
    vec3  q = (p + uWind) * uScale;
    // Clouded here, clear there: a slow noise over the ground says how much of the sky a place has
    // covered. (The noise's own values lie between about 0.5 and 0.8: spread to 0..1 first.)
    float patches = saturate((textureLod(uShape, vec3(q.xz * 0.31 + 0.37, 0.31), 0.0).r - 0.50) / 0.30);
    float cover   = smoothstep(1.0 - uCoverage - 0.16, 1.0 - uCoverage + 0.16, patches);
    if (cover <= 0.0) return 0.0;
    // Flat underneath, where the rising air condenses, but not cut off by one plane. The base lies
    // higher under one cloud than under the next (up to 5% of the layer), and under each it hangs
    // in lobes a few hundred metres across (Worley cells: lowest in their middles, creased up
    // between them, up to 12% of the layer); over it, through the lowest 15% of the cloud, only
    // the middles of the billows reach down. (One plane for all of them sliced every cloud at the
    // same height: seen far off, a ruled line along the bottom of each. A base seen from afar is
    // its lowest point along the eye's ray, so a bowl as wide as the cloud still showed as a
    // line: only lobes narrower than the cloud break it. Thinning the cloud to round it made holes.)
    // (All of it goes as the clouds get far, lod 0.5..2, some tens of kilometres off: there a lobe
    // is a pixel or two, and the gaps opened under every cloud showed far ones in white specks.)
    float near  = 1.0 - smoothstep(0.5, 2.0, lod);
    float lift  = 0.0;
    float top   = mix(0.45, 1.0, cover);
    if (h - kMostLift * near >= top * (1.0 - kMostLift * near)) return 0.0;  // (over the dome wherever its base lies)
    if (near > 0.0) {
        float lobes = smoothstep(0.35, 0.85, textureLod(uShape, vec3(q.xz * 1.6 + 0.19, 0.47), 0.0).g);
        lift = near * (0.05 * saturate((textureLod(uShape, vec3(q.xz * 0.83 + 0.71, 0.63), 0.0).r - 0.50) / 0.30) + 0.12 * (1.0 - lobes));
    }
    float hb   = (h - lift) / (1.0 - lift);  // over this place's base: 0 there .. 1 the top
    if (hb <= 0.0) return 0.0;
    // Less of the sky is cloud the higher one looks in the layer: a dome, not a slab. Where the
    // sky is more covered the domes stand taller.
    float dome   = 1.0 - smoothstep(0.06, top, hb);
    float coverH = cover * pow(dome, 0.55);
    if (coverH <= 0.0) return 0.0;
    float core   = near * (1.0 - smoothstep(0.0, 0.15, hb));
    // Thicker inside and higher up, where more has condensed.
    return saturate(remap(billows(q, lod, core), 1.0 - coverH, 1.0, 0.0, 1.0)) * smoothstep(0.0, 0.03, hb) * mix(0.75, 1.25, h);
}
float layerDensity(vec3 p, float lod) {
    float d = layerBase(p, lod);
    if (d <= 0.0) return 0.0;
    return eaten(d, (p + uWind * 1.4) * uScale * uDetailScale, layerHeight(p), lod, 0.42);
}

// ---- a volume --------------------------------------------------------------------------------
float volHeight(int i, vec3 p) { return saturate((p.y - uVolMin[i].y) / (uVolMax[i].y - uVolMin[i].y)); }
float volBase(int i, vec3 p, float lod) {
    vec3 lo = uVolMin[i].xyz, hi = uVolMax[i].xyz;
    vec3 c  = (p - 0.5 * (lo + hi)) / (0.5 * (hi - lo));  // -1..1 across the box
    if (any(greaterThan(abs(c), vec3(1.0)))) return 0.0;
    float h     = c.y * 0.5 + 0.5;
    float fill  = uVolMax[i].w;
    // (Its noise is its own, laid from its box's corner: a body of smoke that rises takes its
    // shape with it, and two boxes alike with the same seed hold the same cloud.)
    vec3  q     = (p - lo + uVolDrift[i].xyz) * uVolShape[i].x + uVolShape[i].w * 7.31;
    if (uVolShape[i].z < 0.5) {
        // A bank of cloud: all of the box's middle, less towards its sides; a dome on top.
        float edge = 1.0 - smoothstep(0.35, 1.0, length(c.xz));
        if (edge <= 0.0) return 0.0;
        float coverH = fill * edge * pow(1.0 - smoothstep(0.06, 1.0, h), 0.35);
        if (coverH <= 0.0) return 0.0;
        return saturate(remap(billows(q, lod), 1.0 - coverH, 1.0, 0.0, 1.0)) * smoothstep(0.0, 0.06, h) * mix(0.75, 1.25, h);
    }
    // Smoke: a rounded body, thickest in its middle, torn all round; as it ages it thins from
    // the outside in and comes apart.
    float age  = uVolColor[i].a;
    float r    = length(c);
    float body = 1.0 - smoothstep(0.15, 1.0, r);
    float keep = fill * body * (1.0 - 0.75 * age * age);
    if (keep <= 0.0) return 0.0;
    return saturate(remap(roil(q, lod), 1.0 - keep, 1.0, 0.0, 1.0)) * (1.0 - age) * (1.0 - age * 0.5);
}
float volDensity(int i, vec3 p, float lod) {
    float d = volBase(i, p, lod);
    if (d <= 0.0) return 0.0;
    vec3 q = (p - uVolMin[i].xyz + uVolDrift[i].xyz * 1.4) * uVolShape[i].x * uVolShape[i].y + uVolShape[i].w * 3.17;
    return eaten(d, q, uVolShape[i].z < 0.5 ? volHeight(i, p) : 1.0, lod, uVolShape[i].z < 0.5 ? 0.42 : 0.40);
}

#endif
