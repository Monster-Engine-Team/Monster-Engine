#version 430 core
// Whole-picture blur (ScreenBlurPass), in three steps chosen by uMode:
//   0: the picture brought down to a quarter of its size, a 4x4 block averaged per texel;
//   1: one Gaussian pass along uDirection, at the quarter size;
//   2: the blurred quarter brought back up over the full picture.

out vec4 FragColor;

in vec2 vTexCoord;

uniform sampler2D uSource;
uniform vec2 uTexelSize;   // one texel of uSource
uniform vec2 uDirection;   // (1, 0) or (0, 1)
uniform float uSigma;      // the Gaussian's deviation, in uSource texels
uniform int uMode;

void main() {
    if (uMode == 0) {
        // Four bilinear taps on texel corners cover the 4x4 block.
        vec2 h = uTexelSize;
        vec4 c = texture(uSource, vTexCoord + vec2(-h.x, -h.y)) + texture(uSource, vTexCoord + vec2(h.x, -h.y))
               + texture(uSource, vTexCoord + vec2(-h.x, h.y)) + texture(uSource, vTexCoord + vec2(h.x, h.y));
        FragColor = c * 0.25;
        return;
    }
    if (uMode == 1) {
        int   reach = int(min(ceil(3.0 * uSigma), 24.0));
        float k     = -0.5 / max(uSigma * uSigma, 1e-4);
        vec4  sum   = texture(uSource, vTexCoord);
        float total = 1.0;
        for (int i = 1; i <= reach; ++i) {
            float w = exp(k * float(i * i));
            vec2  o = uDirection * uTexelSize * float(i);
            sum += (texture(uSource, vTexCoord + o) + texture(uSource, vTexCoord - o)) * w;
            total += 2.0 * w;
        }
        FragColor = sum / total;
        return;
    }
    FragColor = vec4(texture(uSource, vTexCoord).rgb, 1.0);
}
