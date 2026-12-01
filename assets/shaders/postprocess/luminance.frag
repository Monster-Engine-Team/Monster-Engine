#version 430 core

// The log of the scene's luminance, averaged over each of this small target's cells (16 taps a
// cell): its smallest mip is then the picture's mean luminance (the geometric mean, which one
// bright lamp does not pull up).
out vec4 FragColor;
in vec2 vTexCoord;

uniform sampler2D uTexture;
uniform vec2 uCell;  // one cell of this target, in the scene's texture coordinates

void main() {
    float sum = 0.0;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            vec3 c = texture(uTexture, vTexCoord + uCell * (vec2(float(x), float(y)) + 0.5) * 0.25 - uCell * 0.5).rgb;
            if (any(isnan(c)) || any(isinf(c))) c = vec3(0.0);
            sum += log(max(dot(c, vec3(0.2126, 0.7152, 0.0722)), 1e-4));
        }
    }
    // What is looked at counts for more than the top of the picture (the sky, a ceiling): the
    // mean is a weighted one, the weights kept beside it so that the mips average both.
    float weight = mix(1.0, 0.2, smoothstep(0.55, 0.95, vTexCoord.y));
    FragColor = vec4(sum / 16.0 * weight, weight, 0.0, 1.0);
}