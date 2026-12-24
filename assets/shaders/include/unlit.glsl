// A surface drawn without any light (SceneRenderer::SetUnlit): its own colour, a little darker the more
// it turns from one fixed direction, so that shapes are told apart. What glows is no brighter than white.
vec3 unlitSurface(vec3 base, vec3 normal, vec3 emissive) {
    const vec3 kBright = vec3(0.36, 0.80, 0.48);
    return base * (0.65 + 0.35 * dot(normal, kBright)) + min(emissive, vec3(1.0));
}
