#version 430 core

// The blur of a camera that moves while its shutter is open: each point of the picture is smeared
// along the way it went since the last frame (worked out from its depth and the two views), for
// the share of the frame the shutter is open. The camera's own movement only: what moves by
// itself in front of a still camera stays sharp.

in vec2 vTexCoord;
out vec4 FragColor;

layout(binding = 0) uniform sampler2D uScene;
layout(binding = 1) uniform sampler2D uDepth;
uniform mat4  uInvViewProj, uPrevViewProj;
uniform float uShutter;  // the share of the frame the shutter is open (0.5: a film camera's)
uniform float uKeepCentre;  // 0: everywhere. 1: none in the middle of the picture, all of it towards the edges

void main() {
    float depth = textureLod(uDepth, vTexCoord, 0.0).r;
    vec4  wp    = uInvViewProj * vec4(vTexCoord * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec4  was   = uPrevViewProj * vec4(wp.xyz / wp.w, 1.0);
    vec3  here  = textureLod(uScene, vTexCoord, 0.0).rgb;
    if (was.w <= 0.01) {
        FragColor = vec4(here, 1.0);
        return;
    }
    vec2  gone = (vTexCoord - (was.xy / was.w * 0.5 + 0.5)) * uShutter;
    // (From a little under the middle: that is where what the camera follows is.)
    vec2  off  = (vTexCoord - vec2(0.5, 0.44)) * vec2(1.0, 1.25);
    gone *= mix(1.0, smoothstep(0.20, 0.58, length(off)), clamp(uKeepCentre, 0.0, 1.0));
    float len  = length(gone);
    // Less than a pixel: sharp. No smear longer than a twentieth of the picture.
    vec2 pixel = 1.0 / vec2(textureSize(uScene, 0));
    if (len < pixel.x) {
        FragColor = vec4(here, 1.0);
        return;
    }
    gone *= min(1.0, 0.05 / len);
    float grain = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    vec3  sum   = vec3(0.0);
    const int kTaps = 9;
    for (int i = 0; i < kTaps; ++i) {
        float t = (float(i) + grain) / float(kTaps) - 0.5;
        sum += textureLod(uScene, clamp(vTexCoord + gone * t, vec2(0.0), vec2(1.0)), 0.0).rgb;
    }
    sum /= float(kTaps);
    if (any(isnan(sum)) || any(isinf(sum))) sum = here;
    FragColor = vec4(sum, 1.0);
}
