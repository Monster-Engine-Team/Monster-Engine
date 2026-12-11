#version 430 core

out vec4 FragColor;
in vec2 vTexCoord;

uniform sampler2D uTexture;
uniform float uThreshold;  // below 0: no threshold, the whole picture is spread
uniform float uSoftKnee;

vec3 prefilter(vec3 c) {
    float brightness = max(c.r, max(c.g, c.b));
    float knee = uThreshold * uSoftKnee;
    float soft = brightness - uThreshold + knee;
    soft = clamp(soft, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee + 0.00001);
    float contribution = max(soft, brightness - uThreshold);
    contribution /= max(brightness, 0.00001);
    return c * contribution;
}

void main() {
    vec3 color = texture(uTexture, vTexCoord).rgb;
    // One pixel that is not a number, or far brighter than anything lit, would be spread into a
    // white spark by the blur that follows.
    if (any(isnan(color)) || any(isinf(color))) color = vec3(0.0);
    color = min(max(color, vec3(0.0)), vec3(24.0));
    FragColor = vec4(uThreshold < 0.0 ? color : prefilter(color), 1.0);
}
