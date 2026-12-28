#version 430 core

// The layout of the meshes that come here: the scene's submissions, which are drawn by
// model.vert (position 0, normal 1, texture coordinate 2). (This read a colour at 1 and the
// normal at 2, the layout of the instanced primitives, which have a shader of their own: every
// normal written to the G-buffer was a texture coordinate, and the ambient occlusion worked out
// from them was wrong everywhere.)
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec2 a_TexCoord;
#ifdef SE_SOLID
layout(location = 3) in vec3 a_Tangent;
layout(location = 4) in vec3 a_Bitangent;
#endif
layout(location = 10) in mat4 a_Instance;  // SceneRenderer::SubmitBatch's copy (model.vert)

// A kept surface (SE_MATERIAL, KeptSurfaces.cpp) hands on only what differs within its batch: with triangles
// smaller than a pixel, every number handed on costs more than the pixels do. SE_SOLID, with it: a large surface's
// own, which has tangents.
out vec3 v_WorldPos;
out vec3 v_Normal;
out vec2 v_TexCoord;
#ifdef SE_MATERIAL
vec3 v_Color, v_Moved;
#else
out vec3 v_Color;
out vec3 v_Moved;  // since the last frame
#endif
#if defined(SE_MATERIAL) && !defined(SE_CARD)
vec2  v_Atlas2;
float v_Share2;
#else
out vec2 v_Atlas2;        // an impostor: the next picture's place
flat out float v_Share2;  // ... and its share (model.vert)
#endif
#ifdef SE_SOLID
out mat3 v_TBN;  // zero where the mesh has no tangents
#ifdef SE_CLUSTERS
flat out vec3 v_ClusterTint;  // the material's own (model.vert's v_Tint)
#endif
#endif

uniform mat4 uModel;
uniform int   uInstanced;
uniform float uLodFade;
#if defined(SE_MATERIAL) && !defined(SE_CUTOUT)
float v_LodFade;
#else
flat out float v_LodFade;
#endif
uniform mat4 uView;
uniform mat4 uProj;
uniform float uShadingTime;  // s
// Where the surface was last frame, for v_Moved: uMoved 1: at uWasModel (0: where it is). The wind's sway then.
uniform mat4  uWasModel;
uniform int   uMoved;
uniform float uWasShadingTime;
#ifdef SE_MATERIAL  // (the clusters' surfaces alone, laid where their depth already is: neither is read)
#define SE_CLUSTER_TINT
#else
#define SE_CLUSTER_MOTION
#define SE_CLUSTER_SURFACE
#endif

// The water's surface laid into the depth (SceneRenderer::WriteWaterDepth) as its swells moved it.
#define OW_VERTEX
#include "../include/ocean_waves.glsl"
#include "../include/impostor.glsl"
#ifdef SE_CLUSTERS  // (SceneRenderer::ShaderFor: the variant cluster lists are drawn with)
#include "../include/cluster_fetch.glsl"
#ifdef SE_CLUSTER_SURFACE
flat out vec4 v_SurfaceBase, v_SurfaceGlow;  // (SeClusterSurface)
#endif
#endif
uniform int uShading;  // 5: an impostor's card (model.vert)
vec3 windSway(vec3 at, vec2 tc, float time) {
    float w  = tc.x * tc.x;
    float ph = dot(at.xz, vec2(0.11, 0.07)) + fract(tc.y) * 6.2831;
    float s  = 0.65 + 0.35 * sin(time * 1.3 + ph) + 0.15 * sin(time * 3.1 + ph * 2.3);
    return vec3(0.85 * 0.22, -0.05, 0.35 * 0.22) * (w * s);
}
invariant gl_Position;  // (model.vert's: the scene pass shades what this laid into the depth)

void main() {
    mat4  model = uModel;
    vec3  inPosition = a_Position, inNormal = a_Normal, inTangent, inBitangent;
    vec2  inTexCoord = a_TexCoord;
    float view  = 0.0;
    float share = 0.0;  // an impostor's next picture's share (model.vert)
    v_LodFade   = uLodFade;
    v_Moved     = vec3(0.0);
#ifdef SE_SOLID
    v_TBN     = mat3(0.0);
    inTangent = a_Tangent, inBitangent = a_Bitangent;
#endif
    if (uInstanced == 1) {
        model       = a_Instance;
        v_LodFade   = model[0][3];
        view        = model[1][3];
        share       = model[2][3];
        model[0][3] = 0.0, model[1][3] = 0.0, model[2][3] = 0.0;
    }
    // Cluster geometry (model.vert's).
#ifdef SE_CLUSTERS
    if (uClusters >= 1 && !seClusterFetch(model, inPosition, inNormal, inTexCoord, inTangent, inBitangent)) {
        gl_Position = seClusterNowhere();
        return;
    }
#endif
    v_Atlas2 = vec2(0.0);
    v_Share2 = 0.0;
#if !defined(SE_MATERIAL) || defined(SE_CARD)
    if (uShading == 5) {
        vec3 world, right, toEye;
        vec2 atlas;
        seImpostorCard(model, view, inPosition.xy, inTexCoord, inverse(uView)[3].xyz, world, atlas, right, toEye);
        v_WorldPos  = world;
        v_Normal    = toEye;  // (the card's: its picture's normals are the scene pass's)
        v_Color     = vec3(1.0);
        v_TexCoord  = atlas;
        v_Atlas2    = seImpostorNext(view, inTexCoord);
        v_Share2    = share;
        gl_Position = uProj * uView * vec4(world, 1.0);
        return;
    }
#endif
    vec4 worldPos = model * vec4(inPosition, 1.0);
    if (uMoved == 1) v_Moved = worldPos.xyz - (uWasModel * vec4(inPosition, 1.0)).xyz;
#if defined(SE_CLUSTERS) && defined(SE_SOLID)
    v_ClusterTint = seClusterTint;
#elif defined(SE_CLUSTERS) && !defined(SE_MATERIAL)
    if (uClusters >= 1) v_Moved = seClusterMoved(worldPos.xyz);
    if (uClusterSurface == 1) v_SurfaceBase = seClusterSurface.base, v_SurfaceGlow = seClusterSurface.glow;
#endif
#ifndef SE_MATERIAL  // (a kept surface is neither foliage nor water)
    if (uShading == 3) {  // foliage in the wind, as model.vert moves it (the scene pass reuses this depth)
        float w  = inTexCoord.x * inTexCoord.x;
        float ph = dot(worldPos.xz, vec2(0.11, 0.07)) + fract(inTexCoord.y) * 6.2831;
        float s  = 0.65 + 0.35 * sin(uShadingTime * 1.3 + ph) + 0.15 * sin(uShadingTime * 3.1 + ph * 2.3);
        v_Moved  = windSway(worldPos.xyz, inTexCoord, uShadingTime) - windSway(worldPos.xyz, inTexCoord, uWasShadingTime);
        worldPos.xz += vec2(0.85, 0.35) * (0.22 * w * s);
        worldPos.y  -= 0.05 * w * s;
    }
    if (uWaveCount > 0) {
        vec2 rest = clamp(worldPos.xz, uWaveBounds.xy, uWaveBounds.zw);
        worldPos  = vec4(owSwellPoint(rest, uShadingTime, owSwellShoal(rest), inTexCoord.x), 1.0);
    }
#endif
    v_WorldPos = worldPos.xyz;

#ifdef SE_MATERIAL
    // (The inverse's transpose but for a scale: a mirrored copy's sign alone is needed of it.)
    vec3 across = cross(model[1].xyz, model[2].xyz);
    mat3 turned = mat3(across, cross(model[2].xyz, model[0].xyz), cross(model[0].xyz, model[1].xyz));
    if (dot(across, model[0].xyz) < 0.0) turned = -turned;
    v_Normal = normalize(turned * inNormal);
#else
    mat3 normalMatrix = transpose(inverse(mat3(model)));
    v_Normal = normalize(normalMatrix * inNormal);
#endif
#ifdef SE_SOLID
    if (dot(inTangent, inTangent) > 0.0) v_TBN = mat3(normalize(turned * inTangent), normalize(turned * inBitangent), v_Normal);
#endif

    v_Color = vec3(1.0);
    v_TexCoord = inTexCoord;

    gl_Position = uProj * uView * worldPos;
}