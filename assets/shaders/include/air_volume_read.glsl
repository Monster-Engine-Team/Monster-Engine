// The light from all round at a place in the air, on something that faces n: gi::AirLight's volume, for shaders
// that draw things hanging in the air. Each channel's texel: xyz the mean of light times where it comes from, w the mean.
#ifndef AIR_VOLUME_READ_GLSL
#define AIR_VOLUME_READ_GLSL

#include "air_volume_grid.glsl"
#include "air_light_split.glsl"

layout(binding = 43) uniform sampler3D uAirRed;
layout(binding = 44) uniform sampler3D uAirGreen;
layout(binding = 45) uniform sampler3D uAirBlue;
uniform int  uAirLightOn;
uniform mat4 uAirLightViewProj;

// Irradiance over pi at p on something facing n; `other` where the volume does not reach.
vec3 airLight(vec3 p, vec3 n, vec3 other) {
    if (uAirLightOn == 0) return other;
    vec4 clip = uAirLightViewProj * vec4(p, 1.0);
    if (clip.w <= 0.0 || clip.w >= uAirSlices.z) return other;
    vec3 at    = vec3(clip.xy / clip.w * 0.5 + 0.5, airSliceOf(clip.w));
    vec3 light = vec3(airFacing(texture(uAirRed, at), n), airFacing(texture(uAirGreen, at), n), airFacing(texture(uAirBlue, at), n));
    return mix(light, other, smoothstep(0.85, 1.0, clip.w / uAirSlices.z));
}

#endif
