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

void addView(int i, vec3 ray, inout Seen sum) {
    float side = uOctaGrid.x, along;
    vec2  cell = vec2(mod(v_Cells[i], side), floor(v_Cells[i] / side + 1e-3));
    vec2  uv   = onPicture(i, ray, 0.0, along);
    vec2  dx   = dFdx(uv) / side, dy = dFdy(uv) / side;  // (the flat picture's: the relief's jump at every leaf)
    if (v_Shares[i] <= 0.0) return;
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
    float covered = colour.a * v_Shares[i] * (1.0 - smoothstep(uOctaFine.z, 2.0 * uOctaFine.z, missed));
    sum.covered  += covered;
    sum.along    += along * covered;
#ifndef SE_SHADOW
    sum.light    += sRGBToLinear(colour.rgb) * covered;
    sum.normal   += (relief.xyz * 2.0 - 1.0) * covered;
#endif
}

// The cover a pixel needs to be drawn. Three pictures whose leaves do not fall on one another seldom reach a fixed half between
// them, and where they do it is in clumps; each pixel drawn as often as it is covered keeps every picture's leaves.
float coverNeeded() {
    if (uOctaFine.x <= 0.0) return uAlphaCutoff;
#ifdef SE_SHADOW
    vec2 at = gl_FragCoord.xy;
#else
    vec2 at = gl_FragCoord.xy + 5.588238 * floor(64.0 * fract(uProj[2].xy * 7919.0));  // (the projection's jitter tells the frames apart)
#endif
    return mix(uAlphaCutoff, fract(52.9829189 * fract(dot(at, vec2(0.06711056, 0.00583715)))), uOctaFine.x);
}

void main() {
    vec3 ray = v_At - v_Eye;
    Seen sum = Seen(vec3(0.0), vec3(0.0), 0.0, 0.0);
    for (int i = 0; i < 3; ++i) addView(i, ray, sum);
    if (sum.covered < max(coverNeeded(), 0.02)) discard;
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
