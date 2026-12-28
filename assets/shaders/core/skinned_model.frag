#version 430 core

// =============================================================================
// PBR Skinned Model Fragment Shader - Based on Google Filament Standard Model
// =============================================================================

#include "../include/pbr_types.glsl"
#include "../include/pbr_common.glsl"
#include "../include/shading_standard.glsl"
#include "../include/pbr_ibl.glsl"
#include "../include/pbr_fog.glsl"
#define NO_CONTACT_SHADOW_HERE
#include "../include/point_lights.glsl"
#include "../include/scene_light.glsl"
#include "../include/sun_shadow.glsl"
#include "../include/unlit.glsl"

// 0 keeps the engine's fills under the indirect light (a floor of 8% of the diffuse colour, an
// all-round ambient, a rim light); 1 removes them: only light that is there.
uniform float uAmbientFloorCut;

// Inputs from Vertex Shader
in vec3 v_FragPos;
in vec3 v_Normal;
in vec2 v_TexCoord;
in vec3 v_ViewPos;
in vec4 v_LightSpacePos;
in mat3 v_TBN;

out vec4 FragColor;

// One level of detail handing over to another (RenderSystem, AutoLod): while it lasts both are
// drawn, each pixel by one of them only, by a fixed pattern on the screen. 0: drawn whole; > 0:
// the share of the pixels this level draws (the one coming in); < 0: the rest (the one going).
// The pattern is model.frag's, so a character and what stands beside it hand over alike.
uniform float uLodFade;
float seLodDither(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }

// Light Uniforms
uniform vec3 uLightDirection;
uniform vec3 uLightColor;
uniform float uLightIntensity;
uniform float uAmbientStrength;

// Shadow Uniforms
uniform sampler2D uShadowMap;
uniform mat4 uLightSpaceMatrix;
uniform float uReceiveShadows;
uniform float uShadowsEnabled;

// AO Uniforms
uniform float uAOStrength;
uniform float uAORadius;
uniform sampler2D uSSAOTexture;
uniform int uHasSSAO;
uniform vec2 uScreenSize;
uniform int uDebugMode;

// PBR Material Textures
uniform sampler2D uAlbedoMap;
uniform sampler2D uNormalMap;
uniform int uNormalFormat;  // 1: the map holds x and y alone, z is worked out
uniform sampler2D uSpecularMap;
uniform sampler2D uAOMap;
uniform sampler2D uMetallicMap;
uniform sampler2D uRoughnessMap;
uniform sampler2D uEmissiveMap;
uniform sampler2D uMetallicRoughnessMap;

// Texture Presence Flags
uniform int uHasAlbedo;
uniform int uHasNormal;
uniform int uHasSpecular;
uniform int uHasAO;
uniform int uHasMetallic;
uniform int uHasRoughness;
uniform int uHasEmissive;
uniform int uHasMetallicRoughness;

// Core PBR Parameters
uniform vec4 uBaseColor;
uniform float uMetallicFactor;
uniform float uRoughnessFactor;
uniform float uReflectance;
uniform float uAOFactor;
uniform vec3 uEmissiveColor;
uniform float uEmissiveFactor;
uniform float uNormalScale;
uniform float uShininess;

// Advanced PBR Parameters
uniform float uClearCoat;
uniform float uClearCoatRoughness;
uniform float uAnisotropy;
uniform vec3 uSheenColor;
uniform float uSheenRoughness;
uniform vec3 uSubsurfaceColor;
uniform float uSubsurfacePower;
uniform float uThickness;

// IBL Uniforms
uniform vec3 uSH[9];
uniform float uIBLIntensity;
uniform vec3 uSkyColor;
uniform vec3 uGroundColor;

// The screen probes' light (as model.frag takes it). uGIFull 1: it is all the diffuse light from
// round about, so the sky's own diffuse light and the fills give way.
uniform sampler2D uGIMap;
uniform int uHasGI;
uniform int uGIFull;
uniform sampler2D uGISpecMap;  // the probes' light along the mirrored way (rough reflections)
uniform float uGIIntensity;

// Camera/Post-processing Uniforms
uniform float uExposure;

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

// Build MaterialInputs from uniforms/textures (same as model.frag)
MaterialInputs getMaterialInputs(vec3 normal) {
    MaterialInputs m = initMaterialInputs();
    
    // Base Color
    if (uHasAlbedo == 1) {
        m.baseColor = texture(uAlbedoMap, v_TexCoord);
        m.baseColor.rgb = pow(m.baseColor.rgb, vec3(2.2));
    } else {
        m.baseColor = uBaseColor;
        if (length(m.baseColor.rgb) < 0.01) m.baseColor.rgb = vec3(0.5);
    }
    
    // Metallic and Roughness
    if (uHasMetallicRoughness == 1) {
        vec4 mr = texture(uMetallicRoughnessMap, v_TexCoord);
        m.metallic = mr.b * uMetallicFactor;
        m.roughness = mr.g * uRoughnessFactor;
    } else {
        m.metallic = uHasMetallic == 1 ? texture(uMetallicMap, v_TexCoord).r * uMetallicFactor : uMetallicFactor;
        m.roughness = uHasRoughness == 1 ? texture(uRoughnessMap, v_TexCoord).r * uRoughnessFactor : uRoughnessFactor;
        if (uHasSpecular == 1 && m.roughness == 0.0) {
            m.roughness = 1.0 - texture(uSpecularMap, v_TexCoord).r * 0.8;
        }
    }
    m.metallic = saturate(m.metallic);
    m.roughness = saturate(m.roughness);
    
    m.reflectance = uReflectance > 0.0 ? uReflectance : 0.5;
    m.ambientOcclusion = uHasAO == 1 ? texture(uAOMap, v_TexCoord).r : 1.0;
    m.ambientOcclusion = mix(1.0, m.ambientOcclusion, uAOFactor * uAOStrength);
    
    if (uHasEmissive == 1) {
        m.emissive = vec4(pow(texture(uEmissiveMap, v_TexCoord).rgb, vec3(2.2)), 1.0);
    }
    m.emissive.rgb *= uEmissiveColor * uEmissiveFactor;
    
    m.normal = normal;
    m.clearCoat = uClearCoat;
    m.clearCoatRoughness = uClearCoatRoughness;
    m.anisotropy = uAnisotropy;
    m.sheenColor = uSheenColor;
    m.sheenRoughness = uSheenRoughness;
    m.subsurfaceColor = uSubsurfaceColor;
    m.subsurfacePower = uSubsurfacePower;
    m.thickness = uThickness;
    
    return m;
}

void main() {
    if (uLodFade != 0.0) {
        float d = seLodDither(gl_FragCoord.xy);
        if (uLodFade > 0.0 ? d >= uLodFade : d < -uLodFade) discard;
    }
    // Normal mapping
    vec3 normal;
    if (uHasNormal == 1) {
        vec3 normalMapValue = texture(uNormalMap, v_TexCoord).rgb * 2.0 - 1.0;
        if ((uNormalFormat & 1) != 0) normalMapValue.z = sqrt(max(1.0 - dot(normalMapValue.xy, normalMapValue.xy), 0.0));
        normalMapValue.xy *= uNormalScale;
        // A mesh without tangents has none to turn the map by: its own normal then.
        vec3 mapped = v_TBN * normalMapValue;
        normal = length(v_TBN[0]) > 0.1 && length(v_TBN[1]) > 0.1 && dot(mapped, mapped) > 1e-12 ? normalize(mapped) : normalize(v_Normal);
    } else {
        normal = normalize(v_Normal);
    }
    
    // Build material and shading data
    MaterialInputs material = getMaterialInputs(normal);
#ifdef SE_UNLIT
    FragColor = vec4(unlitSurface(material.baseColor.rgb, normal, material.emissive.rgb), material.baseColor.a);
    return;
#endif
    material.roughness = specularAntiAliasing(material.roughness, normal);
    ShadingData shading = initShadingData(v_FragPos, normal, v_ViewPos);
    
    if (uHasNormal == 1 && length(v_TBN[0]) > 0.1 && length(v_TBN[1]) > 0.1) {
        shading.tangent = normalize(v_TBN[0]);
        shading.bitangent = normalize(v_TBN[1]);
    }
    
    PixelParams pixel = getPixelParams(material, shading);
    
    // Screen-space ambient occlusion when standalone SSAO is active (matches model.frag)
    if (uHasSSAO == 1 && uScreenSize.x > 0.0) {
        float ssao = texture(uSSAOTexture, gl_FragCoord.xy / uScreenSize).r;
        material.ambientOcclusion = min(material.ambientOcclusion, mix(1.0, ssao, saturate(uAOStrength)));
    }

    // Debug visualization modes (matching model.frag)
    if (uDebugMode == 1) {
        FragColor = vec4(vec3(material.ambientOcclusion), 1.0);
        return;
    } else if (uDebugMode == 2) {
        FragColor = vec4(normal * 0.5 + 0.5, 1.0);
        return;
    } else if (uDebugMode == 3) {
        FragColor = vec4(vec3(material.roughness), 1.0);
        return;
    } else if (uDebugMode == 4) {
        FragColor = vec4(vec3(material.metallic), 1.0);
        return;
    }

    // Create directional light
    Light light = createDirectionalLight(uLightDirection, uLightColor, uLightIntensity * cloudShade(v_FragPos));
    light.NoL = saturate(dot(normal, light.l));
    
    // Shadow
    float shadow = 0.0;
    if (uReceiveShadows > 0.5 && uShadowsEnabled > 0.5) {
        // The cascades, as the level takes its shadow (the single old map is coarse on a face).
        shadow = uUseCSM == 1 ? CalculateCascadedShadow(v_FragPos, 0.0, normal, light.l) : CalculateShadow(v_LightSpacePos, normal, light.l);
    }
    float visibility = 1.0 - shadow * sunShadowStrength();
    if (uReceiveShadows > 0.5 && uShadowsEnabled > 0.5 && uUseCSM == 1) light.colorIntensity.rgb *= SunThroughGlass(v_FragPos, normal);  // (through glass)
    // (No shadow of what touches here, as the scenery has: contact_shadow.glsl. A body is round
    // everywhere, and a ray from it towards the light passes behind its own outline as the eye
    // sees it: the picture's depth cannot tell that from something in the way, and the shoulder
    // would be stippled dark. A body still lays that shadow on the floor it stands on.)
    visibility *= computeMicroShadowing(light.NoL, material.ambientOcclusion);

    // Direct lighting
    // (No pixel is lit by the sun to more than a few times what falls on it: its glint in a small
    // smooth thing is a spark that the bloom spreads.)
    vec3 directLight = surfaceShading(pixel, shading, light, visibility);
    if (uPhysical == 0) directLight = min(directLight, uLightColor * (uLightIntensity * 4.0));
    // Light under the skin (uSubsurfaceColor): it goes a little way in and comes out near by, so
    // the line between light and shade is not a line: the light carries on past it, in the
    // colour of what is under the surface, and thin parts (uThickness) glow when the sun is
    // behind them. Only where the sun gets to: the shadow is read a hand's width towards it,
    // out of the body's own (a back turned to the sun stays dark, an arm's edge does not).
    if (pixel.subsurfacePower > 0.0 && uLightIntensity > 0.0) {
        float raw   = dot(normal, light.l);
        float wrap  = saturate((raw + 0.5) / 1.5);
        float extra = max(wrap * wrap - saturate(raw), 0.0);
        float back  = pow(saturate(dot(shading.view, -light.l)), pixel.subsurfacePower) * pixel.thickness * saturate(-raw + 0.3);
        if (extra + back > 0.001) {
            float under = 1.0;
            if (uReceiveShadows > 0.5 && uShadowsEnabled > 0.5 && uUseCSM == 1) under = 1.0 - CalculateCascadedShadow(v_FragPos + light.l * 0.10, 0.0, light.l, light.l) * sunShadowStrength();
            directLight += pixel.subsurfaceColor * pixel.diffuseColor * ((extra + back) * (1.0 / 3.14159265) * under) * uLightColor * uLightIntensity;
        }
    }
    directLight += evaluatePointLights(pixel, shading, v_FragPos, normal);

    // IBL: what the sky gives, diffuse and specular apart
    vec3 skyDiffuse = vec3(0.0), skySpecular = vec3(0.0);
    if (length(uSH[0]) > 0.001) {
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
    // Live screen-probe GI (diffuse + specular + short-range AO) when full probe GI is active.
    // Sampling with texelFetch at the exact screen pixel prevents background GI/AO bleed across
    // character silhouettes, and skipping baked probe diffuse/fills avoids stale open-hole light
    // or open-sky cyan leaks indoors when World GI is off.
    bool  giFull = uHasGI == 1 && uGIFull == 1;
    vec4  giSample = vec4(0.0, 0.0, 0.0, 1.0);
    vec3  giSpec   = vec3(0.0);
    if (uHasGI == 1) {
        ivec2 giSize = textureSize(uGIMap, 0);
        if (giFull && giSize.x > 0 && giSize.y > 0) {
            ivec2 giPx  = clamp(ivec2(gl_FragCoord.xy), ivec2(0), giSize - ivec2(1));
            giSample    = texelFetch(uGIMap, giPx, 0);
            ivec2 sSize = textureSize(uGISpecMap, 0);
            if (sSize.x > 0 && sSize.y > 0) {
                ivec2 sPx = clamp(ivec2(gl_FragCoord.xy), ivec2(0), sSize - ivec2(1));
                giSpec    = texelFetch(uGISpecMap, sPx, 0).rgb;
            }
        } else if (giSize.x > 0 && giSize.y > 0) {
            vec2 screenUV = clamp(gl_FragCoord.xy / vec2(giSize), vec2(0.001), vec2(0.999));
            giSample      = texture(uGIMap, screenUV);
        }
    }

    vec2 dfgRoom  = prefilteredDFG_Karis(shading.NoV, pixel.perceptualRoughness);
    vec3 mirrored = pixel.f0 * dfgRoom.x + vec3(pixel.f90 * dfgRoom.y);
    vec3 aoColor  = multiBounceAO(material.ambientOcclusion, pixel.diffuseColor);
    vec3 indirectLight = vec3(0.0);
    if (giFull) {
        float shortAo = mix(1.0, giSample.a, saturate(uAOStrength));
        vec3  diffAo  = aoColor * multiBounceAO(shortAo, min(pixel.diffuseColor, vec3(0.5)));
        float specAo  = specularAO(shading.NoV, min(material.ambientOcclusion, shortAo), pixel.roughness);
        vec3  mirror  = giSpec * uGIIntensity * mirrored;
        vec3  room;
        float roomRef;
        float wRoom   = localReflection(v_FragPos, shading.reflected, pixel.perceptualRoughness, room, roomRef);
        if (wRoom > 0.0) {
            float traced = saturate((0.4 - pixel.perceptualRoughness) / 0.1);
            mirror = mix(mirror, room * mirrored, wRoom * traced);
        }
        vec4 seen = screenReflection(v_FragPos, normal, shading.reflected, pixel.perceptualRoughness);
        if (seen.a > 0.0) mirror = mix(mirror, seen.rgb * mirrored, seen.a);
        indirectLight = giSample.rgb * uGIIntensity * pixel.diffuseColor * diffAo + mirror * specAo;
    } else {
        float skyOpen;
        vec3  roomMirror = mix(pixel.f0, vec3(pixel.f90), pow(1.0 - saturate(shading.NoV), 5.0)) * (1.0 - pixel.roughness);
        indirectLight    = indirectWithProbes(skyDiffuse, skySpecular, v_FragPos, normal, shading.reflected, pixel.diffuseColor, roomMirror, mirrored, pixel.perceptualRoughness, vec4(0.0), skyOpen);
        indirectLight   *= aoColor;

        // Fills, not light that is there: uAmbientFloorCut takes them away, and under a roof they
        // go with the sky.
        float fills = (1.0 - saturate(uAmbientFloorCut)) * skyOpen;
        vec3 omniAmbient = pixel.diffuseColor * uSH[0] * 0.15 * fills;
        float rimFactor = pow(1.0 - saturate(dot(normal, shading.view)), 3.0) * 0.3;
        vec3 rimLight = uSkyColor * rimFactor * (1.0 - material.metallic) * fills;
        vec3 minAmbient = pixel.diffuseColor * 0.08 * fills;
        indirectLight = max(indirectLight + omniAmbient + rimLight, minAmbient);

        if (uHasGI == 1) {
            indirectLight += giSample.rgb * uGIIntensity * mix(pixel.diffuseColor, vec3(0.04), material.metallic);
        }
    }

    // Combine and tone map with dithering
    vec3 hdrColor = safeRadiance(directLight + indirectLight + material.emissive.rgb);
    float exposure = uExposure > 0.0 ? uExposure : 1.0;
    vec3 ldrColor = finalColorOutputDithered(hdrColor, exposure, gl_FragCoord.xy);
    
    FragColor = vec4(ldrColor, material.baseColor.a);
}
