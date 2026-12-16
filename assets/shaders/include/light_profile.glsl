#ifndef LIGHT_PROFILE_GLSL
#define LIGHT_PROFILE_GLSL
// =============================================================================
// A lamp's light profile (SceneRenderer::SetLightProfile; Unreal's IES profiles,
// IESLightProfilesCommon.ush): its light by direction, as a share of its intensity.
// One layer of uLightProfiles each: across, the angle off the lamp's axis, 0 to 180
// degrees (Unreal's asin(dot(ToLight, Direction)) / PI + 0.5); down, the angle round
// the axis, from the side square to the axis and world up (repeating).
// =============================================================================

layout(binding = 40) uniform sampler2DArray uLightProfiles;

float lightProfile(float layer, vec3 axis, vec3 fromLight) {
    float c    = clamp(dot(axis, fromLight), -1.0, 1.0);
    vec3  side = cross(vec3(0.0, 1.0, 0.0), axis);
    side       = dot(side, side) > 1e-6 ? normalize(side) : vec3(1.0, 0.0, 0.0);
    vec3  up   = cross(axis, side);
    float x = dot(fromLight, side), y = dot(fromLight, up);
    float turn = abs(x) + abs(y) > 1e-7 ? atan(y, x) : 0.0;  // (on the axis: any)
    return textureLod(uLightProfiles, vec3(acos(c) / 3.14159265, turn / 6.2831853 + 0.5, layer), 0.0).r;
}

#endif
