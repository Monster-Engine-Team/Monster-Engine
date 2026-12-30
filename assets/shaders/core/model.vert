#version 430 core
#ifdef SE_RESOLVE  // one triangle over the screen: model.frag reads the surfaces from the G-buffer
void main() { gl_Position = vec4(vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2)) * 2.0 - 1.0, 0.0, 1.0); }
#else

// Vertex layout for loaded models (Position, Normal, TexCoord, Tangent, Bitangent)
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec2 a_TexCoord;
layout(location = 3) in vec3 a_Tangent;
layout(location = 4) in vec3 a_Bitangent;
layout(location = 5) in vec2 a_LightUV;   // where the mesh has baked light: its place in the map (negative: none)
#ifdef SE_BAKED  // (a mesh that keeps its baked light at its vertices, a_LightUV -2: BakedLight.h)
layout(location = 6) in vec4 a_BakedLight;
layout(location = 7) in vec4 a_BakedLean0;
layout(location = 8) in vec4 a_BakedLean1;
layout(location = 9) in vec4 a_BakedLean2;
out vec4 v_BakedLight;
out vec4 v_BakedLean0;
out vec4 v_BakedLean1;
out vec4 v_BakedLean2;
#endif
// SceneRenderer::SubmitBatch: this copy's transform, its share of the pixels (SubmitFaded's) in [0][3].
layout(location = 10) in mat4 a_Instance;

uniform mat4 uModel;
uniform int   uInstanced;  // 1: drawn as a batch's copies (a_Instance in place of uModel)
uniform float uLodFade;    // (model.frag's SE_CUTOUT: handed on as v_LodFade, a copy's own in a batch)
uniform mat4 uView;
uniform vec3 uEyePos;  // the eye, inverse(uView)[3] (SceneRenderer::BindLightingExtras): once a draw, not a 4x4 inverse a vertex
uniform mat4 uProj;
uniform mat4 uLightSpaceMatrix;
uniform int   uShading;      // 2: water, moved by its swells; 3: foliage (open_world.glsl), moved by the wind
uniform float uShadingTime;  // s
uniform int uHasShadingMap;
uniform vec4 uShadingMapRect;
layout(binding = 21) uniform sampler2D uOwShadingMap;

#define OW_VERTEX
#include "../include/ocean_waves.glsl"
#include "../include/impostor.glsl"
uniform vec3 uTintCut;  // 1 - TextureMaterial::Tint (so a program nobody set it in tints nothing)
#ifdef SE_CLUSTERS  // (SceneRenderer::ShaderFor: the variant cluster lists are drawn with)
#define SE_CLUSTER_TINT
#define SE_CLUSTER_VIEW_PROJ (uProj * uView)
#include "../include/cluster_fetch.glsl"
#endif

out vec3 v_FragPos;
out vec3 v_Normal;
out vec2 v_TexCoord;
out vec3 v_ViewPos;
out vec4 v_LightSpacePos;
out mat3 v_TBN;
out vec2 v_LightUV;
flat out float v_LodFade;
flat out vec3  v_Tint;     // what the colour map is multiplied by
out vec2 v_Atlas2;         // an impostor: the next picture's place, blended in by
flat out float v_Share2;   // its share (0: the one picture alone; under 0: a voxel; impostor.glsl)
flat out uvec4 v_ClusterViz;  // cluster geometry: cluster, triangle, group, level (the debug view; all ones: not a cluster)
// (The same depth as the G-buffer's shader works out: what is cut out is laid into the depth by it
// first and shaded here where it is the nearest, SceneRenderer::SetCutoutDepthPrepass.)
invariant gl_Position;

void main() {
    mat4  model = uModel;
    vec3  inPosition = a_Position, inNormal = a_Normal, inTangent = a_Tangent, inBitangent = a_Bitangent;
    vec2  inTexCoord = a_TexCoord, inLightUV = a_LightUV;
    v_ClusterViz = uvec4(0xFFFFFFFFu);
    float view  = 0.0;  // an impostor's picture (a copy's own: its transform's [1][3])
    float share = 0.0;  // ... and the next one's share ([2][3])
    v_LodFade   = uLodFade;
    v_Tint      = vec3(1.0) - uTintCut;
    if (uInstanced == 1) {
        model       = a_Instance;
        v_LodFade   = model[0][3];
        view        = model[1][3];
        share       = model[2][3];
        model[0][3] = 0.0, model[1][3] = 0.0, model[2][3] = 0.0;
    }
    // Cluster geometry (ClusterRenderer): this vertex read from its buffers, a triangle its
    // cluster does not have folded away.
#ifdef SE_CLUSTERS
    if (uClusters >= 1) {
        if (!seClusterFetch(model, inPosition, inNormal, inTexCoord, inTangent, inBitangent)) {
            gl_Position = seClusterNowhere();
            return;
        }
        inLightUV    = seClusterLightUV();
        v_ClusterViz = seClusterViz;
        v_Tint       = seClusterTint;
    }
#endif

#ifdef SE_BAKED
    v_BakedLight = a_BakedLight, v_BakedLean0 = a_BakedLean0, v_BakedLean1 = a_BakedLean1, v_BakedLean2 = a_BakedLean2;
#endif
    v_Atlas2  = vec2(0.0);
    v_Share2  = 0.0;
#ifdef SE_CLUSTERS
    if (uClusters >= 1 && seClusterVoxels) v_Share2 = -seClusterSpread();
#endif
    v_ViewPos = uEyePos;
    // An impostor: its card turned to the eye, lit by its picture's normals (the card's frame:
    // across, up, towards the eye).
    if (uShading == 5) {
        vec3 world, right, toEye;
        vec2 atlas;
        seImpostorCard(model, view, inPosition.xy, inTexCoord, v_ViewPos, world, atlas, right, toEye);
        v_FragPos       = world;
        v_Normal        = toEye;
        v_TexCoord      = atlas;
        v_Atlas2        = seImpostorNext(view, inTexCoord);
        v_Share2        = share;
        v_LightUV       = vec2(-1.0);
        v_LightSpacePos = uLightSpaceMatrix * vec4(world, 1.0);
        v_TBN           = mat3(right, vec3(0.0, 1.0, 0.0), toEye);
        gl_Position     = uProj * uView * vec4(world, 1.0);
        return;
    }
    vec4 worldPosition = model * vec4(inPosition, 1.0);
    if (uShading == 3) {
        // Foliage sways, the more the further out from its root (uv.x), each plant in its own time
        // (the fractional part of uv.y is its own shade, here its own phase).
        float w  = inTexCoord.x * inTexCoord.x;
        float ph = dot(worldPosition.xz, vec2(0.11, 0.07)) + fract(inTexCoord.y) * 6.2831;
        float s  = 0.65 + 0.35 * sin(uShadingTime * 1.3 + ph) + 0.15 * sin(uShadingTime * 3.1 + ph * 2.3);
        worldPosition.xz += vec2(0.85, 0.35) * (0.22 * w * s);
        worldPosition.y  -= 0.05 * w * s;
    }
    // Water with swells (OceanSurface): each point goes where its water is now. The shading is
    // handed where the water is at rest (its texture coordinate) and how much of the waves' height
    // the depth there lets through (the light map's, which water has none of).
    vec2 rest  = worldPosition.xz;
    float shoal = 1.0;
    bool swell = uShading == 2 && uWaveCount > 0;
    if (swell) {
        rest          = clamp(worldPosition.xz, uWaveBounds.xy, uWaveBounds.zw);
        shoal         = owSwellShoal(rest);
        worldPosition = vec4(owSwellPoint(rest, uShadingTime, shoal, inTexCoord.x), 1.0);
    } else if (uShading == 2 && uShadingParams[4].x > 0.5 && uHasShadingMap == 1) {
        vec2 halfCell = 0.5 / (vec2(textureSize(uOwShadingMap, 0)) * uShadingMapRect.zw);
        vec2 wet = clamp(rest, uShadingParams[5].xy + halfCell, uShadingParams[5].zw - halfCell);
        vec2 uv = (wet - uShadingMapRect.xy) * uShadingMapRect.zw;
        vec2 edge = min(uv, 1.0 - uv);
        worldPosition.y += textureLod(uOwShadingMap, uv, 0.0).r * smoothstep(0.0, 0.04, min(edge.x, edge.y));
    }
    v_FragPos = worldPosition.xyz;
    
    // Normal matrix for proper normal transformation
    mat3 normalMatrix = transpose(inverse(mat3(model)));
    v_Normal = normalize(normalMatrix * inNormal);
    
    v_TexCoord = swell ? rest : inTexCoord;
    v_LightUV  = swell ? vec2(shoal, 0.0) : inLightUV;
    v_LightSpacePos = uLightSpaceMatrix * worldPosition;
    
    // TBN matrix for normal mapping
    vec3 T = normalize(normalMatrix * inTangent);
    vec3 B = normalize(normalMatrix * inBitangent);
    vec3 N = v_Normal;
    v_TBN = mat3(T, B, N);
    
    gl_Position = uProj * uView * worldPosition;
}
#endif
