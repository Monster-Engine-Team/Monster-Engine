#version 430 core
// =============================================================================
// The air laid over what the world drew (AtmospherePass): each pixel dimmed by
// the air between it and the eye and lit by what that air scatters towards it,
// read from the aerial table at the pixel's distance. Far hills go pale and
// blue, a far shore takes the horizon's colour. The sky's own pixels are left as
// they are: the sky table holds all of its air already.
// =============================================================================
in vec2 vTexCoord;
out vec4 FragColor;

uniform sampler2D uInput;
uniform sampler2D uDepth;
uniform sampler3D uAerial;
uniform sampler3D uLocalAir;
uniform vec2 uLocalRange;  // far, reciprocal log(far/near); zero when no volume
uniform mat4      uInvViewProj;
uniform vec3      uCameraPos;
uniform float     uAtmAerialKm;
uniform int       uOn;  // 0: the table was not made this frame

#include "../include/sky_shelter.glsl"

void main() {
    vec3  color = texture(uInput, vTexCoord).rgb;
    float depth = texture(uDepth, vTexCoord).r;
    if (uOn == 0 || depth >= 0.9999995) {
        FragColor = vec4(color, 1.0);
        return;
    }
    vec4  p    = uInvViewProj * vec4(vTexCoord * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec3 ray = p.xyz / p.w - uCameraPos;
    float km = length(ray) * 0.001;
    vec4  air  = textureLod(uAerial, vec3(vTexCoord, sqrt(clamp(km / uAtmAerialKm, 0.0, 1.0))), 0.0);
    // (Nearer than the first slice's middle: the air there, as much less as it is nearer.)
    float first = 0.5 / 32.0;
    float w     = sqrt(clamp(km / uAtmAerialKm, 0.0, 1.0));
    float k     = clamp(w / first, 0.0, 1.0);
    k          *= k;
    float daylight = daylightShare(ray);
    vec3 localLight = vec3(0.0);
    if (uLocalRange.x > 0.0 && p.w > 0.0) {
        // The planetary table assumes open sky. Integrate the sheltered fraction
        // of the ray inside the local fog grid. Transmission is independent of it.
        float fraction = min(uLocalRange.x * p.w, 1.0);
        float last = 1.0 - log(max(1.0, uLocalRange.x * p.w)) * uLocalRange.y;
        vec3 slices = last + vec3(-1.79175947, -0.69314718, -0.18232156) * uLocalRange.y; // log of segment midpoints
        vec4 a = textureLod(uLocalAir, vec3(vTexCoord, slices.x), 0.0);
        vec4 b = textureLod(uLocalAir, vec3(vTexCoord, slices.y), 0.0);
        vec4 c = textureLod(uLocalAir, vec3(vTexCoord, slices.z), 0.0);
        vec3 covered = clamp(vec3(a.a, b.a, c.a), 0.0, 1.0) * (fraction / 3.0);
        daylight = min(daylight, 1.0 - dot(covered, vec3(1.0)));
        // The volume stores mean radiance times pi * Y00. Scatter the
        // replacement through the planetary optical depth only.
        localLight = (a.rgb * covered.x + b.rgb * covered.y + c.rgb * covered.z) * (1.12837917 * (1.0 - air.a));
    }
    FragColor = vec4(color * mix(1.0, air.a, k) + (air.rgb * daylight + localLight) * k, 1.0);
}
