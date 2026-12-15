#version 430 core
// Rough glass: a mip blurred one way by a Gaussian of 2 pixels (Unreal's FilterColorCS, its
// kernel of 5 pixels each side, the weights brought to a sum of 1), the depth in alpha with it.
uniform sampler2D uSource;
uniform vec2      uStep;  // one pixel along the way blurred, in uv
out vec4 FragColor;

void main() {
    vec2  uv  = gl_FragCoord.xy / vec2(textureSize(uSource, 0));
    vec4  sum = vec4(0.0);
    float total = 0.0;
    for (int i = -5; i <= 5; ++i) {
        float w = exp(-float(i * i) / (2.0 * 2.0 * 2.0));
        sum += textureLod(uSource, uv + uStep * float(i), 0.0) * w;
        total += w;
    }
    FragColor = sum / total;
}
