// =============================================================================
// PBR Shading Standard - Main Shading Pipeline
// Based on Google Filament - See docs/notes/PbrPipelineStudy.md, part 3
// =============================================================================

#ifndef PBR_SHADING_STANDARD_GLSL
#define PBR_SHADING_STANDARD_GLSL

#include "pbr_types.glsl"
#include "pbr_common.glsl"
#include "pbr_ibl.glsl"

// =============================================================================
// PixelParams Computation
// =============================================================================
// Converts MaterialInputs to PixelParams for shading.

PixelParams getPixelParams(MaterialInputs material, ShadingData shading) {
    PixelParams pixel;
    
    // Core parameters
    pixel.perceptualRoughness = clamp(material.roughness, 0.0, 1.0);
    pixel.roughness = clampRoughness(perceptualRoughnessToRoughness(pixel.perceptualRoughness));
    pixel.diffuseColor = computeDiffuseColor(material.baseColor.rgb, material.metallic);
    pixel.f0 = computeF0(material.baseColor.rgb, material.metallic, material.reflectance);
    pixel.f0 -= vec3(computeDielectricF0(material.reflectance) * (1.0 - material.metallic) * (1.0 - material.specularWeight));
    pixel.f90 = mix(material.specularWeight, 1.0, material.metallic);
    
    // Energy compensation - Kulla and Conty 2017
    // Uses analytical DFG approximation
    vec2 dfg = prefilteredDFG_Karis(shading.NoV, pixel.perceptualRoughness);
    pixel.dfg = vec3(dfg.x, dfg.y, 0.0);
    // energyCompensation = 1 + f0 * (1/E - 1), E the lobe's single-scatter albedo with f0 = 1.
    // Karis's fit returns a scale and a bias (reflectance = f0 * x + f90 * y), so E = x + y,
    // between 0.45 (rough) and 1 (smooth). Taking the bias alone as E (near 0, held at 0.1) made
    // every lamp's and the sun's highlight 1.36x on paint and 2x on metal (docs/lab_pbr.md).
    float energyMultiplier = 1.0 / max(dfg.x + dfg.y, 0.1) - 1.0;
    vec3 safeEnergy = vec3(1.0) + pixel.f0 * energyMultiplier;
    pixel.energyCompensation = clamp(safeEnergy, vec3(1.0), vec3(2.0));
    
    // Clear coat
    pixel.clearCoat = material.clearCoat;
    pixel.clearCoatRoughness = clampRoughness(perceptualRoughnessToRoughness(material.clearCoatRoughness));
    
    // Sheen
    pixel.sheenColor = material.sheenColor;
    pixel.sheenRoughness = clampRoughness(perceptualRoughnessToRoughness(material.sheenRoughness));
    pixel.sheenScaling = 1.0;
    pixel.sheenDFG = 0.0;
    
    // Anisotropy
    pixel.anisotropy = material.anisotropy;
    pixel.anisotropicT = shading.tangent;
    pixel.anisotropicB = shading.bitangent;
    
    // Compute anisotropic roughness
    float aniso = abs(material.anisotropy);
    pixel.at = max(pixel.roughness * (1.0 + aniso), MIN_ROUGHNESS);
    pixel.ab = max(pixel.roughness * (1.0 - aniso), MIN_ROUGHNESS);
    
    // Subsurface
    pixel.subsurfacePower = material.subsurfacePower;
    pixel.subsurfaceColor = material.subsurfaceColor;
    pixel.thickness = material.thickness;
    
    // Transmission
    pixel.transmission = material.transmission;
    pixel.absorption = material.absorption;
    pixel.etaIR = 1.0 / material.ior;
    pixel.etaRI = material.ior;
    
    return pixel;
}

// =============================================================================
// Specular Lobes
// =============================================================================

// Isotropic specular lobe - standard PBR
vec3 isotropicLobe(PixelParams pixel, float NoV, float NoL, float NoH, float LoH) {
    float D = D_GGX(NoH, pixel.roughness);
#ifdef SE_SURFACE_FAST
    float V = V_SmithGGXCorrelated_Fast(NoV, NoL, pixel.roughness);  // (no square roots)
#else
    float V = V_SmithGGXCorrelated(NoV, NoL, pixel.roughness);
#endif
    vec3  F = F_Schlick(LoH, pixel.f0, pixel.f90);
    // (The older look cuts the peak: a hot spot was a flickering spark before there was TAA.)
    return uPhysical == 1 ? (D * V) * F : min((D * V) * F, vec3(1.0));
}

// Anisotropic specular lobe - for brushed metal, hair
vec3 anisotropicLobe(PixelParams pixel, ShadingData shading, vec3 h,
        float NoV, float NoL, float NoH, float LoH) {
    vec3 l = reflect(-shading.view, shading.normal);
    float ToV = dot(shading.tangent, shading.view);
    float BoV = dot(shading.bitangent, shading.view);
    float ToL = dot(shading.tangent, l);
    float BoL = dot(shading.bitangent, l);
    float ToH = dot(shading.tangent, h);
    float BoH = dot(shading.bitangent, h);
    
    float D = D_GGX_Anisotropic(pixel.at, pixel.ab, ToH, BoH, NoH);
    float V = V_SmithGGXCorrelated_Anisotropic(pixel.at, pixel.ab, ToV, BoV, ToL, BoL, NoV, NoL);
    vec3  F = F_Schlick(LoH, pixel.f0, pixel.f90);
    return uPhysical == 1 ? (D * V) * F : min((D * V) * F, vec3(1.0));
}

// Select appropriate specular lobe
vec3 specularLobe(PixelParams pixel, ShadingData shading, vec3 h,
        float NoV, float NoL, float NoH, float LoH) {
    if (abs(pixel.anisotropy) > 0.01) {
        return anisotropicLobe(pixel, shading, h, NoV, NoL, NoH, LoH);
    }
    return isotropicLobe(pixel, NoV, NoL, NoH, LoH);
}

// =============================================================================
// Diffuse Lobes
// =============================================================================

// Lambertian diffuse (fast)
vec3 diffuseLobe_Lambert(PixelParams pixel) {
    return pixel.diffuseColor * Fd_Lambert();
}

// Burley diffuse (more accurate for rough surfaces)
vec3 diffuseLobe_Burley(PixelParams pixel, float NoV, float NoL, float LoH) {
    return pixel.diffuseColor * Fd_Burley(NoV, NoL, LoH, pixel.roughness);
}

// Default diffuse lobe - uses Burley for quality
vec3 diffuseLobe(PixelParams pixel, float NoV, float NoL, float LoH) {
#ifdef SE_SURFACE_FAST
    return diffuseLobe_Lambert(pixel);
#else
    return diffuseLobe_Burley(pixel, NoV, NoL, LoH);
#endif
}

// =============================================================================
// Clear Coat Layer
// =============================================================================

float clearCoatLobe(PixelParams pixel, vec3 n, vec3 h, float NoH, float LoH, out float Fcc) {
    // Clear coat uses fixed IOR of 1.5 (4% reflectance)
    float D = D_GGX(NoH, pixel.clearCoatRoughness);
    float V = V_Kelemen(LoH);
    float F = F_Schlick(LoH, 0.04, 1.0) * pixel.clearCoat;
    
    Fcc = F;
    return D * V * F;
}

// =============================================================================
// Sheen Layer (Cloth/Fabric)
// =============================================================================

vec3 sheenLobe(PixelParams pixel, float NoV, float NoL, float NoH) {
    float D = D_Charlie(pixel.sheenRoughness, NoH);
    float V = V_Neubelt(NoV, NoL);
    return (D * V) * pixel.sheenColor;
}

// =============================================================================
// Main Surface Shading
// =============================================================================

vec3 surfaceShading(PixelParams pixel, ShadingData shading, Light light, float occlusion) {
    vec3 h = normalize(shading.view + light.l);
    
    // Ensure minimum values to prevent NaN in BRDF calculations
    float NoV = max(shading.NoV, MIN_N_DOT_V);
    float NoL = saturate(light.NoL);
    float NoH = saturate(dot(shading.normal, h));
    float LoH = max(saturate(dot(light.l, h)), MIN_N_DOT_V);
    
    if (NoL <= 0.0) {
        return vec3(0.0);
    }
    
    // Specular lobe
    vec3 Fr = specularLobe(pixel, shading, h, NoV, NoL, NoH, LoH);
    
    // Diffuse lobe
    vec3 Fd = diffuseLobe(pixel, NoV, NoL, LoH);
    
    // Apply energy compensation for multi-scattering
    vec3 color = Fd + Fr * pixel.energyCompensation;
    
    // Sheen layer (cloth/velvet)
    if (length(pixel.sheenColor) > 0.001) {
        color *= pixel.sheenScaling;
        color += sheenLobe(pixel, NoV, NoL, NoH);
    }
    
    // Clear coat layer
    if (pixel.clearCoat > 0.0) {
        float Fcc;
        float clearCoat = clearCoatLobe(pixel, shading.normal, h, NoH, LoH, Fcc);
        float attenuation = 1.0 - Fcc;
        color *= attenuation;
        color += clearCoat;
    }
    
    // Final light contribution - guard against NaN
    vec3 result = (color * light.colorIntensity.rgb) *
           (light.colorIntensity.w * light.attenuation * NoL * occlusion);

    // Clamp result to reasonable HDR range
    return clamp(result, vec3(0.0), vec3(uPhysical == 1 ? PHYSICAL_MAX_RADIANCE : 10.0));
}

// Simplified surface shading without optional layers
vec3 surfaceShadingSimple(PixelParams pixel, ShadingData shading, Light light, float occlusion) {
    vec3 h = normalize(shading.view + light.l);
    
    // Ensure minimum values to prevent NaN in BRDF calculations
    float NoV = max(shading.NoV, MIN_N_DOT_V);
    float NoL = saturate(light.NoL);
    float NoH = saturate(dot(shading.normal, h));
    float LoH = max(saturate(dot(light.l, h)), MIN_N_DOT_V);
    
    if (NoL <= 0.0) {
        return vec3(0.0);
    }
    
    vec3 Fr = isotropicLobe(pixel, NoV, NoL, NoH, LoH);
    vec3 Fd = diffuseLobe_Lambert(pixel);
    vec3 color = Fd + Fr;
    
    vec3 result = (color * light.colorIntensity.rgb) *
           (light.colorIntensity.w * light.attenuation * NoL * occlusion);
    
    return clamp(result, vec3(0.0), vec3(10.0));
}

#endif // PBR_SHADING_STANDARD_GLSL
