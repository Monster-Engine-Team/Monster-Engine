#version 430 core

layout(location = 0) out vec4 gPosition;
layout(location = 1) out vec4 gNormal;
layout(location = 2) out vec4 gAlbedo;
layout(location = 3) out vec4 gEmissive;
layout(location = 4) out vec4 gMoved;  // how far the surface went since the last frame (m, world space)

in vec3 v_WorldPos;
in vec3 v_Normal;
#ifdef SE_MATERIAL
const vec3 v_Color = vec3(1.0), v_Moved = vec3(0.0);  // (gbuffer.vert: a batch's copies stand still)
#else
in vec3 v_Color;
in vec3 v_Moved;
#endif
in vec2 v_TexCoord;

uniform vec3 uEmissiveColor;
uniform float uEmissiveFactor;
uniform vec3  uBaseColor;  // the surface's own colour (linear; white where a texture gives it)
uniform float uBaked;      // 1: its bounced light is baked (BakedLight.h): not taken again from the screen (bounce.frag)
uniform float uRoughness;  // 1 where a map has it
uniform float uMirror;     // how much of a mirror it is (a smooth metal: 1): what it shows depends on where it is seen from

#if defined(SE_CLUSTERS) && !defined(SE_MATERIAL)
uniform int uClusterSurface;  // 1: one draw of many materials, each one's own handed on by gbuffer.vert
flat in vec4 v_SurfaceBase, v_SurfaceGlow;
#endif

#ifdef SE_MATERIAL
// The surface kept whole, lit once a pixel after (packed_surface.glsl; model.frag's SE_RESOLVE).
layout(location = 5) out uvec4 gSurface;
#ifdef SE_CARD  // an impostor's: its frame is told by the way it faces (of the others, SE_SOLID's alone have tangents)
in vec2 v_Atlas2;
flat in float v_Share2;
#define v_TBN mat3(v_Normal.z, 0.0, -v_Normal.x, 0.0, 1.0, 0.0, v_Normal)
#else
const vec2  v_Atlas2 = vec2(0.0);
const float v_Share2 = 0.0;
#ifdef SE_SOLID
in mat3 v_TBN;
#else
#define v_TBN mat3(0.0)
#endif
#endif
uniform vec3  uTintCut;
uniform float uTranslucency;
uniform float uRareSurface;  // its line in model.frag's uRareSurfaces
#define v_FragPos v_WorldPos
#if defined(SE_CLUSTERS) && defined(SE_SOLID)
flat in vec3 v_ClusterTint;
#define v_Tint v_ClusterTint
#else
#define v_Tint (vec3(1.0) - uTintCut)
#endif
#include "../include/pbr_types.glsl"
#include "../include/pbr_common.glsl"
#include "../include/surface_maps.glsl"
#include "../include/packed_surface.glsl"
#endif

#ifdef SE_CUTOUT
// The same holes as the scene pass cuts (model.frag's SE_CUTOUT), and the back face's own normal.
#ifndef SE_MATERIAL
uniform sampler2D uAlbedoMap;
#endif
uniform float uAlphaCutoff;
flat in float v_LodFade;  // uLodFade, or a batch's copy's own (gbuffer.vert)
uniform int   uTwoSided;
float seDither(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }
#ifndef SE_MATERIAL
in vec2 v_Atlas2;        // an impostor's two pictures blended (model.frag's seMap)
flat in float v_Share2;
#endif
float seAlpha() {
    float a = texture(uAlbedoMap, v_TexCoord).a;
    return v_Share2 > 0.0 ? mix(a, texture(uAlbedoMap, v_Atlas2).a, v_Share2) : a;
}
#endif

void main() {
#ifdef SE_CUTOUT
    if (v_LodFade != 0.0) {
        float d = seDither(gl_FragCoord.xy);
        if (v_LodFade > 0.0 ? d >= v_LodFade : d < -v_LodFade) discard;
    }
    if (uAlphaCutoff > 0.0 && seAlpha() < uAlphaCutoff) discard;
#endif
    vec3 n = normalize(v_Normal);
#ifdef SE_CUTOUT
    if (uTwoSided == 1 && !gl_FrontFacing) n = -n;
#endif
    vec3  base   = uBaseColor, glowColour = uEmissiveColor;
    float mirror = uMirror, baked = uBaked, rough = uRoughness;
#if defined(SE_CLUSTERS) && !defined(SE_MATERIAL)
    if (uClusterSurface == 1) base = v_SurfaceBase.rgb, mirror = v_SurfaceBase.a, glowColour = v_SurfaceGlow.rgb, baked = step(1.5, v_SurfaceGlow.a), rough = v_SurfaceGlow.a - 2.0 * baked;
#endif
    gPosition = vec4(v_WorldPos, 1.0);
    // w: 1, and over 1 by how much of a mirror the surface is (scene_light.glsl's reflections of
    // the screen do not take a mirror's colour on the screen for what it shows another way).
    gNormal = vec4(n, 1.0 + mirror);
    // A surface that gives light of its own (a lamp's tube, a screen) counts as baked too: its
    // light is in the bake or comes from the lamp it stands for. Taken from the screen as well,
    // it would be counted twice, and a few rays finding so small and bright a thing leave specks.
    vec3  glow = glowColour * uEmissiveFactor;
    float lamp = step(0.25, max(glow.r, max(glow.g, glow.b)));
    gAlbedo = vec4(v_Color * base, 1.0 - max(baked, lamp));
    gEmissive = vec4(glow, 1.0);
    gMoved = vec4(v_Moved, rough);  // a: how rough it is (1 where not known)
#ifdef SE_MATERIAL
    MaterialInputs m = initMaterialInputs();
    surfaceFromMaps(m);
    vec3 along = vec3(0.0), up = vec3(0.0), bent = normalize(v_Normal);
    if (uHasNormal == 1) bent = mappedNormal(along, up);
    float through = 0.0;
#ifdef SE_CUTOUT
    if (uTwoSided == 1 && !gl_FrontFacing) bent = -bent;
    through = uTranslucency;
#endif
    m.roughness = specularAntiAliasing(m.roughness, bent);
    gSurface    = packSurface(m, bent, through, uRareSurface, gl_FragCoord.z);
#endif
}
