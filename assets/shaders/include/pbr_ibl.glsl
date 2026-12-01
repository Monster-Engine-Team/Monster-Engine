// =============================================================================
// PBR Image-Based Lighting (IBL) Functions - Based on Google's Filament
// =============================================================================
// This file contains functions for evaluating indirect/environment lighting.
// Supports both Spherical Harmonics fallback and HDR cubemaps.
// Include pbr_common.glsl before this file.
// =============================================================================

#ifndef PBR_IBL_GLSL
#define PBR_IBL_GLSL

// -----------------------------------------------------------------------------
// Spherical Harmonics for Diffuse Irradiance (Fallback)
// -----------------------------------------------------------------------------

vec3 irradianceSH(vec3 n, vec3 sh[9]) {
    return sh[0]
         + sh[1] * n.y
         + sh[2] * n.z
         + sh[3] * n.x
         + sh[4] * (n.y * n.x)
         + sh[5] * (n.y * n.z)
         + sh[6] * (3.0 * n.z * n.z - 1.0)
         + sh[7] * (n.z * n.x)
         + sh[8] * (n.x * n.x - n.y * n.y);
}

vec3 defaultAmbient(vec3 n, vec3 skyColor, vec3 groundColor) {
    float skyBlend = n.y * 0.5 + 0.5;
    return mix(groundColor, skyColor, skyBlend);
}

// -----------------------------------------------------------------------------
// Analytical DFG Approximation (Fallback when no LUT)
// -----------------------------------------------------------------------------

vec2 prefilteredDFG_Karis(float NoV, float roughness) {
    vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022);
    vec4 c1 = vec4(1.0, 0.0425, 1.04, -0.04);
    vec4 r = roughness * c0 + c1;
    float a004 = min(r.x * r.x, exp2(-9.28 * NoV)) * r.x + r.y;
    return vec2(-1.04, 1.04) * a004 + r.zw;
}

// -----------------------------------------------------------------------------
// Cubemap IBL Evaluation (Proper HDR-based IBL)
// -----------------------------------------------------------------------------

// Sample DFG LUT texture
vec2 prefilteredDFG_LUT(sampler2D dfgLut, float NoV, float perceptualRoughness) {
    return texture(dfgLut, vec2(NoV, perceptualRoughness)).rg;
}

// Sample prefiltered environment cubemap
vec3 samplePrefilteredEnvMap(samplerCube prefilteredMap, vec3 r, float perceptualRoughness, float maxLod) {
    float lod = perceptualRoughness * maxLod;
    return textureLod(prefilteredMap, r, lod).rgb;
}

// Full IBL evaluation with cubemaps (highest quality)
vec3 evaluateIBL_Cubemap(
    samplerCube irradianceMap,
    samplerCube prefilteredMap,
    sampler2D dfgLut,
    float maxPrefilteredLod,
    vec3 diffuseColor,
    vec3 f0,
    float f90,
    float perceptualRoughness,
    vec3 normal,
    vec3 reflected,
    float NoV,
    float intensity
) {
    // Diffuse IBL from irradiance cubemap
    vec3 irradiance = texture(irradianceMap, normal).rgb;
    vec3 Fd = diffuseColor * irradiance;  // the map holds irradiance / pi (see evaluateIBL_CubemapSplit)
    
    // Specular IBL with split-sum approximation
    vec3 prefilteredColor = samplePrefilteredEnvMap(prefilteredMap, reflected, perceptualRoughness, maxPrefilteredLod);
    vec2 dfg = prefilteredDFG_LUT(dfgLut, NoV, perceptualRoughness);
    vec3 Fr = prefilteredColor * (f0 * dfg.x + f90 * dfg.y);
    
    return (Fd + Fr) * intensity;
}

// The share of the light round it a surface reflects as a mirror does: what a reflection of its
// surroundings (the sky's map, a room's) is multiplied by.
vec3 iblMirrored(sampler2D dfgLut, vec3 f0, float f90, float NoV, float perceptualRoughness) {
    vec2 dfg = prefilteredDFG_LUT(dfgLut, NoV, perceptualRoughness);
    // What one bounce off the microfacets loses the next ones give back: a rough metal is as
    // bright as a smooth one, not darker (Kulla and Conty 2017, as Filament applies it).
    vec3 again = vec3(1.0) + f0 * (1.0 / max(dfg.x + dfg.y, 0.05) - 1.0);
    return (f0 * dfg.x + f90 * dfg.y) * again;
}
// The same, its diffuse and specular parts kept apart (for what takes one's place and not the
// other's: baked light probes).
void evaluateIBL_CubemapSplit(
    samplerCube irradianceMap,
    samplerCube prefilteredMap,
    sampler2D dfgLut,
    float maxPrefilteredLod,
    vec3 diffuseColor,
    vec3 f0,
    float f90,
    float perceptualRoughness,
    vec3 normal,
    vec3 reflected,
    float NoV,
    float intensity,
    out vec3 diffuse,
    out vec3 specular
) {
    // The irradiance map holds the irradiance already divided by pi (a white surface under an even
    // sky is as bright as the sky): the colour times it is the light sent back. (It was divided
    // by pi once more here, and every surface was a third as bright in the sky's light as it is.)
    vec3 irradiance = texture(irradianceMap, normal).rgb;
    diffuse = diffuseColor * irradiance * intensity;
    vec3 prefilteredColor = samplePrefilteredEnvMap(prefilteredMap, reflected, perceptualRoughness, maxPrefilteredLod);
    vec3 mirrored = iblMirrored(dfgLut, f0, f90, NoV, perceptualRoughness);
    specular = prefilteredColor * mirrored * intensity;
    diffuse *= vec3(1.0) - mirrored;                     // and only the rest goes on into it
}

// -----------------------------------------------------------------------------
// Approximate Specular IBL (Fallback without cubemaps)
// -----------------------------------------------------------------------------

vec3 approximateSpecularIBL(vec3 irradiance, vec3 f0, float f90, float NoV, float roughness) {
    vec2 dfg = prefilteredDFG_Karis(NoV, roughness);
    vec3 specularColor = f0 * dfg.x + vec3(f90 * dfg.y);
    float specularAttenuation = 1.0 - roughness * roughness;
    return irradiance * specularColor * specularAttenuation;
}

// -----------------------------------------------------------------------------
// Complete IBL Evaluation (SH Fallback)
// -----------------------------------------------------------------------------

struct IBLDataShader {
    vec3 sh[9];
    float intensity;
};

vec3 evaluateIBL(
    IBLDataShader ibl,
    SurfaceData surface,
    vec3 normal,
    vec3 view,
    vec3 reflected
) {
    float NoV = min(abs(dot(normal, view)) + MIN_N_DOT_V, 1.0);
    vec3 irradiance = irradianceSH(normal, ibl.sh);
    vec3 Fd = surface.diffuseColor * irradiance * Fd_Lambert();
    vec3 Fr = approximateSpecularIBL(irradiance, surface.f0, surface.f90, NoV, surface.roughness);
    return (Fd + Fr) * ibl.intensity;
}

vec3 evaluateIBLSimple(
    SurfaceData surface,
    vec3 normal,
    vec3 view,
    vec3 skyColor,
    vec3 groundColor,
    float intensity
) {
    float NoV = min(abs(dot(normal, view)) + MIN_N_DOT_V, 1.0);
    vec3 irradiance = defaultAmbient(normal, skyColor, groundColor);
    vec3 Fd = surface.diffuseColor * irradiance * Fd_Lambert();
    vec2 dfg = prefilteredDFG_Karis(NoV, surface.roughness);
    vec3 specularColor = surface.f0 * dfg.x + vec3(surface.f90 * dfg.y);
    float specularAttenuation = 1.0 - surface.roughness * surface.roughness * 0.5;
    vec3 Fr = irradiance * specularColor * specularAttenuation;
    return (Fd + Fr) * intensity;
}

#endif // PBR_IBL_GLSL

