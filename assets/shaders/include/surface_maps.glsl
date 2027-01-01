#ifndef SURFACE_MAPS_GLSL
#define SURFACE_MAPS_GLSL
// A surface as its material's maps give it: its colour, roughness, metalness, occlusion and normal. Read by
// the scene pass (model.frag) and by the G-buffer of what is lit once a pixel (gbuffer.frag's SE_MATERIAL).
// The caller has v_FragPos, v_Normal, v_TexCoord, v_TBN, v_Atlas2, v_Share2 and v_Tint, and pbr_types.glsl.
#include "specular_aa.glsl"

// A map at the surface's coordinate; an impostor's two pictures blended, cut-out and all.
vec4 seMap(sampler2D map) {
    vec4 a = texture(map, v_TexCoord);
    return v_Share2 > 0.0 ? mix(a, texture(map, v_Atlas2), v_Share2) : a;
}

uniform sampler2D uAlbedoMap;
uniform sampler2D uNormalMap;
uniform sampler2D uSpecularMap;
uniform sampler2D uAOMap;
uniform sampler2D uMetallicMap;
uniform sampler2D uRoughnessMap;
uniform sampler2D uEmissiveMap;
uniform sampler2D uMetallicRoughnessMap;

// Texture Presence Flags
uniform int uHasAlbedo;
uniform int uHasNormal;
// How the normal map is stored (bits): 1 two channels, x and y (BC5): z made from them; 2 green
// pointing down the picture (DirectX's). 0: three channels, green up, as before.
uniform int uNormalFormat;
uniform int uHasSpecular;
uniform int uHasAO;
uniform int uHasMetallic;
uniform int uHasRoughness;
uniform int uHasEmissive;
uniform int uHasMetallicRoughness;

uniform float uSpecularLoss;
uniform float uMetallicFactor;
uniform float uRoughnessFactor;
uniform float uAOFactor;
uniform float uNormalScale;
uniform float uAOStrength;
#ifdef SE_MATERIAL  // (gbuffer.frag's own is a vec3, white where a map gives the colour)
#define SE_BASE_COLOR vec4(uBaseColor, 1.0)
#else
uniform vec4 uBaseColor;
#define SE_BASE_COLOR uBaseColor
#endif

void surfaceFromMaps(inout MaterialInputs m) {
    m.specularWeight = 1.0 - uSpecularLoss;
    // Base Color
    if (uHasAlbedo == 1) {
        m.baseColor = seMap(uAlbedoMap);
        m.baseColor.rgb = sRGBToLinear(m.baseColor.rgb) * v_Tint;
    } else {
        m.baseColor = SE_BASE_COLOR;
#ifndef SE_BAKED  // (a baked place says what is black in it)
        if (length(m.baseColor.rgb) < 0.01) {
            m.baseColor.rgb = vec3(0.5);
        }
#endif
    }
    
    // Metallic and Roughness
    float packedAO = 1.0;
    if (uHasMetallicRoughness == 1) {
        vec4 mr = texture(uMetallicRoughnessMap, v_TexCoord);
        if (uHasAO == 2) packedAO = mr.r;
        m.metallic = mr.b * uMetallicFactor;
        m.roughness = mr.g * uRoughnessFactor;
    } else {
        m.metallic = uHasMetallic == 1 ? texture(uMetallicMap, v_TexCoord).r * uMetallicFactor : uMetallicFactor;
        m.roughness = uHasRoughness == 1 ? texture(uRoughnessMap, v_TexCoord).r * uRoughnessFactor : uRoughnessFactor;
        
        // Legacy specular fallback
        if (uHasSpecular == 1 && m.roughness == 0.0) {
            float specValue = texture(uSpecularMap, v_TexCoord).r;
            m.roughness = 1.0 - specValue * 0.8;
        }
    }
    m.metallic = saturate(m.metallic);
    m.roughness = saturate(m.roughness);

    // Ambient Occlusion
    m.ambientOcclusion = uHasAO == 1 ? texture(uAOMap, v_TexCoord).r : packedAO;
    m.ambientOcclusion = mix(1.0, m.ambientOcclusion, uAOFactor * uAOStrength);
}

// The normal map's normal; the tangent frame it was found with, where the mesh has none of its own.
vec3 mappedNormal(inout vec3 tangentW, inout vec3 bitangentW) {
    // Check if TBN is valid (primitives without tangent data will have zero vectors)
    bool hasTangent = length(v_TBN[0]) > 0.1 && length(v_TBN[1]) > 0.1;

    vec3 normalMapValue = seMap(uNormalMap).rgb * 2.0 - 1.0;
    if ((uNormalFormat & 2) != 0) normalMapValue.y = -normalMapValue.y;
    if ((uNormalFormat & 1) != 0) normalMapValue.z = sqrt(max(1.0 - dot(normalMapValue.xy, normalMapValue.xy), 0.0));
    normalMapValue.xy *= uNormalScale;

    if (hasTangent) {
        // Use vertex-provided TBN matrix
        return normalize(v_TBN * normalMapValue);
    } else {
        // Fallback: compute TBN from screen-space derivatives (for primitives)
        vec3 dPosdx = dFdx(v_FragPos);
        vec3 dPosdy = dFdy(v_FragPos);
        vec2 dTexdx = dFdx(v_TexCoord);
        vec2 dTexdy = dFdy(v_TexCoord);

        vec3 N = normalize(v_Normal);
        vec3 Traw = dPosdx * dTexdy.y - dPosdy * dTexdx.y;
        vec3 Braw = dPosdy * dTexdx.x - dPosdx * dTexdy.x;
        // Square to the normal, and nothing at all where the derivatives give no direction
        // (a pixel on an edge, a texture seen from far): a tangent of no length made the
        // normal, and the pixel, not a number.
        Traw -= N * dot(N, Traw);
        Braw -= N * dot(N, Braw);
        if (dot(Traw, Traw) > 1e-20 && dot(Braw, Braw) > 1e-20) {
            mat3 TBN = mat3(normalize(Traw), normalize(Braw), N);
            tangentW = TBN[0], bitangentW = TBN[1];
            return normalize(TBN * normalMapValue);
        } else {
            return N;
        }
    }
}
#endif
