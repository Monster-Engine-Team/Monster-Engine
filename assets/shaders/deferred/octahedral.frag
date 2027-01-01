#version 430 core
// What an octahedral impostor's card shows: the three pictures nearest the eye's direction, each read where the eye's ray meets
// the relief it holds, blended. Written as a surface kept whole (packed_surface.glsl), at its own depth, not the card's.
// SE_SHADOW: the depth alone.
layout(depth_greater) out float gl_FragDepth;
in vec3      v_World;
in vec3      v_At;
flat in vec3 v_Eye;
flat in vec3 v_EyeWorld;
flat in vec3 v_Shares;
flat in vec3 v_Cells;
flat in vec3 v_Right[3];
flat in vec3 v_Up[3];
flat in float v_Share;
flat in float v_Simple;
flat in mat3 v_Turn;

uniform sampler2D uAlbedoMap;  // colour, and how much of the texel is covered
uniform sampler2D uNormalMap;  // the model's normal, and how near the camera: 1 nearest, 0.5 at the center
uniform float     uAlphaCutoff;
#include "../include/octahedral.glsl"

#ifdef SE_SHADOW
uniform mat4 uLightSpaceMatrix;
#else
layout(location = 0) out vec4 gPosition;
layout(location = 1) out vec4 gNormal;
layout(location = 2) out vec4 gAlbedo;
layout(location = 3) out vec4 gEmissive;
layout(location = 4) out vec4 gMoved;
layout(location = 5) out uvec4 gSurface;
uniform mat4  uView;
uniform mat4  uProj;
uniform vec3  uTintCut;
uniform float uTranslucency;
uniform float uRoughnessFactor;
uniform float uSpecularLoss;
#include "../include/pbr_types.glsl"
#include "../include/pbr_common.glsl"
#include "../include/specular_aa.glsl"
#include "../include/packed_surface.glsl"
#endif

struct Seen {
    vec3  light, normal;
    float covered, along;  // along: past the card, in lengths of the ray up to it
};

// Where the ray meets the plane `height` metres in front of view `i`'s middle: how far along, and the picture's coordinate.
vec2 onPicture(int i, vec3 ray, float height, out float along) {
    vec3 toEye = cross(v_Right[i], v_Up[i]);
    along      = (height - dot(v_At, toEye)) / dot(ray, toEye);
    vec3 p     = v_At + ray * along;
    return vec2(dot(p, v_Right[i]), dot(p, v_Up[i])) / uOctaPlace.w * 0.5 + 0.5;
}

// The relief of the texel itself, never blended with the one beside it: half way between a leaf and what is behind it there is
// nothing. `level`: the atlas's, as far down as its pictures do not mix.
float reliefAt(vec2 at, int level) {
    ivec2 size = textureSize(uNormalMap, level);
    return texelFetch(uNormalMap, clamp(ivec2(at * vec2(size)), ivec2(0), size - 1), level).a - 0.5;
}

int levelOf(vec2 dx, vec2 dy) {
    const float kSmallestPicture = 8.0;  // pixels (ImpostorCard's)
    float pixels = float(textureSize(uNormalMap, 0).x);
    float level  = log2(max(max(length(dx), length(dy)) * pixels, 1.0));
    return int(min(level, max(log2(pixels / uOctaGrid.x / kSmallestPicture), 0.0)));
}

// `dx`, `dy`: the flat picture's, as the relief's own jump at every leaf.
void addView(int i, float share, vec3 ray, vec2 dx, vec2 dy, inout Seen sum) {
    float side = uOctaGrid.x, along;
    vec2  cell = vec2(mod(v_Cells[i], side), floor(v_Cells[i] / side + 1e-3));
    vec2  uv   = onPicture(i, ray, 0.0, along);
    if (share <= 0.0) return;
    float scale = 2.0 * uOctaPlace.w * uOctaHow.y, height = 0.0, missed = 0.0;
    int   level = levelOf(dx, dy);
    for (int k = 0; k < int(uOctaFine.y); ++k) {
        height = reliefAt((cell + clamp(uv, 0.0, 0.9999)) / side, level) * scale;
        uv     = onPicture(i, ray, height, along);
    }
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return;
    vec2  at      = (cell + uv) / side;
    vec4  colour  = textureGrad(uAlbedoMap, at, dx, dy);
    vec4  relief  = textureGrad(uNormalMap, at, dx, dy);
    // What the ray came to is not there: a leaf or a piece of bark off its place, seen past what hides it.
    if (uOctaFine.y > 0.0) missed = abs(reliefAt(at, level) * scale - height);
    float covered = colour.a * share * (1.0 - smoothstep(uOctaFine.z, 2.0 * uOctaFine.z, missed));
    sum.covered  += covered;
    sum.along    += along * covered;
#ifndef SE_SHADOW
    sum.light    += sRGBToLinear(colour.rgb) * covered;
    sum.normal   += (relief.xyz * 2.0 - 1.0) * covered;
#endif
}

// What one picture knows of the ray: where it meets something the picture saw, and from where on the ray runs behind what it saw,
// where the picture knows nothing. kNever: not at all.
const float kNever = 1e9;
struct Trace {
    float hit, hidden;
    vec2  uv;      // the hit's, in its own picture
    float within;  // the middle of the first stretch hidden for uOctaFill metres or more
    vec2  over;    // ... and where the picture has what hides it
};

// The ray followed through picture `i` from the front of the model's sphere to its back, a texel a step.
Trace traceView(int i, vec3 ray, int level) {
    const int kMostSteps = 64;
    Trace t      = Trace(kNever, kNever, vec2(0.0), kNever, vec2(0.0));
    float began  = -1.0;  // the hidden stretch the ray is in: where it started, as a share of the way; -1: in none
    float side   = uOctaGrid.x, radius = uOctaHow.w, scale = 2.0 * uOctaPlace.w, from, to;
    vec2  cell   = vec2(mod(v_Cells[i], side), floor(v_Cells[i] / side + 1e-3));
    vec2  first  = onPicture(i, ray, radius, from), last = onPicture(i, ray, -radius, to);
    float texels = float(textureSize(uNormalMap, level).x) / side;
    int   steps  = clamp(int(ceil(length(last - first) * texels)), 1, kMostSteps);
    float deep   = 2.0 * radius / float(steps), slack = scale / texels;  // (a texel's own slope: as deep as it is wide)
    for (int k = 0; k < steps; ++k) {
        float middle = (float(k) + 0.5) / float(steps);
        vec2  uv     = mix(first, last, middle);
        if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0)))) continue;
        ivec2 at = ivec2((cell + uv) * texels);
        if (texelFetch(uAlbedoMap, at, level).a < uAlphaCutoff) {
            began = -1.0;
            continue;
        }
        float ahead = (texelFetch(uNormalMap, at, level).a - 0.5) * scale - mix(radius, -radius, middle);
        if (abs(ahead) <= 0.5 * deep + slack) {
            float along;
            t.uv  = onPicture(i, ray, mix(radius, -radius, middle) + ahead, along);
            t.hit = along;
            return t;
        }
        if (ahead <= 0.0) {
            began = -1.0;
            continue;
        }
        t.hidden = min(t.hidden, mix(from, to, middle));
        if (began < 0.0) began = middle;
        if (t.within >= kNever && (middle - began) * 2.0 * radius >= uOctaFill) t.within = mix(from, to, 0.5 * (began + middle)), t.over = uv;
    }
    return t;
}

// What picture `i` has at `uv`, added with `weight`, `along` the ray.
void addSeen(int i, vec2 uv, float along, float weight, vec2 dx, vec2 dy, inout Seen sum) {
    float side    = uOctaGrid.x;
    vec2  cell    = vec2(mod(v_Cells[i], side), floor(v_Cells[i] / side + 1e-3));
    vec2  at      = (cell + clamp(uv, 0.0, 0.9999)) / side;
    vec4  colour  = textureGrad(uAlbedoMap, at, dx, dy);
    float covered = max(colour.a, 0.02) * weight;
    sum.covered += covered, sum.along += along * covered;
#ifndef SE_SHADOW
    sum.light  += sRGBToLinear(colour.rgb) * covered;
    sum.normal += (textureGrad(uNormalMap, at, dx, dy).xyz * 2.0 - 1.0) * covered;
#endif
}

// Where no picture met anything: the inside of the crown, which none of them could see, if the ray was hidden long enough from
// more of them, by their share, than not. One that saw the whole ray free settles it: behind a trunk there is nothing.
void addInside(Trace t[3], vec2 dx[3], vec2 dy[3], inout Seen sum) {
    float with = 0.0, against = 0.0;
    for (int i = 0; i < 3; ++i) {
        if (t[i].hit >= kNever && t[i].hidden >= kNever) return;
        if (t[i].within < kNever) with += v_Shares[i];
        else against += v_Shares[i];
    }
    if (with <= against) return;
    for (int i = 0; i < 3; ++i)
        if (t[i].within < kNever) addSeen(i, t[i].over, t[i].within, v_Shares[i] / (with * uAlphaCutoff), dx[i], dy[i], sum);
}

// The nearest thing on the ray that the pictures agree on. At each place one of them met something the others vote by their share:
// for it if they met it too, against it if they saw past it, not at all if something hid it from them. Only what agrees is
// blended, so no leaf is mixed with another or with the sky behind it.
void addTraced(vec3 ray, vec2 dx[3], vec2 dy[3], inout Seen sum) {
    Trace t[3];
    float tolerance = 3.0 * uOctaHow.z / length(ray);  // (two texels are 4/3 of the shadow's push)
    for (int i = 0; i < 3; ++i) t[i] = v_Shares[i] > 0.01 ? traceView(i, ray, levelOf(dx[i], dy[i])) : Trace(kNever, 0.0, vec2(0.0), kNever, vec2(0.0));
    float after = -kNever;
    for (int turn = 0; turn < 3; ++turn) {
        float here = kNever;
        for (int i = 0; i < 3; ++i)
            if (t[i].hit > after) here = min(here, t[i].hit);
        if (here >= kNever) break;
        float with = 0.0, against = 0.0;
        for (int i = 0; i < 3; ++i) {
            if (abs(t[i].hit - here) <= tolerance) with += v_Shares[i];
            else if (t[i].hit > here && t[i].hidden > here) against += v_Shares[i];
        }
        after = here;
        if (with < against) continue;
        for (int i = 0; i < 3; ++i) {
            if (abs(t[i].hit - here) <= tolerance) addSeen(i, t[i].uv, t[i].hit, v_Shares[i] / with, dx[i], dy[i], sum);
        }
        return;
    }
    addInside(t, dx, dy, sum);
}

// From 0 to 1, another in each pixel and frame.
float pattern() {
#ifdef SE_SHADOW
    vec2 at = gl_FragCoord.xy;
#else
    vec2 at = gl_FragCoord.xy + 5.588238 * floor(64.0 * fract(uProj[2].xy * 7919.0));  // (the projection's jitter tells the frames apart)
#endif
    return fract(52.9829189 * fract(dot(at, vec2(0.06711056, 0.00583715))));
}

// How much each picture counts here. Picked: one alone, as often as its share is large, so that no leaf of one is ever mixed
// with what another has in its place.
vec3 sharesHere() {
#ifdef SE_SHADOW
    // (A shadow from so far off: the nearest picture is enough, and a third of the work.)
    if (uOctaHow.x > 3.5) return vec3(equal(ivec3(0, 1, 2), ivec3(v_Shares.x >= max(v_Shares.y, v_Shares.z) ? 0 : v_Shares.y >= v_Shares.z ? 1 : 2)));
#endif
    if (uOctaHow.x > 2.5 || uOctaHow.x < 1.5) return v_Shares;
    float at = pattern();
    return at < v_Shares.x ? vec3(1.0, 0.0, 0.0) : at < v_Shares.x + v_Shares.y ? vec3(0.0, 1.0, 0.0) : vec3(0.0, 0.0, 1.0);
}

void main() {
    vec3 ray = v_At - v_Eye;
    vec2 dx[3], dy[3];  // (taken before anything a pixel decides for itself: its neighbours must do the same)
    for (int i = 0; i < 3; ++i) {
        float along;
        vec2  uv = onPicture(i, ray, 0.0, along) * exp2(-uOctaFiner) / uOctaGrid.x;
        dx[i] = dFdx(uv), dy[i] = dFdy(uv);
    }
    float place = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    if (v_Share > 0.0 && place >= v_Share) discard;
    Seen sum = Seen(vec3(0.0), vec3(0.0), 0.0, 0.0);
#ifndef SE_SHADOW
    if (uOctaHow.x > 3.5 && place >= v_Simple) {
        addTraced(ray, dx, dy, sum);
    } else
#endif
    {
        vec3 shares = sharesHere();
        for (int i = 0; i < 3; ++i) addView(i, shares[i], ray, dx[i], dy[i], sum);
    }
    if (sum.covered < max(uOctaFine.x > 0.0 ? mix(uAlphaCutoff, pattern(), uOctaFine.x) : uAlphaCutoff, 0.02)) discard;
    vec3 way   = v_World - v_EyeWorld;
    vec3 world = v_World + way * max(sum.along / sum.covered, 0.0);
#ifdef SE_SHADOW
    world       += normalize(way) * uOctaHow.z;
    vec4 clip    = uLightSpaceMatrix * vec4(world, 1.0);
    gl_FragDepth = max(clip.z / clip.w * 0.5 + 0.5, gl_FragCoord.z);
#else
    vec4 clip    = uProj * (uView * vec4(world, 1.0));
    float depth  = max(clip.z / clip.w * 0.5 + 0.5, gl_FragCoord.z);
    gl_FragDepth = depth;
    vec3 normal  = v_Turn * sum.normal;
    normal       = dot(normal, normal) > 1e-8 ? normalize(normal) : -normalize(way);

    MaterialInputs m   = initMaterialInputs();
    m.baseColor        = vec4(sum.light / sum.covered * (1.0 - uTintCut), 1.0);
    m.metallic         = 0.0;
    m.ambientOcclusion = 1.0;
    m.specularWeight   = 1.0 - uSpecularLoss;
    m.roughness        = specularAntiAliasing(uRoughnessFactor, normal);
    gPosition = vec4(world, 1.0);
    gNormal   = vec4(normal, 1.0);
    gAlbedo   = vec4(m.baseColor.rgb, 1.0);
    gEmissive = vec4(0.0, 0.0, 0.0, 2.0);  // (2: survived a cut-out, as gbuffer.frag's)
    gMoved    = vec4(0.0, 0.0, 0.0, m.roughness);
    gSurface  = packSurface(m, normal, uTranslucency, depth);
#endif
}
