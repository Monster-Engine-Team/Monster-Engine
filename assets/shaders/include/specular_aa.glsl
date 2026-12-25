#ifndef SPECULAR_AA_GLSL
#define SPECULAR_AA_GLSL
// A surface whose normal changes within a pixel (a relief map seen from far, a rounded edge) has
// highlights smaller than the pixel: they flicker and spark. The roughness is raised by how much
// the normal turns across the pixel (Kaplanyan and Hill 2016, as Filament does it).
float specularAntiAliasing(float perceptualRoughness, vec3 worldNormal) {
    vec3  du = dFdx(worldNormal), dv = dFdy(worldNormal);
    float variance = 0.25 * (dot(du, du) + dot(dv, dv));
    float a  = perceptualRoughness * perceptualRoughness;
    float a2 = clamp(a * a + min(2.0 * variance, 0.18), 0.0, 1.0);
    return sqrt(sqrt(a2));
}
#endif
