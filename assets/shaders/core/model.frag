#version 430 core

// =============================================================================
// PBR Model Fragment Shader - Based on Google Filament Standard Model
// Uses the full Filament-style shading pipeline via shading_standard.glsl
// =============================================================================

// The scene's surfaces (not the characters) take the cheaper forms: shading_standard.glsl,
// sun_shadow.glsl, contact_shadow.glsl.
#define SE_SURFACE_FAST
#include "../include/pbr_types.glsl"
#include "../include/pbr_common.glsl"
#include "../include/shading_standard.glsl"
#include "../include/pbr_ibl.glsl"
#include "../include/pbr_fog.glsl"
#include "../include/point_lights.glsl"
#include "../include/scene_light.glsl"
#ifdef SE_BAKED  // (TextureMaterial::Baked)
#include "../include/baked_light.glsl"
in vec4 v_BakedLight;
in vec4 v_BakedLean0;
in vec4 v_BakedLean1;
in vec4 v_BakedLean2;
#endif
#include "../include/sun_shadow.glsl"
#include "../include/decals.glsl"
#include "../include/glass.glsl"
#include "../include/unlit.glsl"

// 0 keeps the engine's fills under the indirect light (a floor of 8% of the diffuse colour, an
// all-round ambient, a rim light); 1 removes them: only light that is there.
uniform float uAmbientFloorCut;

// Screen-space ambient occlusion (the renderer's standalone pass), by screen position.
layout(binding = 13) uniform sampler2D uSSAOTexture;
uniform int uHasSSAO;

// -----------------------------------------------------------------------------
// Inputs from Vertex Shader
// -----------------------------------------------------------------------------
in vec3 v_FragPos;
in vec3 v_Normal;
in vec2 v_TexCoord;
in vec3 v_ViewPos;
in vec4 v_LightSpacePos;
in mat3 v_TBN;
in vec2 v_LightUV;   // the mesh's place in the baked light's map (negative: none)
in vec2 v_Atlas2;        // an impostor seen between two pictures: the next one's place,
flat in float v_Share2;  // and its share (impostor.glsl; 0: the one picture alone)
// A map at the surface's coordinate; an impostor's two pictures blended, cut-out and all.
vec4 seMap(sampler2D map) {
    vec4 a = texture(map, v_TexCoord);
    return v_Share2 > 0.0 ? mix(a, texture(map, v_Atlas2), v_Share2) : a;
}

out vec4 FragColor;

// Cluster geometry's debug view (ClusterRenderer::View; model.vert's v_ClusterViz): each triangle,
// cluster or group a colour of its own, or each level a colour of a ramp, flat and unlit but for
// a little light from above to read the shapes by.
flat in uvec4 v_ClusterViz;
uniform int   uClusterView;  // 0 off, 1 triangles, 2 clusters, 3 groups, 4 levels
vec3 seClusterViewColor() {
    uint key = uClusterView == 1 ? v_ClusterViz.x * 128u + v_ClusterViz.y : uClusterView == 2 ? v_ClusterViz.x : v_ClusterViz.z;
    key ^= key >> 16u, key *= 0x7feb352du, key ^= key >> 15u, key *= 0x846ca68bu, key ^= key >> 16u;
    vec3 c = 0.15 + 0.85 * vec3(float(key & 255u), float((key >> 8u) & 255u), float((key >> 16u) & 255u)) / 255.0;
    if (uClusterView == 4) {  // level 0 blue, then cyan, green, yellow, red, magenta
        const vec3 ramp[6] = vec3[6](vec3(0.1, 0.2, 0.9), vec3(0.1, 0.8, 0.9), vec3(0.2, 0.85, 0.2), vec3(0.95, 0.9, 0.15), vec3(0.95, 0.3, 0.1), vec3(0.85, 0.2, 0.85));
        float l = float(v_ClusterViz.w) * 0.5;  // (half a step a level: twelve levels on the ramp)
        c = mix(ramp[min(int(l), 5)], ramp[min(int(l) + 1, 5)], fract(l));
    }
    return c * (0.7 + 0.3 * max(dot(normalize(v_Normal), vec3(0.37, 0.86, 0.35)), 0.0));
}

// -----------------------------------------------------------------------------
// Light Uniforms
// -----------------------------------------------------------------------------
uniform vec3 uLightDirection;
uniform vec3 uLightColor;
uniform float uLightIntensity;
uniform float uAmbientStrength;

// Shadow Uniforms
uniform sampler2D uShadowMap;
uniform mat4 uLightSpaceMatrix;
uniform mat4 uView;
uniform float uReceiveShadows;
uniform float uShadowsEnabled;

// AO Uniforms
uniform float uAOStrength;
uniform float uAORadius;

// -----------------------------------------------------------------------------
// PBR Material Textures
// -----------------------------------------------------------------------------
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

// Core PBR Parameters
uniform vec4 uBaseColor;
flat in vec3 v_Tint;  // TextureMaterial::Tint (a cluster's own material's)
uniform float uMetallicFactor;
uniform float uRoughnessFactor;
uniform float uReflectance;
uniform float uAOFactor;
uniform vec3 uEmissiveColor;
uniform float uEmissiveFactor;
uniform float uNormalScale;

// Advanced PBR Parameters
uniform float uClearCoat;
uniform float uClearCoatRoughness;
uniform float uAnisotropy;
uniform vec3 uAnisotropyDirection;
uniform vec3 uSheenColor;
uniform float uSheenRoughness;
uniform vec3 uSubsurfaceColor;
uniform float uSubsurfacePower;
uniform float uThickness;
uniform float uTransmission;
uniform float uIOR;
// Clear glass: the share of what is behind it the pane lets through (0: not glass). Drawn after
// everything else, blended over it and not into the depth (SceneRenderer::RenderGlassPass).
uniform float uGlass;
uniform float uGlassDirt;    // 0: clean. Up to 1: dust and wiping marks on the pane, that catch the light
uniform int   uGlassBehindOn;  // 1: the picture behind the glass is in uGlassBehind (it is seen a little bent)
uniform vec3  uGlassTint;      // the colour of what it lets through straight on (TextureMaterial::GlassTint)
// What this draw of a pane writes (SceneRenderer::RenderGlassPass): 1 the share of what is behind
// it that comes through, multiplied in; 2 its own light, added. 0: one draw, blended by alpha.
uniform int   uGlassPass;      // 3: its offsets of what is seen through it (the distortion pass); 4: how far it is
uniform int   uGlassSolid;     // 1: bent by its whole shape (TextureMaterial::GlassSolid); 0: by how its face waves
layout(binding = 31) uniform sampler2D uGlassBehind;

#ifdef SE_CUTOUT
// What is cut out by its colour's alpha, seen from both sides, lit through, or handing over from
// one level of detail to another (TextureMaterial::Cutout, SceneRenderer::SubmitFaded).
uniform float uAlphaCutoff;   // 0: drawn whole
uniform int   uTwoSided;      // 1: the back face lit from its own side
uniform float uTranslucency;  // the share of the sun on its back that comes out of its front
// 0: whole; > 0: the share of the pixels this level draws; < 0: the rest (uLodFade, or a batch's
// copy's own: model.vert).
flat in float v_LodFade;
// A fixed pattern over the screen, 0..1 (interleaved gradient noise): the two levels of a hand-over
// draw complementary halves of it.
float seDither(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }
#endif

// Legacy fallback
uniform float uShininess;

// IBL Uniforms (SH fallback)
uniform vec3 uSH[9];
uniform float uIBLIntensity;
uniform vec3 uSkyColor;
uniform vec3 uGroundColor;

// HDR IBL Cubemap Uniforms
uniform int uHasIBLCubemaps;
uniform samplerCube uIrradianceMap;
uniform samplerCube uPrefilteredMap;
uniform sampler2D uDfgLut;
uniform float uMaxPrefilteredLod;

// GI Uniforms
uniform sampler2D uGIMap;
uniform int uHasGI;
// 1: uGIMap is all the diffuse light that comes from round about (the screen probes: their rays
// see the sky where they meet nothing), so the sky's own diffuse light and the fills give way.
uniform int uGIFull;
uniform sampler2D uGISpecMap;  // the probes' light along the mirrored way (rough reflections)
uniform float uGIIntensity;

// CSM (Cascaded Shadow Maps) Uniforms
uniform int uCascadeCount;
uniform int uVisualizeCascades;

// Camera/Post-processing
uniform float uExposure;
uniform mat4 uProjection;

// Debug modes: 0=off, 1=AO only, 2=Normals, 3=Roughness, 4=Metallic
uniform int uDebugMode;

uniform vec2 uScreenSize;

// -----------------------------------------------------------------------------
// Shadow Calculation (PCF 5x5)
// -----------------------------------------------------------------------------
float CalculateShadow(vec4 lightSpacePos, vec3 normal, vec3 lightDir) {
    vec3 projCoords = lightSpacePos.xyz / lightSpacePos.w;
    projCoords = projCoords * 0.5 + 0.5;

    if (projCoords.z > 1.0 || projCoords.z < 0.0) return 0.0;
    if (projCoords.x < 0.0 || projCoords.x > 1.0 || projCoords.y < 0.0 || projCoords.y > 1.0) return 0.0;

    float ndotl = max(dot(normal, lightDir), 0.0);
    float bias = max(0.0003 * (1.0 - ndotl), 0.00005);
    
    float shadow = 0.0;
    vec2 texelSize = 1.0 / textureSize(uShadowMap, 0);
    
    for (int x = -2; x <= 2; ++x) {
        for (int y = -2; y <= 2; ++y) {
            float pcfDepth = texture(uShadowMap, projCoords.xy + vec2(x, y) * texelSize).r;
            shadow += projCoords.z - bias > pcfDepth ? 1.0 : 0.0;
        }
    }
    shadow /= 25.0;
    
    // Edge fade
    float fadeStart = 0.9;
    vec2 absCoord = abs(projCoords.xy * 2.0 - 1.0);
    float maxCoord = max(absCoord.x, absCoord.y);
    float edgeFade = maxCoord > fadeStart ? 1.0 - smoothstep(fadeStart, 1.0, maxCoord) : 1.0;
    
    return shadow * edgeFade;
}

// -----------------------------------------------------------------------------
// CSM Shadow Calculation
// -----------------------------------------------------------------------------
// (The sun's shadow from the cascades: include/sun_shadow.glsl.)

#include "../include/open_world.glsl"
#ifdef SE_LAYERED
#include "../include/layered.glsl"
#endif

// -----------------------------------------------------------------------------
// Build MaterialInputs from uniforms and textures
// -----------------------------------------------------------------------------
MaterialInputs getMaterialInputs(vec3 normal) {
    MaterialInputs m = initMaterialInputs();
    
    // Base Color
    if (uHasAlbedo == 1) {
        m.baseColor = seMap(uAlbedoMap);
        m.baseColor.rgb = pow(m.baseColor.rgb, vec3(2.2)) * v_Tint; // sRGB to linear
    } else {
        m.baseColor = uBaseColor;
#ifndef SE_BAKED  // (a baked place says what is black in it)
        if (length(m.baseColor.rgb) < 0.01) {
            m.baseColor.rgb = vec3(0.5);
        }
#endif
    }
    
    // Metallic and Roughness
    if (uHasMetallicRoughness == 1) {
        vec4 mr = texture(uMetallicRoughnessMap, v_TexCoord);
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
    
    // Reflectance
    m.reflectance = uReflectance > 0.0 ? uReflectance : 0.5;
    
    // Ambient Occlusion
    m.ambientOcclusion = uHasAO == 1 ? texture(uAOMap, v_TexCoord).r : 1.0;
    m.ambientOcclusion = mix(1.0, m.ambientOcclusion, uAOFactor * uAOStrength);
    
    // Emissive: the material's colour of light, times its map where it has one. (With no map the
    // colour was multiplied by nothing: a surface said to glow gave no light at all.)
    m.emissive = vec4(1.0);
    if (uHasEmissive == 1) {
        m.emissive = vec4(pow(texture(uEmissiveMap, v_TexCoord).rgb, vec3(2.2)), 1.0);
    }
    m.emissive.rgb *= uEmissiveColor * uEmissiveFactor;
    
    // Normal (already processed in main)
    m.normal = normal;
    
    // Advanced parameters
    m.clearCoat = uClearCoat;
    m.clearCoatRoughness = uClearCoatRoughness;
    m.anisotropy = uAnisotropy;
    m.anisotropyDirection = uAnisotropyDirection;
    m.sheenColor = uSheenColor;
    m.sheenRoughness = uSheenRoughness;
    m.subsurfaceColor = uSubsurfaceColor;
    m.subsurfacePower = uSubsurfacePower;
    m.thickness = uThickness;
    m.transmission = uTransmission;
    m.ior = uIOR > 0.0 ? uIOR : 1.5;
    
    return m;
}

// -----------------------------------------------------------------------------
// Main Fragment Shader
// -----------------------------------------------------------------------------
void main() {
    // Open water is shaded as a whole of its own (open_world.glsl). Water, open ground, foliage and
    // a clear coat are each in a variant of their own (SE_WATER, SE_TERRAIN, SE_FOLIAGE, SE_COAT:
    // SceneRenderer::DrawSubmission picks it by the material): in every draw's shader their code was
    // 43 % of it and slowed the scene pass by 13 %.
#ifdef SE_WATER
    if (uShading == 2) {
#ifdef SE_UNLIT
        FragColor = vec4(unlitSurface(vec3(0.03, 0.12, 0.14), normalize(v_Normal), vec3(0.0)), 1.0) * 0.7;  // (premultiplied)
#else
        FragColor = owShadeWater();
#endif
        return;
    }
#endif
#ifdef SE_CUTOUT
    if (v_LodFade != 0.0) {
        float d = seDither(gl_FragCoord.xy);
        if (v_LodFade > 0.0 ? d >= v_LodFade : d < -v_LodFade) discard;
    }
    if (uAlphaCutoff > 0.0 && uHasAlbedo == 1 && seMap(uAlbedoMap).a < uAlphaCutoff) discard;
#endif
    if (uClusterView > 0 && v_ClusterViz.x != 0xFFFFFFFFu) {  // (the debug view)
        FragColor = vec4(seClusterViewColor(), 1.0);
        return;
    }
    // 1. Sample/compute normal
    vec3 normal;
    vec3 tangentW = vec3(0.0), bitangentW = vec3(0.0);  // the tangent frame, where there is one
    // A layered material: its normal, colour, roughness and occlusion all from its layers.
    vec3  layBase = vec3(0.0);
    float layRough = 1.0, layAO = 1.0;
#ifdef SE_LAYERED
    if (uShading == 4 && uHasLayers == 1) {
        layeredSurface(v_FragPos, normalize(v_Normal), normal, layBase, layRough, layAO);
    } else
#endif
#ifdef SE_TERRAIN
    if (uShading == 1) {
        normal = owTerrainNormal(v_FragPos, normalize(v_Normal));
    } else
#endif
    if (uHasNormal == 1) {
        // Check if TBN is valid (primitives without tangent data will have zero vectors)
        bool hasTangent = length(v_TBN[0]) > 0.1 && length(v_TBN[1]) > 0.1;
        
        vec3 normalMapValue = seMap(uNormalMap).rgb * 2.0 - 1.0;
        if ((uNormalFormat & 2) != 0) normalMapValue.y = -normalMapValue.y;
        if ((uNormalFormat & 1) != 0) normalMapValue.z = sqrt(max(1.0 - dot(normalMapValue.xy, normalMapValue.xy), 0.0));
        normalMapValue.xy *= uNormalScale;
        
        if (hasTangent) {
            // Use vertex-provided TBN matrix
            normal = normalize(v_TBN * normalMapValue);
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
                normal = normalize(TBN * normalMapValue);
                tangentW = TBN[0], bitangentW = TBN[1];
            } else {
                normal = N;
            }
        }
    } else {
        normal = normalize(v_Normal);
    }
#ifdef SE_CUTOUT
    if (uTwoSided == 1 && !gl_FrontFacing) normal = -normal;
#endif

    // 2. Build MaterialInputs from uniforms/textures
    MaterialInputs material = getMaterialInputs(normal);
#ifdef SE_TERRAIN
    if (uShading == 1) owTerrainSurface(v_FragPos, normalize(v_Normal), material.baseColor.rgb, material.roughness);
#endif
#ifdef SE_FOLIAGE
    if (uShading == 3) owFoliageSurface(v_TexCoord, v_FragPos, material.baseColor.rgb, material.roughness);
#endif
#ifdef SE_LAYERED
    if (uShading == 4 && uHasLayers == 1) {
        material.baseColor.rgb    = layBase;
        material.roughness        = layRough;
        material.metallic         = 0.0;
        material.ambientOcclusion = mix(1.0, layAO, uAOStrength);
    }
#endif
    // Marks on the surface (a hole, a stain, a skid): its own colour and roughness there.
    if (uDecalCount > 0 && uGlass <= 0.0) applyDecals(v_FragPos, normalize(v_Normal), material.baseColor.rgb, material.roughness, normal);
#ifdef SE_UNLIT
    // (A pane in its two draws: what it lets through, then a little of its own over that.)
    if (uGlass > 0.0) FragColor = uGlassPass == 1 ? vec4(uGlassTint * 0.8, 1.0) : vec4(vec3(0.03), 1.0);
    else FragColor = vec4(unlitSurface(material.baseColor.rgb, normal, material.emissive.rgb), material.baseColor.a);
    return;
#endif
    material.roughness = specularAntiAliasing(material.roughness, normal);
    
    // 3. Initialize ShadingData
    ShadingData shading = initShadingData(v_FragPos, normal, v_ViewPos);
    
    // Use TBN for anisotropy if available (primitives have none: their tangents have no length)
    if (uHasNormal == 1 && length(v_TBN[0]) > 0.1 && length(v_TBN[1]) > 0.1) {
        shading.tangent = normalize(v_TBN[0]);
        shading.bitangent = normalize(v_TBN[1]);
    } else if (uAnisotropy != 0.0) {
        // No tangents in the mesh: along the texture's u, from how it lies on the surface.
        if (dot(tangentW, tangentW) < 0.5) {
            vec3 N  = normalize(v_Normal);
            vec3 T  = dFdx(v_FragPos) * dFdy(v_TexCoord).y - dFdy(v_FragPos) * dFdx(v_TexCoord).y;
            T      -= N * dot(N, T);
            tangentW   = dot(T, T) > 1e-20 ? normalize(T) : normalize(cross(N, abs(N.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0)));
            bitangentW = cross(N, tangentW);
        }
        shading.tangent   = tangentW;
        shading.bitangent = bitangentW;
    }
    
    // 4. Convert to PixelParams for shading
    PixelParams pixel = getPixelParams(material, shading);
    // Glass scatters none of the light, it mirrors and lets it through; the dirt on it does: a
    // film of dust, thicker in patches, and the streaks a cloth left (fine, along the pane).
    float glassDirt = 0.0;
    if (uGlass > 0.0) {
        glassDirt = glassDirtAt(v_FragPos, normalize(v_Normal), uGlassDirt);
        pixel.diffuseColor = vec3(0.5, 0.49, 0.46) * (0.30 * glassDirt);
    }
    // What is behind the glass, bent by it (Unreal's distortion, DistortionCommon.ush): an offset
    // in the picture from the normal seen from the eye, a solid piece's by the index of refraction
    // (1.5), a sheet's by how its face's normal (its normal map) leaves the mesh's: a flat sheet
    // bends nothing (float glass's faces are parallel: its waves, some 3 mrad at most in toughened
    // glass, shift what is seen through it by microns; they show in what it mirrors). Unreal's
    // scale (0.00023 of the view's width, times its focal length), its width taken at 1920
    // (Unreal's grows with the screen's); none where what is there is in front of the glass (its
    // depth ramp, 1 cm).
    if (uGlass > 0.0 && uGlassPass == 3) {
        vec3  n      = normalize(v_Normal);
        vec3  pn     = shading.normal;
        const float ior   = 1.5;
        vec3  viewPixel   = normalize(mat3(uView) * pn), viewMesh = normalize(mat3(uView) * n);
        vec2  bend        = uGlassSolid == 1 ? viewPixel.xy * (ior - 1.0) : (viewMesh.xy - viewPixel.xy) * (ior - 1.0);
        vec2  size        = vec2(textureSize(uGlassBehind, 0));
        vec2  offset      = bend * (1920.0 * 0.00023 * uSsrProj.z * size.y / size.x);  // (the projection's [0][0])
        float away        = 1.0 / gl_FragCoord.w;
        vec2  uv          = gl_FragCoord.xy / size;
        offset           *= saturate((ssrSceneAhead(clamp(uv + offset, vec2(0.0), vec2(1.0))) - away) * 100.0);
        // And how rough it is to what goes through it: Substrate's lobe variance (Eq. 6), which
        // adds up pane over pane.
        float a11         = pow(clamp(pixel.perceptualRoughness, 0.0, 0.999), 1.1);
        FragColor = vec4(offset, a11 / (1.0 - a11), 1.0);
        return;
    }
    // The nearest pane's distance from the eye, metres (Unreal's RefractionClosestDepthMeter).
    if (uGlass > 0.0 && uGlassPass == 4) {
        FragColor = vec4(length(v_FragPos - v_ViewPos), 0.0, 0.0, 1.0);
        return;
    }
    // What the pane lets through, alone: its first draw multiplies what is behind it by this (the
    // light below is for its second). Worked out as at the end, from the same values; the lighting
    // it went through before was thrown away.
    if (uGlass > 0.0 && uGlassPass == 1 && uDebugMode == 0 && uVisualizeCascades == 0) {
        FragColor = vec4(glassLetThrough(shading.NoV, uGlass, uGlassTint, glassDirt), 1.0);
        return;
    }

#ifdef SE_BAKED
    // The light the bake left here, along the normal map's normal. Where it is all there is and nothing
    // is mirrored, the surface is done: its colour times that light, and what it gives off.
    vec3 own = normalize(v_Normal);
#ifdef SE_CUTOUT
    if (uTwoSided == 1 && !gl_FrontFacing) own = -own;
#endif
    vec4 held = bakedLight(v_LightUV, v_BakedLight, v_BakedLean0, v_BakedLean1, v_BakedLean2, own, normal);
    vec3 heldColor = pixel.diffuseColor * held.rgb * (uBakedScale.w > 0.5 ? uBakedScale.xyz : vec3(1.0));
    if (held.a > 0.5 && uDebugMode == 13) {
        FragColor = vec4(held.rgb, 1.0);
        return;
    }
    if (held.a > 0.5 && uBakedHoldsAll == 1 && uBakedReflections == 0 && uDebugMode == 0) {
        FragColor = vec4(heldColor + material.emissive.rgb, material.baseColor.a);
        return;
    }
#endif

    // 5. Create directional light
#ifdef SE_TERRAIN
    const float caustics = uShading == 1 || uShading == 4 ? owCaustics(v_FragPos) : 1.0;
#else
    const float caustics = uShading == 4 ? owCaustics(v_FragPos) : 1.0;
#endif
    Light light = createDirectionalLight(uLightDirection, uLightColor, uLightIntensity * cloudShade(v_FragPos) * caustics);
    light.NoL = saturate(dot(normal, light.l));
    
    // 6. Calculate shadow
    float shadow = 0.0;
    if (uReceiveShadows > 0.5 && uShadowsEnabled > 0.5) {
        if (uUseCSM == 1) {
            float viewDepth = abs((uView * vec4(v_FragPos, 1.0)).z);
            shadow = CalculateCascadedShadow(v_FragPos, viewDepth, normal, light.l);
        } else {
            shadow = CalculateShadow(v_LightSpacePos, normal, light.l);
        }
    }
    float visibility = 1.0 - shadow * sunShadowStrength();
    if (uReceiveShadows > 0.5 && uShadowsEnabled > 0.5 && uUseCSM == 1) light.colorIntensity.rgb *= SunThroughGlass(v_FragPos, normal);
    // The last centimetres of the sun's shadow, where things touch (contact_shadow.glsl).
    if (visibility > 0.0 && light.NoL > 0.0) visibility *= mix(1.0, contactLit(v_FragPos, normal, light.l, 1e6, 10), sunShadowStrength() * smoothstep(0.08, 0.35, light.NoL));

    // Screen-space ambient occlusion, where the renderer made it (the corners of a room, under
    // furniture): the darker of it and the material's own.
    if (uHasSSAO == 1 && uScreenSize.x > 0.0 && uGlass <= 0.0) {  // (glass: the screen's occlusion there is that of what is behind it)
        float ssao = texture(uSSAOTexture, gl_FragCoord.xy / uScreenSize).r;
        material.ambientOcclusion = min(material.ambientOcclusion, mix(1.0, ssao, saturate(uAOStrength)));
    }

    // Apply micro-shadowing from AO
    visibility *= computeMicroShadowing(light.NoL, material.ambientOcclusion);
    
    // Debug visualization modes
    if (uDebugMode == 1) {
        // AO only - white = no occlusion, black = full occlusion
        FragColor = vec4(vec3(material.ambientOcclusion), 1.0);
        return;
    } else if (uDebugMode == 2) {
        // World normals visualization
        FragColor = vec4(normal * 0.5 + 0.5, 1.0);
        return;
    } else if (uDebugMode == 3) {
        // Roughness visualization
        FragColor = vec4(vec3(material.roughness), 1.0);
        return;
    } else if (uDebugMode == 4) {
        // Metallic visualization
        FragColor = vec4(vec3(material.metallic), 1.0);
        return;
    }
    
    // 7. Evaluate direct lighting using Filament pipeline
    // (No pixel is lit by the sun to more than a few times what falls on it: its glint in a small
    // smooth thing is a spark that the bloom spreads.)
#ifdef SE_BAKED
    // As the drawn sun and lamps see it: matt black where the map holds their light, no gloss where
    // nothing is to be mirrored.
    PixelParams lit = pixel;
    if (held.a > 0.5 && uBakedHoldsAll == 1) lit.diffuseColor = vec3(0.0);
    if (held.a > 0.5 && uBakedReflections == 0) lit.f0 = vec3(0.0), lit.f90 = 0.0, lit.clearCoat = 0.0, lit.sheenColor = vec3(0.0);
#define SE_LIT lit
#else
#define SE_LIT pixel
#endif
    vec3 directLight = surfaceShading(SE_LIT, shading, light, visibility);
    if (uPhysical == 0) directLight = min(directLight, uLightColor * (uLightIntensity * 4.0));
#ifdef SE_CUTOUT
    // The sun on its back face, through it: spread out as it goes (Lambert on the far side),
    // coloured by the leaf on the way, stopped by what shades the back.
    if (uTranslucency > 0.0) {
        float back = saturate(dot(-normal, light.l));
        directLight += SE_LIT.diffuseColor * sqrt(max(material.baseColor.rgb, vec3(0.0))) * light.colorIntensity.rgb *
                       (light.colorIntensity.w * back * (1.0 - shadow * sunShadowStrength()) * uTranslucency * (1.0 / 3.14159265));
    }
#endif
    vec3 lampLight   = evaluatePointLights(SE_LIT, shading, v_FragPos, normal);
    // Debug views of the direct light's parts: 11 the sun's, 12 the lamps'.
    if (uDebugMode == 11) { FragColor = vec4(directLight, 1.0); return; }
    if (uDebugMode == 12) { FragColor = vec4(lampLight, 1.0); return; }
    directLight += lampLight;

    // 8. Evaluate IBL (indirect lighting): what the sky gives, diffuse and specular apart
    vec3 skyDiffuse = vec3(0.0), skySpecular = vec3(0.0);

    if (uHasIBLCubemaps == 1) {
        // HDR cubemap-based IBL (highest quality)
        evaluateIBL_CubemapSplit(
            uIrradianceMap,
            uPrefilteredMap,
            uDfgLut,
            uMaxPrefilteredLod,
            pixel.diffuseColor,
            pixel.f0,
            pixel.f90,
            pixel.perceptualRoughness,
            normal,
            shading.reflected,
            shading.NoV,
            uIBLIntensity,
            skyDiffuse,
            skySpecular
        );
    } else if (length(uSH[0]) > 0.001) {
        // Diffuse IBL via Spherical Harmonics (fallback)
        vec3 irradiance = irradianceSH(normal, uSH);
        vec3 Fd = pixel.diffuseColor * irradiance * Fd_Lambert();

        // Specular IBL approximation
        vec2 dfg = prefilteredDFG_Karis(shading.NoV, pixel.perceptualRoughness);
        vec3 specularColor = pixel.f0 * dfg.x + vec3(pixel.f90 * dfg.y);
        float specularAttenuation = 1.0 - pixel.roughness * 0.5;
        vec3 Fr = irradiance * specularColor * specularAttenuation;

        skyDiffuse  = Fd * uIBLIntensity;
        skySpecular = Fr * uIBLIntensity;
    } else {
        // Fallback ambient
        vec3 ambientColor = mix(uGroundColor, uSkyColor, normal.y * 0.5 + 0.5);
        skyDiffuse = pixel.diffuseColor * ambientColor * uAmbientStrength;
    }
    // Debug views of the environment light's parts: 7 its specular, 8 its diffuse, 9 the DFG
    // table's two terms (red: scale, green: bias), 10 the environment as this roughness sees it.
    if (uDebugMode == 7) { FragColor = vec4(skySpecular, 1.0); return; }
    if (uDebugMode == 8) { FragColor = vec4(skyDiffuse, 1.0); return; }
    if (uDebugMode == 9) { FragColor = vec4(prefilteredDFG_LUT(uDfgLut, shading.NoV, pixel.perceptualRoughness), 0.0, 1.0); return; }
    if (uDebugMode == 10) { FragColor = vec4(textureLod(uPrefilteredMap, shading.reflected, pixel.perceptualRoughness * uMaxPrefilteredLod).rgb, 1.0); return; }

    // Baked light probes take the sky's place where a volume covers the point.
    // Rough surfaces mirror the screen probes' light (Lumen: above MaxRoughnessToTraceReflections,
    // 0.4, over RoughnessFadeLength, 0.1, the reflection is the probes' light along the mirrored
    // way, times the surface's own share of what it mirrors).
    if (uHasGI == 1 && uGIFull == 1) {
        vec2  giUv   = clamp(gl_FragCoord.xy / vec2(textureSize(uGISpecMap, 0)), vec2(0.001), vec2(0.999));
        vec2  giDfg  = prefilteredDFG_Karis(shading.NoV, pixel.perceptualRoughness);
        vec4  told   = texture(uGISpecMap, giUv);  // a: 1 where a ray went along the mirrored way
        float traced = saturate((0.4 - pixel.perceptualRoughness) / 0.1) * (1.0 - told.a);
        skySpecular  = mix(told.rgb * uGIIntensity * (pixel.f0 * giDfg.x + vec3(pixel.f90 * giDfg.y)), skySpecular, traced);
    }
    float skyOpen;
    vec3  roomMirror    = mix(pixel.f0, vec3(pixel.f90), pow(1.0 - saturate(shading.NoV), 5.0)) * (1.0 - pixel.roughness);
    // (A room's own reflection, where there is one: by the share of its surroundings the surface mirrors.)
    vec3  mirrored      = ((uReflCount > 0 || uSsrOn == 1) && uHasIBLCubemaps == 1) ? iblMirrored(uDfgLut, pixel.f0, pixel.f90, shading.NoV, pixel.perceptualRoughness) : roomMirror;
#ifdef SE_BAKED
    if (held.a > 0.5 && uBakedReflections == 0) skySpecular = roomMirror = mirrored = vec3(0.0);
    bakedHere = held.a > 0.5;
    vec4  baked         = vec4(held.rgb * 3.14159265, held.a);
    vec3  indirectLight = indirectWithProbes(uHasGI == 1 && uGIFull == 1 ? vec3(0.0) : skyDiffuse, skySpecular, v_FragPos, normal, shading.reflected, SE_LIT.diffuseColor, roomMirror, mirrored, pixel.perceptualRoughness, uHasGI == 1 && uGIFull == 1 ? vec4(0.0) : baked, skyOpen);
#else
    const vec4 baked    = vec4(0.0);
    vec3  indirectLight = indirectWithProbes(uHasGI == 1 && uGIFull == 1 ? vec3(0.0) : skyDiffuse, skySpecular, v_FragPos, normal, shading.reflected, pixel.diffuseColor, roomMirror, mirrored, pixel.perceptualRoughness, baked, skyOpen);
#endif
    // A clear coat (car paint, lacquer) mirrors its surroundings too, not only the lamps: the sky
    // where it is open, the room's picture, what is on the screen. That is most of what makes
    // paint look like paint: sharp reflections lying on a colour that is itself matt.
#ifdef SE_COAT
    if (uClearCoat > 0.0) {
        float coatF   = (0.04 + 0.96 * pow(1.0 - saturate(shading.NoV), 5.0)) * uClearCoat;
        vec3  coatSky = uHasIBLCubemaps == 1 ? textureLod(uPrefilteredMap, shading.reflected, uClearCoatRoughness * uMaxPrefilteredLod).rgb * uIBLIntensity * skyOpen : vec3(0.0);
        vec3  coatRoom;
        float coatRef;
        float coatW = localReflection(v_FragPos, shading.reflected, uClearCoatRoughness, coatRoom, coatRef);
        vec3  coat  = coatSky * (1.0 - coatW) + coatRoom;
        vec4  coatSeen = screenReflection(v_FragPos, normal, shading.reflected, uClearCoatRoughness);
        if (coatSeen.a > 0.0) coat = mix(coat, coatSeen.rgb, coatSeen.a);
#ifdef SE_BAKED
        if (held.a > 0.5 && uBakedReflections == 0) coatF = 0.0;
        heldColor *= 1.0 - coatF;
#endif
        indirectLight = indirectLight * (1.0 - coatF) + coat * coatF;
    }
#endif

    // Debug views of the baked light: 13 the light the bake gives the surface, on white (no sun, no
    // lamps, no colour of its own); 14 the same with the map's texels ruled on it (surfaces
    // lit by the probes are ruled in blue, half a metre apart); 15 what the surface gives off.
    if (uDebugMode == 13 || uDebugMode == 14) {
        vec3  e, ambient;
        float w = baked.a;
        e = baked.rgb;
        if (baked.a < 0.5) w = lightProbes(v_FragPos, normal, e, ambient);
        vec3 shown = e * (1.0 / 3.14159265) * w;
        if (uDebugMode == 14) {
            vec2 cell = fract(v_FragPos.xz * 2.0);
#ifdef SE_BAKED
            if (baked.a > 0.5) cell = fract(v_LightUV * vec2(textureSize(uBakedLight, 0)));
#endif
            float line = step(min(min(cell.x, 1.0 - cell.x), min(cell.y, 1.0 - cell.y)), 0.06);
            shown = mix(shown, baked.a > 0.5 ? vec3(1.0, 0.25, 0.0) : vec3(0.0, 0.35, 1.0), line * 0.6);
        }
        FragColor = vec4(shown, 1.0);
        return;
    }
    if (uDebugMode == 15) { FragColor = vec4(material.emissive.rgb, 1.0); return; }

    // 9. Apply AO with multi-bounce correction
    vec3 aoColor = multiBounceAO(material.ambientOcclusion, pixel.diffuseColor);
    float specAO = specularAO(shading.NoV, material.ambientOcclusion, pixel.roughness);
    // (Baked light already holds the dark of a corner: the screen's own estimate of it counts for half there.)
    indirectLight *= baked.a > 0.5 ? sqrt(aoColor) : aoColor;

#ifdef SE_BAKED
    const float fillsLeft = 1.0 - held.a;  // (they stand for light that the map holds)
#else
    const float fillsLeft = 1.0;
#endif
    // The three fills below are not light that is there: uAmbientFloorCut takes them away
    // (and under a roof they go with the sky they stand for).
    float fills = (1.0 - saturate(uAmbientFloorCut)) * skyOpen * fillsLeft * (uHasGI == 1 && uGIFull == 1 ? 0.0 : 1.0);

    // Omnidirectional ambient (fills deep shadows)
    vec3 omniAmbient = pixel.diffuseColor * uSH[0] * 0.15 * fills;

    // Rim lighting for edge definition
    float rimFactor = 1.0 - saturate(dot(normal, shading.view));
    rimFactor = pow(rimFactor, 3.0) * 0.3;
    vec3 rimLight = uSkyColor * rimFactor * (1.0 - material.metallic) * fills * (uGlass > 0.0 ? 0.0 : 1.0);

    // Minimum ambient floor
    vec3 minAmbient = pixel.diffuseColor * 0.08 * fills;
    indirectLight = max(indirectLight + omniAmbient + rimLight, minAmbient);
    
    // 10. GI contribution (Radiance Cascades / SSGI)
#ifdef SE_BAKED
    if (held.a > 0.5) {
        indirectLight += heldColor;
    } else
#endif
    if (uHasGI == 1) {
        ivec2 texSize = textureSize(uGIMap, 0);
        vec2 screenUV = clamp(gl_FragCoord.xy / vec2(texSize), vec2(0.001), vec2(0.999));
        vec4 giSample       = texture(uGIMap, screenUV);
        vec3 giContribution = giSample.rgb;
        
        // (The screen probes' alpha: their short range AO, its bounces as Lumen takes them, from
        // a colour no lighter than 0.5: r.Lumen.ScreenProbeGather.ShortRangeAO.MaxMultibounceAlbedo.)
        if (uGIFull == 1) indirectLight += giContribution * uGIIntensity * pixel.diffuseColor * aoColor * multiBounceAO(giSample.a, min(pixel.diffuseColor, vec3(0.5)));
        else indirectLight += giContribution * uGIIntensity * mix(pixel.diffuseColor, vec3(0.04), material.metallic);
    }
    
    // 11. Combine all lighting
    vec3 hdrColor = directLight + indirectLight + material.emissive.rgb;
    // One pixel that is not a number, or brighter than anything lit can be, becomes a white
    // spark once the bloom spreads it.
    hdrColor = safeRadiance(hdrColor);
    // Glass: a thin pane mirrors at both its faces, 2F / (1 + F) of the light (F, one face's at
    // this angle: what the lighting above already weighs its mirroring by), and lets the rest
    // through, times what the glass itself lets pass (the blend: this over what is behind).
    // Through it (Unreal's thin translucent model, AccumulateThinTranslucentModel): the colour
    // it lets through straight on, taken to the power 1 / cos for the longer way at a slant, and
    // what the two faces keep back. The light bounces between them: a slab lets through
    // (1 - F)^2 A / (1 - F^2 A^2) of it (A, what one crossing keeps) and mirrors the rest that is
    // not taken in (Unreal counts one crossing, (1 - F)^2 A, and drops what the back face mirrors).
    float glassR = 0.0;
    vec3  glassT = vec3(0.0);
    if (uGlass > 0.0) {
        float NoV = saturate(abs(shading.NoV)) + 1e-5;
        float F   = 0.04 + 0.96 * pow(1.0 - NoV, 5.0);
        glassT    = glassLetThrough(shading.NoV, uGlass, uGlassTint, glassDirt);  // (the dirt's film: Unreal's top coverage)
        glassR    = 2.0 * F / (1.0 + F);
        hdrColor *= 2.0 / (1.0 + F);
    }

    // 12. Tone mapping, gamma correction, and dithering
    float exposure = uExposure > 0.0 ? uExposure : 1.0;
    vec3 ldrColor = finalColorOutputDithered(hdrColor, exposure, gl_FragCoord.xy);
    
    vec4 color = vec4(ldrColor, uGlass > 0.0 ? 1.0 - (1.0 - glassR) * uGlass * (1.0 - 0.25 * glassDirt) : material.baseColor.a);
    if (uGlass > 0.0 && uGlassPass == 1) color = vec4(glassT, 1.0);
    else if (uGlass > 0.0 && uGlassPass == 2) color.a = 1.0;

    // Debug visualization: tint by cascade
    if (uVisualizeCascades == 1) {
        float viewDepth = abs((uView * vec4(v_FragPos, 1.0)).z);
        int cascade = getCascadeIndex(viewDepth);
        vec3 tint = vec3(1.0);
        if (cascade == 0) tint = vec3(1.0, 0.4, 0.4); // Reddish
        if (cascade == 1) tint = vec3(0.4, 1.0, 0.4); // Greenish
        if (cascade == 2) tint = vec3(0.4, 0.4, 1.0); // Blueish
        if (cascade == 3) tint = vec3(1.0, 1.0, 0.4); // Yellowish
        color.rgb = mix(color.rgb, tint, 0.35);
    }
    
    FragColor = color;
}
