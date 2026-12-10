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
uniform mat4      uInvViewProj;
uniform vec3      uCameraPos;
uniform float     uAtmAerialKm;
uniform int       uOn;  // 0: the table was not made this frame

void main() {
    vec3  color = texture(uInput, vTexCoord).rgb;
    float depth = texture(uDepth, vTexCoord).r;
    if (uOn == 0 || depth >= 0.9999995) {
        FragColor = vec4(color, 1.0);
        return;
    }
    vec4  p    = uInvViewProj * vec4(vTexCoord * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    float km   = length(p.xyz / p.w - uCameraPos) * 0.001;
    vec4  air  = textureLod(uAerial, vec3(vTexCoord, sqrt(clamp(km / uAtmAerialKm, 0.0, 1.0))), 0.0);
    // (Nearer than the first slice's middle: the air there, as much less as it is nearer.)
    float first = 0.5 / 32.0;
    float w     = sqrt(clamp(km / uAtmAerialKm, 0.0, 1.0));
    float k     = clamp(w / first, 0.0, 1.0);
    k          *= k;
    FragColor   = vec4(color * mix(1.0, air.a, k) + air.rgb * k, 1.0);
}
