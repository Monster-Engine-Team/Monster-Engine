// Light known by its mean (w) and the mean of light times where it comes from (xyz), as two things that have the same:
// an even part and one far light (Sloan 2008, "Extracting conventional lights from SH"). kDistinct of the light is taken
// so, the rest as the first band alone has it: the share with the least error in rooms with one bright window (atom.py).
#ifndef AIR_LIGHT_SPLIT_GLSL
#define AIR_LIGHT_SPLIT_GLSL

const float kDistinct = 0.75;

// Irradiance over pi on something facing n.
float airFacing(vec4 light, vec3 n) {
    float along  = dot(light.xyz, n), strong = min(length(light.xyz), light.w);
    float linear = light.w + 2.0 * along;
    float split  = light.w - strong + 4.0 * max(along, 0.0);
    return max(mix(linear, split, kDistinct), 0.0);
}

// What air that scatters forwards by g (Henyey and Greenstein) sends to the eye that looks along `way`; its phase function
// times 4 pi, whose first band is g.
float airSent(vec4 light, vec3 way, float g) {
    float size   = length(light.xyz), along = dot(light.xyz, way), strong = min(size, light.w);
    float d      = 1.0 + g * g - 2.0 * g * (along / max(size, 1e-20));
    float linear = light.w + 3.0 * g * along;
    float split  = light.w - strong + strong * (1.0 - g * g) / (d * sqrt(d));
    return max(mix(linear, split, kDistinct), 0.0);
}

#endif
