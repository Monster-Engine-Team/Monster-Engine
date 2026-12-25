#version 430 core
// The picture's light by regions: a guided filter of its luminance in stops by itself (He, Sun and Tang 2010), at a
// thirty-second of the size (He and Sun 2015, "Fast guided filter"). Steps in uStep, one draw each.
#include "../include/local_exposure.glsl"

out vec2 Out;
in vec2  vTexCoord;

uniform sampler2D uSource;
uniform int       uStep;   // 0: down, light and its square; 1: a blur, then the line's slope and offset; 2: a blur of those
uniform vec2      uTexel;  // of the source
uniform float     uSigma;  // in texels of the small picture

// The variance, in stops squared, at which half of a region's contrast is taken for its own texture (0.7 stops either side).
const float kOwnSpread = 0.5;

// Eight places of a cell of 32 x 32 pixels, one to each of its rows and columns of four. Reading them
// all was most of this pass's time, and a region is over a hundred cells.
vec2 Down() {
    vec2 sum = vec2(0.0);
    for (int i = 0; i < 8; ++i) {
        vec2  place = vec2(float(i) * 4.0 - 14.0, float((i * 3 + 1) % 8) * 4.0 - 14.0);
        float stops = StopsOf(textureLod(uSource, vTexCoord + place * uTexel, 0.0).rgb);
        sum += vec2(stops, stops * stops);
    }
    return sum / 8.0;
}

vec2 Blur() {
    int   reach   = int(ceil(2.5 * uSigma));
    vec2  sum     = vec2(0.0);
    float weights = 0.0;
    for (int y = -reach; y <= reach; ++y)
        for (int x = -reach; x <= reach; ++x) {
            float w = exp(-0.5 * float(x * x + y * y) / (uSigma * uSigma));
            sum += w * textureLod(uSource, vTexCoord + vec2(x, y) * uTexel, 0.0).rg;
            weights += w;
        }
    return sum / weights;
}

void main() {
    if (uStep == 0) { Out = Down(); return; }
    vec2 mean = Blur();
    if (uStep == 2) { Out = mean; return; }
    float spread = max(mean.y - mean.x * mean.x, 0.0);
    float slope  = spread / (spread + kOwnSpread);
    Out = vec2(slope, mean.x * (1.0 - slope));
}
