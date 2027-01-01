#ifndef SPECULAR_AA_GLSL
#define SPECULAR_AA_GLSL
// A surface whose normal changes within a pixel (a relief map seen from far, a rounded edge) has
// highlights smaller than the pixel: they flicker and spark. The roughness is raised by how much
// the normal turns across the pixel (Kaplanyan and Hill 2016, as Filament does it).
const float kMostWidened = 0.18;

float specularAntiAliasing(float perceptualRoughness, vec3 worldNormal) {
    vec3  du = dFdx(worldNormal), dv = dFdy(worldNormal);
    // Second moment of a uniform pixel footprint, integrated from -0.5 to 0.5.
    float variance = (1.0 / 12.0) * (dot(du, du) + dot(dv, dv));
    float a  = perceptualRoughness * perceptualRoughness;
    float a2 = clamp(a * a + min(2.0 * variance, kMostWidened), 0.0, 1.0);
    return sqrt(sqrt(a2));
}

// A voxel of leaves has one normal, though it stands for leaves turned every way: as rough as theirs come out, each
// smaller than a pixel. `share`: v_Share2, for a voxel less than 0 by how many ways they are turned.
float specularAntiAliasing(float perceptualRoughness, vec3 worldNormal, float share) {
    if (share >= 0.0) return specularAntiAliasing(perceptualRoughness, worldNormal);
    float a = perceptualRoughness * perceptualRoughness;
    return sqrt(sqrt(min(a * a - share * kMostWidened, 1.0)));
}
#endif
