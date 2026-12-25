#version 430 core
// A square round each ghost of each light. A ghost is what one opening of the lens lets through, seen on the film: a ray at
// height h at the front, of the light's slope s, lands at onSensor.x h + onSensor.y s.
flat out vec3  vLight;
flat out vec2  vSlope;
flat out vec2  vOnSensor;
flat out float vSpread;  // of the light's slopes
flat out int   vGhost;
out vec2       vAt;      // on the film, millimetres from its middle

uniform sampler2D uLight;  // lens_lights.frag, step 2
uniform sampler2D uPlace;
uniform sampler2D uLens;   // a row a ghost: on the sensor and how many openings; what the mirrors leave; the openings
uniform int       uLights;
uniform vec2      uFrame;  // the film, millimetres
uniform float     uFocal;
uniform float     uPixel;  // millimetres
uniform vec3      uGain;

const vec2 kCorners[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));

void main() {
    int  light = gl_InstanceID % uLights;
    vec4 shine = texelFetch(uLight, ivec2(light, 0), 0), place = texelFetch(uPlace, ivec2(light, 0), 0);
    vGhost     = gl_InstanceID / uLights;
    vec4 lands = texelFetch(uLens, ivec2(0, vGhost), 0), opening = texelFetch(uLens, ivec2(2, vGhost), 0);
    // A ghost in focus is a point: no smaller than two pixels, its light spread over them.
    float bundle = opening.z / max(abs(opening.x), 1e-4), least = 2.0 * uPixel / bundle;
    vOnSensor    = vec2(lands.x < 0.0 ? min(lands.x, -least) : max(lands.x, least), lands.y);
    vSlope       = (place.xy - 0.5) * uFrame / uFocal;
    vSpread      = sqrt(2.0 * place.z) * uFrame.x / uFocal;
    vLight       = shine.rgb * texelFetch(uLens, ivec2(1, vGhost), 0).rgb * uGain / (vOnSensor.x * vOnSensor.x);
    vec2  middle = vSlope * (vOnSensor.y - vOnSensor.x * opening.y / opening.x);
    float reach  = bundle * abs(vOnSensor.x) + abs(vOnSensor.y - vOnSensor.x * opening.y / opening.x) * vSpread + 2.0 * uPixel;
    vAt          = middle + kCorners[gl_VertexID] * reach;
    gl_Position  = shine.a > 0.0 ? vec4(vAt / (0.5 * uFrame), 0.0, 1.0) : vec4(2.0, 2.0, 2.0, 1.0);
}
