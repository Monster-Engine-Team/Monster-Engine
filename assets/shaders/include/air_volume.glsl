// -----------------------------------------------------------------------------
// The light from round about where the air is (gi::FogGiVolume), for what hangs in it: smoke, dust,
// chips. Two bands of spherical harmonics in a grid fixed to the view, from rays through the lit voxels.
// -----------------------------------------------------------------------------
layout(binding = 43) uniform sampler3D uAirLight;
layout(binding = 44) uniform sampler3D uAirLightDirectional;
uniform int  uAirLightOn;
uniform mat4 uAirLightViewProj;
uniform vec2 uAirLightRange;  // near, far (m ahead of the eye)

// The irradiance over pi on something at p that faces n; `other` where the volume does not reach.
vec3 airLight(vec3 p, vec3 n, vec3 other) {
    if (uAirLightOn == 0) return other;
    vec4 c = uAirLightViewProj * vec4(p, 1.0);
    if (c.w <= 0.0 || c.w >= uAirLightRange.y) return other;
    vec3 at      = clamp(vec3(c.xy / c.w * 0.5 + 0.5, log(max(c.w, uAirLightRange.x) / uAirLightRange.x) / log(uAirLightRange.y / uAirLightRange.x)), vec3(0.0), vec3(1.0));
    vec3 ambient = textureLod(uAirLight, at, 0.0).rgb;
    vec3 towards = textureLod(uAirLightDirectional, at, 0.0).rgb;  // y, z, x
    vec3 tint    = ambient / (dot(ambient, vec3(0.3, 0.59, 0.11)) + 1e-5);
    // The bands hold the light's mean times 0.282095 pi, and what it leans to times 0.488603 pi / 3 (in
    // Unreal's basis: -y, z, -x); a surface takes the mean and two thirds of the lean.
    float lean = -towards.x * n.y + towards.y * n.z - towards.z * n.x;
    vec3  e    = max(ambient * 1.12838 + tint * (1.30294 * lean), ambient * 0.1);
    return mix(e, other, smoothstep(0.85, 1.0, c.w / uAirLightRange.y));
}
