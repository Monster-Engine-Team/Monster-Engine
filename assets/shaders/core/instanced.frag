#version 430 core

// =============================================================================
// PBR Instanced Fragment Shader - Based on Google Filament Standard Model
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
#include "../include/sun_shadow.glsl"
#include "../include/unlit.glsl"

// 0 keeps the floor under the indirect light; 1 removes it (night).
uniform float uAmbientFloorCut;

layout(location = 0) out vec4 color;

flat in vec3 v_Color;  // (flat: it is compared with white, and an interpolated 1 is not always 1)
in vec2 v_TexCoord;
in vec3 v_ViewPos;
in vec3 v_Normal;
in vec3 v_FragPos;
in vec4 v_LightSpacePos;
in float f_SpecularStrenght;

// PBR Texture Uniforms
uniform sampler2D uAlbedoMap;
uniform sampler2D uNormalMap;
uniform int uNormalFormat;  // 1: the map holds x and y alone, z is worked out
uniform sampler2D uMetallicMap;
uniform sampler2D uRoughnessMap;
uniform sampler2D uAOMap;
uniform sampler2D uEmissiveMap;
uniform vec3 uInstanceEmission;

// Texture presence flags
uniform int uHasAlbedo;
uniform int uHasNormal;
uniform int uHasMetallic;
uniform int uHasRoughness;
uniform int uHasAO;
uniform int uHasEmissive;
uniform float uNormalScale;

// Light Uniforms
uniform vec3 uLightDirection;
uniform vec3 uLightColor;
uniform float uLightIntensity;
uniform float uAmbientStrength;

// Shadow Uniforms
uniform sampler2D uShadowMap;
uniform mat4 uView;
uniform float uReceiveShadows;
uniform float uShadowsEnabled;

// AO Uniforms
uniform float uAOStrength;
uniform float uAORadius;
uniform sampler2D uSSAOTexture;
uniform int uHasSSAO;

// Core PBR Parameters
uniform vec4 uBaseColor;
uniform int uUseBaseColorOverride;
uniform float uMetallicFactor;
uniform float uRoughnessFactor;
uniform float uReflectance;

// Advanced PBR Parameters
uniform float uClearCoat;
uniform float uClearCoatRoughness;
uniform float uAnisotropy;
uniform vec3 uSheenColor;
uniform float uSheenRoughness;

// IBL Uniforms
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

// Shadow Calculation (PCF 5x5)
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

void main() {
    vec3 normal = normalize(v_Normal);
    
    // Sample normal map if available
    if (uHasNormal == 1) {
        // Compute TBN matrix from derivatives
        vec3 dPosdx = dFdx(v_FragPos);
        vec3 dPosdy = dFdy(v_FragPos);
        vec2 dTexdx = dFdx(v_TexCoord);
        vec2 dTexdy = dFdy(v_TexCoord);
        
        vec3 tangent = normalize(dPosdx * dTexdy.y - dPosdy * dTexdx.y);
        vec3 bitangent = normalize(dPosdy * dTexdx.x - dPosdx * dTexdy.x);
        mat3 TBN = mat3(tangent, bitangent, normal);
        
        vec3 normalMapValue = texture(uNormalMap, v_TexCoord).rgb * 2.0 - 1.0;
        if ((uNormalFormat & 1) != 0) normalMapValue.z = sqrt(max(1.0 - dot(normalMapValue.xy, normalMapValue.xy), 0.0));
        normalMapValue.xy *= uNormalScale > 0.0 ? uNormalScale : 1.0;
        normal = normalize(TBN * normalMapValue);
    }
    
    // Build MaterialInputs
    MaterialInputs material = initMaterialInputs();
    
    // Base color: texture -> instance color -> uniform
    vec4 albedo = vec4(1.0);
    if (uHasAlbedo == 1) {
        albedo = texture(uAlbedoMap, v_TexCoord);
        albedo.rgb = pow(albedo.rgb, vec3(2.2)); // sRGB to linear
    }
    vec3 baseColor = (v_Color == vec3(1.0)) ? uBaseColor.rgb : v_Color;
    material.baseColor = vec4(baseColor * albedo.rgb, albedo.a);
    
    // Metallic
    if (uHasMetallic == 1) {
        material.metallic = texture(uMetallicMap, v_TexCoord).r * uMetallicFactor;
    } else {
        material.metallic = uMetallicFactor;
    }
    
    // Roughness
    if (uHasRoughness == 1) {
        material.roughness = texture(uRoughnessMap, v_TexCoord).r * (uRoughnessFactor > 0.0 ? uRoughnessFactor : 1.0);
    } else {
        material.roughness = uRoughnessFactor > 0.0 ? uRoughnessFactor : 0.5;
    }
    
    // AO from texture
    if (uHasAO == 1) {
        material.ambientOcclusion = texture(uAOMap, v_TexCoord).r;
    }
    
    // Emissive
    if (uHasEmissive == 1) {
        material.emissive = vec4(pow(texture(uEmissiveMap, v_TexCoord).rgb, vec3(2.2)), 1.0);
    }
    material.emissive.rgb += uInstanceEmission;
    
#ifdef SE_UNLIT
    color = vec4(unlitSurface(material.baseColor.rgb, normal, material.emissive.rgb), material.baseColor.a);
    return;
#endif

    material.reflectance = uReflectance > 0.0 ? uReflectance : 0.5;
    material.clearCoat = uClearCoat;
    material.clearCoatRoughness = uClearCoatRoughness;
    material.anisotropy = uAnisotropy;
    material.sheenColor = uSheenColor;
    material.sheenRoughness = uSheenRoughness;
    
    material.roughness = specularAntiAliasing(material.roughness, normal);

    // Initialize ShadingData
    ShadingData shading = initShadingData(v_FragPos, normal, v_ViewPos);
    
    // Convert to PixelParams
    PixelParams pixel = getPixelParams(material, shading);
    
    // Create directional light
    Light light = createDirectionalLight(uLightDirection, uLightColor, uLightIntensity * cloudShade(v_FragPos));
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
    if (uReceiveShadows > 0.5 && uShadowsEnabled > 0.5 && uUseCSM == 1) light.colorIntensity.rgb *= SunThroughGlass(v_FragPos, normal);  // (through glass)
    // The last centimetres of the sun's shadow, where things touch (contact_shadow.glsl).
    if (visibility > 0.0 && light.NoL > 0.0) visibility *= mix(1.0, contactLit(v_FragPos, normal, light.l, 1e6, 10), sunShadowStrength() * smoothstep(0.08, 0.35, light.NoL));
    
    // Debug visualization modes (bypass all lighting calculations)
    if (uDebugMode == 2) {
        // World normals visualization
        color = vec4(normal * 0.5 + 0.5, 1.0);
        return;
    } else if (uDebugMode == 3) {
        // Roughness visualization
        color = vec4(vec3(pixel.perceptualRoughness), 1.0);
        return;
    } else if (uDebugMode == 4) {
        // Metallic visualization
        color = vec4(vec3(material.metallic), 1.0);
        return;
    } else if (uDebugMode == 5) {
        // Depth visualization (logarithmic for better close-range detail)
        float viewDepth = abs((uView * vec4(v_FragPos, 1.0)).z);
        float near = 0.1;
        float far = 200.0;
        // Use logarithmic depth for better distribution
        float logDepth = log(viewDepth / near) / log(far / near);
        logDepth = clamp(logDepth, 0.0, 1.0);
        color = vec4(vec3(1.0 - logDepth), 1.0);
        return;
    } else if (uDebugMode == 6) {
        // Geometry info visualization: face normals + checker pattern
        vec3 dPosdx = dFdx(v_FragPos);
        vec3 dPosdy = dFdy(v_FragPos);
        vec3 faceNormal = normalize(cross(dPosdx, dPosdy));
        vec3 faceNormalColor = faceNormal * 0.5 + 0.5;
        
        // Add checker pattern to show triangles/quads
        float checker = mod(floor(v_FragPos.x * 2.0) + floor(v_FragPos.y * 2.0) + floor(v_FragPos.z * 2.0), 2.0);
        faceNormalColor *= mix(0.8, 1.0, checker);
        
        color = vec4(faceNormalColor, 1.0);
        return;
    }
    
    // Sample SSAO texture or fallback to procedural AO
    float ao;
    if (uHasSSAO == 1) {
        // Sample from SSAO texture using screen-space coordinates
        vec2 screenUV = gl_FragCoord.xy / uScreenSize;
        ao = texture(uSSAOTexture, screenUV).r;
        ao = mix(1.0, ao, uAOStrength);  // Apply strength factor
    } else {
        // Fallback to procedural AO (works on edges/curvature only)
        ao = proceduralAO(normal, v_FragPos, uAORadius, uAOStrength);
    }
    
    // Apply micro-shadowing
    visibility *= computeMicroShadowing(light.NoL, ao);
    
    // AO debug mode (after AO calculation)
    if (uDebugMode == 1) {
        // AO only - white = no occlusion, black = full occlusion
        color = vec4(vec3(ao), 1.0);
        return;
    }
    
    // Evaluate direct lighting 
    // (No pixel is lit by the sun to more than a few times what falls on it: its glint in a small
    // smooth thing is a spark that the bloom spreads.)
    vec3 directLight = surfaceShading(pixel, shading, light, visibility);
    if (uPhysical == 0) directLight = min(directLight, uLightColor * (uLightIntensity * 4.0));
    directLight += evaluatePointLights(pixel, shading, v_FragPos, normal);

    // Evaluate IBL: what the sky gives, diffuse and specular apart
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
        // SH fallback
        vec3 irradiance = irradianceSH(normal, uSH);
        vec3 Fd = pixel.diffuseColor * irradiance * Fd_Lambert();
        vec2 dfg = prefilteredDFG_Karis(shading.NoV, pixel.perceptualRoughness);
        vec3 specularColor = pixel.f0 * dfg.x + vec3(pixel.f90 * dfg.y);
        vec3 Fr = irradiance * specularColor * (1.0 - pixel.roughness * 0.5);
        skyDiffuse  = Fd * uIBLIntensity;
        skySpecular = Fr * uIBLIntensity;
    } else {
        vec3 ambientColor = mix(uGroundColor, uSkyColor, normal.y * 0.5 + 0.5);
        skyDiffuse = pixel.diffuseColor * ambientColor * uAmbientStrength;
    }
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
    vec3  indirectLight = indirectWithProbes(uHasGI == 1 && uGIFull == 1 ? vec3(0.0) : skyDiffuse, skySpecular, v_FragPos, normal, shading.reflected, pixel.diffuseColor, roomMirror, mirrored, pixel.perceptualRoughness, uHasGI == 1 && uGIFull == 1 ? vec4(0.0) : vec4(0.0), skyOpen);

    // Apply AO
    vec3 aoColor = multiBounceAO(ao, pixel.diffuseColor);
    indirectLight *= aoColor;

    // Ambient and rim lighting (reduced for better shadow contrast). Fills, not light that is
    // there: uAmbientFloorCut takes them away, and under a roof they go with the sky.
    float fills = (1.0 - saturate(uAmbientFloorCut)) * skyOpen * (uHasGI == 1 && uGIFull == 1 ? 0.0 : 1.0);
    vec3 omniAmbient = pixel.diffuseColor * uSH[0] * 0.05 * fills;
    float rimFactor = pow(1.0 - saturate(dot(normal, shading.view)), 3.0) * 0.15;
    vec3 rimLight = uSkyColor * rimFactor * (1.0 - material.metallic) * fills;
    vec3 minAmbient = pixel.diffuseColor * 0.02 * fills;
    indirectLight = max(indirectLight + omniAmbient + rimLight, minAmbient);
    
    // GI contribution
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
    
    // Combine and tone map with dithering
    vec3 hdrColor = safeRadiance(directLight + indirectLight + material.emissive.rgb);
    float exposure = uExposure > 0.0 ? uExposure : 1.0;
    vec3 ldrColor = finalColorOutputDithered(hdrColor, exposure, gl_FragCoord.xy);
    
    vec4 finalResult = vec4(ldrColor, 1.0);
    
    // Debug visualization: tint by cascade
    if (uVisualizeCascades == 1) {
        float viewDepth = abs((uView * vec4(v_FragPos, 1.0)).z);
        int cascade = getCascadeIndex(viewDepth);
        vec3 tint = vec3(1.0);
        if (cascade == 0) tint = vec3(1.0, 0.4, 0.4); // Reddish
        if (cascade == 1) tint = vec3(0.4, 1.0, 0.4); // Greenish
        if (cascade == 2) tint = vec3(0.4, 0.4, 1.0); // Blueish
        if (cascade == 3) tint = vec3(1.0, 1.0, 0.4); // Yellowish
        finalResult.rgb = mix(finalResult.rgb, tint, 0.35);
    }
    
    color = finalResult;
}
