// =============================================================================
// Layered materials (TextureMaterial::Layers, uShading 4; engine/renderer/LayeredMaterial.h).
// Several textured materials laid in order, each over those before it as much as its rule says
// (height band, slope band, edges moved by noise), and where it is partly there, coming up through
// the one under it by its relief: the tops of its own bumps first, or (a layer that fills hollows)
// the low places of what is under it first. Never a smear of two pictures, never a line.
// =============================================================================
#ifndef LAYERED_GLSL
#define LAYERED_GLSL

layout(binding = 14) uniform sampler2DArray uLayers;  // 2 slices a layer: colour + relief, ARM; then the noise, the paint
layout(binding = 23) uniform sampler2DArray uLayerNormals;  // a slice a layer
uniform int  uHasLayers;
uniform int  uLayerCount;
uniform vec4 uLayerWhere[8];  // height from, to, soft; base share
uniform vec4 uLayerSlope[8];  // slope (normal.y) from, to, soft; noise
uniform vec4 uLayerLook[8];   // 1 / tile m, noise scale, roughness x, flags (1 fills hollows, 2 three-way)
uniform vec4 uLayerTint[8];  // tint; w: the share of its bands it covers, in patches (1 all)
uniform vec4 uLayersAll;     // blend depth, debug view (1 the layers in colours, 2 + k how much of layer k shows), 1: paint channels 4..7 too, 1: the normals are x and y alone
uniform vec4 uLayersWet;     // wet below, wet soft, dry again below, a film of water below
uniform vec4 uLayerPaint[8];  // x the paint's channel it is painted by (-1 none), y the paint's edge soft, z 1: where the channel is not, w the edge's level
uniform vec4 uLayersPaint;    // xy the paint's corner (x, z), zw 1 / its size (m); 0: no paint (else the slice after the noise, channels 4..7 the next)

// One layer read at a point: colour (alpha: relief 0..1), the world normal its map gives, and ARM.
struct LayerRead {
    vec4 colour;
    vec3 normal;
    vec3 arm;
};

// The rules' noise, read from the array's last slice (LayeredMaterial.cpp, NoisePicture): at q
// cells of its slowest noise, rgb three unrelated sums of three octaves (as owFbm), a one octave
// alone (as owNoise). One read in place of a dozen hashes.
vec4 lyNoise(vec2 q) { return textureLod(uLayers, vec3(q * (1.0 / 32.0), float(uLayerCount * 2)), 0.0); }

// A texture's normal (OpenGL convention) laid on a plane whose axes are t (u) and b (v), the
// surface's normal n: whiteout blend, so the map's relief adds to the surface's own slope.
vec3 lyNormalOn(vec3 tn, vec3 n, vec3 t, vec3 b) {
    return normalize(t * tn.x + b * tn.y + n * tn.z);
}

// Hex tiling (after Mikkelsen, "Practical Real-Time Hex-Tiling", JCGT 11(2), 2022): the plane cut
// in a triangle grid; round each vertex a hexagon showing the picture turned and moved at random;
// at a point the three hexagons round it mixed by how near it is to each (w^7) and how high each
// one's relief is there (0.4 + 0.6 relief: the tops of the stones win, not a smear of three). No
// tile repeats, no line between hexagons. The random is an integer hash cut to 8 bits, repeating
// every 64 vertices (tools/blender ground_look reads the same numbers from a 64 x 64 table, so the
// editor shows this ground as the game does).
const float kLyHex = 1.7320508;  // sqrt(3) vertices a tile: hexagons about 1.15 tiles across
float lyHash8(ivec2 c, int seed) {
    uint h = uint(c.x) * 374761393u + uint(c.y) * 668265263u + uint(seed) * 2246822519u;
    h      = (h ^ (h >> 13u)) * 1274126177u;
    return float((h ^ (h >> 16u)) & 255u) / 255.0;
}

// The three slices at uv for layer k, hex tiled. gx, gy: uv's change across a pixel (each read
// takes them turned as its uv is, so the mip and the filtering are right, inside branches too).
// The normal and ARM read only from the hexagons that show; the normal not at all with `normals`
// off (far off, where it would be finer than a pixel). Then the layer's colour wandering by ±8 %
// over some 20 m, each layer its own way (world: p.xz).
void lyFetch(int k, vec2 uv, vec2 gx, vec2 gy, vec2 world, bool normals, out vec4 colour, out vec3 tn, out vec3 arm) {
    float base = float(k * 2);
    vec2  st   = uv * kLyHex;
    vec2  sk   = vec2(st.x - 0.57735027 * st.y, 1.15470054 * st.y);
    vec2  b    = floor(sk), f = sk - b;
    float z    = 1.0 - f.x - f.y;
    float s    = z < 0.0 ? 1.0 : 0.0, s2 = 2.0 * s - 1.0;
    vec3  near = vec3(-z * s2, s - f.y * s2, s - f.x * s2);
    vec2  vert[3] = vec2[3](b + vec2(s, s), b + vec2(s, 1.0 - s), b + vec2(1.0 - s, s));
    mat2  turn[3];
    vec2  at[3];
    vec4  c[3];
    for (int i = 0; i < 3; ++i) {
        ivec2 cell = (ivec2(vert[i]) + ivec2(17 * k, 31 * k)) & 63;
        float a    = lyHash8(cell, 0) * 6.2831853;
        turn[i]    = mat2(cos(a), sin(a), -sin(a), cos(a));
        vec2 cen   = vec2(vert[i].x + 0.5 * vert[i].y, 0.8660254 * vert[i].y) / kLyHex;
        at[i]      = turn[i] * (uv - cen) + cen + vec2(lyHash8(cell, 1), lyHash8(cell, 2));
        c[i]       = textureGrad(uLayers, vec3(at[i], base), turn[i] * gx, turn[i] * gy);
    }
    vec3 n7 = near * near * near;
    vec3 W  = n7 * n7 * near * (0.4 + 0.6 * vec3(c[0].a, c[1].a, c[2].a));
    W /= max(W.x + W.y + W.z, 1e-6);
    colour = c[0] * W.x + c[1] * W.y + c[2] * W.z;
    vec3 n = vec3(0.0);
    arm    = vec3(0.0);
    for (int i = 0; i < 3; ++i) {
        if (W[i] < 0.001) continue;
        arm += W[i] * textureGrad(uLayers, vec3(at[i], base + 1.0), turn[i] * gx, turn[i] * gy).rgb;
        vec3 ni = vec3(0.0, 0.0, 1.0);
        if (normals) {
            ni    = textureGrad(uLayerNormals, vec3(at[i], float(k)), turn[i] * gx, turn[i] * gy).rgb * 2.0 - 1.0;
            if (uLayersAll.w > 0.5) ni.z = sqrt(max(1.0 - dot(ni.xy, ni.xy), 0.0));
            ni.xy = transpose(turn[i]) * ni.xy;  // (read turned: its slopes turned back)
        }
        n += W[i] * ni;
    }
    tn = normalize(n);
    colour.rgb *= mix(0.92, 1.08, lyNoise(world * 0.05 + float(k) * 3.1).b);
}

// Layer k at p: its colour (alpha: relief 0..1), the world normal its map gives, its ARM. gx, gy:
// p's change across a pixel.
LayerRead lyRead(int k, vec3 p, vec3 n, vec3 gx, vec3 gy, bool normals) {
    LayerRead r;
    float s     = uLayerLook[k].x;
    bool  three = mod(floor(uLayerLook[k].w / 2.0), 2.0) > 0.5;
    vec4  c;
    vec3  tn, arm;
    if (!three) {
        // Seen from above: u along x, v along z.
        lyFetch(k, p.xz * s, gx.xz * s, gy.xz * s, p.xz, normals, c, tn, arm);
        r.colour = c;
        r.normal = lyNormalOn(tn, n, vec3(1.0, 0.0, 0.0), vec3(0.0, 0.0, 1.0));
        r.arm    = arm;
        return r;
    }
    // Three ways: from above, along x and along z, as much as the surface faces each.
    vec3 w = pow(abs(n), vec3(4.0));
    w     /= max(w.x + w.y + w.z, 1e-4);
    r.colour = vec4(0.0), r.normal = vec3(0.0), r.arm = vec3(0.0);
    if (w.y > 0.02) {
        lyFetch(k, p.xz * s, gx.xz * s, gy.xz * s, p.xz, normals, c, tn, arm);
        r.colour += c * w.y, r.arm += arm * w.y;
        r.normal += lyNormalOn(tn, n, vec3(1.0, 0.0, 0.0), vec3(0.0, 0.0, sign(n.y))) * w.y;
    }
    if (w.x > 0.02) {
        lyFetch(k, p.zy * s, gx.zy * s, gy.zy * s, p.zy, normals, c, tn, arm);
        r.colour += c * w.x, r.arm += arm * w.x;
        r.normal += lyNormalOn(tn, n, vec3(0.0, 0.0, -sign(n.x)), vec3(0.0, 1.0, 0.0)) * w.x;
    }
    if (w.z > 0.02) {
        lyFetch(k, p.xy * s, gx.xy * s, gy.xy * s, p.xy, normals, c, tn, arm);
        r.colour += c * w.z, r.arm += arm * w.z;
        r.normal += lyNormalOn(tn, n, vec3(sign(n.z), 0.0, 0.0), vec3(0.0, 1.0, 0.0)) * w.z;
    }
    r.normal = normalize(r.normal);
    return r;
}

// Its share by rule at p (0..1): inside its bands, the edges going over `soft`, moved by noise up
// to `noise` x 3 of their width (so they wander, and stay put inside the band). Far from an edge
// (further than the noise can move it) no noise is worked out.
float lyShare(int k, vec3 p, vec3 n, vec4 paint, vec4 paint2) {
    vec4  wh    = uLayerWhere[k], sl = uLayerSlope[k];
    float m     = min(min((p.y - wh.x) / wh.z, (wh.y - p.y) / wh.z), min((n.y - sl.x) / sl.z, (sl.y - n.y) / sl.z));
    float reach = sl.w * 3.0;
    float s;
    if (m <= -0.5 - reach) s = 0.0;
    else if (m >= 0.5 + reach) s = 1.0;
    else s = smoothstep(-0.5, 0.5, m + reach * (lyNoise(p.xz * uLayerLook[k].y + float(k) * 13.7)[k % 3] * 2.0 - 1.0));
    // Only in patches: where a slower noise is under the share it covers.
    float pa = uLayerTint[k].w;
    if (pa < 0.999 && s > 0.0) s *= smoothstep(-0.07, 0.07, pa - lyNoise(p.xz * uLayerLook[k].y * 0.5 + float(k) * 5.13 + 41.0)[(k + 1) % 3]);
    // Painted: only where the paint has it, its edge wandering as the rules' do.
    int pc = int(uLayerPaint[k].x);
    if (pc >= 0 && s > 0.0) {
        float ch     = pc < 4 ? paint[pc] : paint2[pc - 4];
        float v      = uLayerPaint[k].z > 0.5 ? 1.0 - ch : ch;
        float wander = reach * (lyNoise(p.xz * uLayerLook[k].y + float(k) * 13.7)[k % 3] * 2.0 - 1.0);
        s *= smoothstep(-0.5, 0.5, (v - uLayerPaint[k].w) / uLayerPaint[k].y + wander);
    }
    return max(s, wh.w);
}

const vec3 kLayerDebug[8] = vec3[8](vec3(0.85, 0.75, 0.45), vec3(0.35, 0.30, 0.22), vec3(0.20, 0.55, 0.20), vec3(0.55, 0.55, 0.58),
                                    vec3(0.80, 0.30, 0.25), vec3(0.25, 0.45, 0.85), vec3(0.85, 0.55, 0.85), vec3(0.95, 0.95, 0.35));

// The surface at p (n: the mesh's own normal): its normal, base colour, roughness, occlusion.
// (Called where the whole draw takes the same path: its derivatives are taken here, once.)
void layeredSurface(vec3 p, vec3 n, out vec3 normal, out vec3 base, out float rough, out float ao) {
    int   L       = clamp(uLayerCount, 0, 8);
    float d       = max(uLayersAll.x, 0.01);
    vec3  gx      = dFdx(p), gy = dFdy(p);
    // Far off a normal map's relief is finer than a pixel: the mesh's normal, not a sparkle.
    float far     = smoothstep(0.15, 1.2, max(length(abs(gx) + abs(gy)), 1e-4));
    bool  normals = far < 0.99;
    // The paint at p, read once for all the layers it paints.
    vec4 paint = vec4(0.0), paint2 = vec4(0.0);
    {
        vec2 uv = (p.xz - uLayersPaint.xy) * uLayersPaint.zw;
        if (uLayersPaint.z > 0.0 && uv.x >= 0.0 && uv.y >= 0.0 && uv.x <= 1.0 && uv.y <= 1.0) {
            paint = textureLod(uLayers, vec3(uv, float(uLayerCount * 2 + 1)), 0.0);
            if (uLayersAll.z > 0.5) paint2 = textureLod(uLayers, vec3(uv, float(uLayerCount * 2 + 2)), 0.0);
        }
    }
    // The topmost layer that is all there: nothing under it is seen. (The shares worked out on
    // the way down are kept for the way up.)
    float shares[8];
    int   first = 0;
    for (int k = L - 1; k > 0; --k) {
        shares[k] = lyShare(k, p, n, paint, paint2);
        if (shares[k] >= 0.999) {
            first = k;
            break;
        }
    }
    // Laid in order from there: each over what is there by its share, its relief deciding which
    // parts of it come first.
    vec4 col = vec4(0.5);
    vec3  nrm = n, arm = vec3(1.0, 0.9, 0.0), dbg = vec3(0.0);
    int   alone = int(uLayersAll.y) - 2;  // the one layer whose showing is drawn (-1 and less: none)
    float shows = 0.0;
    for (int k = first; k < L; ++k) {
        float share = k == first ? 1.0 : shares[k];
        if (share <= 0.001) continue;
        LayerRead r  = lyRead(k, p, n, gx, gy, normals);
        bool  hollow = mod(uLayerLook[k].w, 2.0) > 0.5;
        float relief = hollow ? 1.0 - col.a : r.colour.a;
        float t      = mix(-d, 1.0 + d, 1.0 - share);
        float c      = k == first ? 1.0 : smoothstep(t - d, t + d, relief);
        col = mix(col, vec4(r.colour.rgb * uLayerTint[k].rgb, r.colour.a), c);
        nrm = normalize(mix(nrm, r.normal, c));
        arm = mix(arm, vec3(r.arm.r, r.arm.g * uLayerLook[k].z, r.arm.b), c);
        dbg = mix(dbg, kLayerDebug[k], c);
        shows = k == alone ? c : shows * (1.0 - c);
    }
    base = pow(max(col.rgb, vec3(0.0)), vec3(2.2));  // sRGB to linear
    // Colour that wanders over tens of metres (no two stretches of ground the same).
    base *= mix(0.86, 1.14, lyNoise(p.xz * 0.021 + 3.7).r);
    rough = clamp(arm.g, 0.04, 1.0);
    ao    = arm.r;
    // Wet below the waves' reach: damp, darker and a little smoother; under the water, below the
    // third value, not wet any more but in water (which does its own darkening). Below the gloss
    // line a film of water on it as well: a sheen that mirrors (only there: everywhere damp, it
    // was a strip of mirror metres wide, and the reflections it traced cost more than the rest).
    if (uLayersWet.x > -1e5) {
        float soft = uLayersWet.y;
        float y    = p.y + 0.4 * soft * (lyNoise(p.xz * 0.6 + 5.1).a * 2.0 - 1.0);
        float wet  = (1.0 - smoothstep(uLayersWet.x - soft, uLayersWet.x + soft, y)) * smoothstep(uLayersWet.z - soft, uLayersWet.z + soft, y);
        float under = 1.0 - smoothstep(uLayersWet.z - soft, uLayersWet.z + soft, y);
        float film  = wet * (1.0 - under) * (1.0 - smoothstep(uLayersWet.w - 0.5 * soft, uLayersWet.w + 0.5 * soft, y));
        base *= mix(1.0, mix(0.8, 0.55, rough), wet);
        // Damp is smoother but not a mirror (above 0.45 no reflection is traced), and in the water
        // the ground mirrors nothing (sand against water turns back almost no light): only the
        // film does.
        rough = mix(rough, max(0.65 * rough, 0.5), wet);
        rough = mix(rough, max(rough, 0.7), under);
        rough = mix(rough, 0.3, film);
        // The water lies in its hollows: the relief shallower when damp, all but gone under the film.
        far = max(far, max(0.35 * wet, 0.85 * film));
    }
    normal = normalize(mix(nrm, n, far));
    if (uLayersAll.y > 0.5) {
        base   = alone >= 0 ? vec3(shows) : dbg;
        rough  = 0.9;
        ao     = 1.0;
        normal = n;
    }
}

#endif
