#version 430 core
// The picture's light by regions: two guided filters of its luminance in stops (He, Sun and Tang 2010), at a
// thirty-second of the size (He and Sun 2015, "Fast guided filter"): one of a surface's texture, over it one of the regions.
#include "../include/local_exposure.glsl"

out vec2 Out;
in vec2  vTexCoord;

uniform sampler2D uSource;
uniform int       uStep;   // 0: down, light and its square; 1: a blur, then the regions' lines, slope and offset; 2: a blur of
                           // those; 3: the texture's lines, unblurred, and the regions' of them
uniform sampler2D uRegions;   // step 3: the regions' lines
uniform float     uOwnSpread; // the variance, in stops squared, at which half of a contrast is taken for texture
uniform vec2      uTexel;  // of the source
uniform float     uSigma;  // in texels of the small picture

// Eight places of a cell of 32 x 32 pixels, one to each of its rows and columns of four. Reading them all was most of
// this pass's time.
vec2 Down() {
    vec2 sum = vec2(0.0);
    for (int i = 0; i < 8; ++i) {
        vec2  place = vec2(float(i) * 4.0 - 14.0, float((i * 3 + 1) % 8) * 4.0 - 14.0);
        float stops = StopsOf(textureLod(uSource, vTexCoord + place * uTexel, 0.0).rgb);
        sum += vec2(stops, stops * stops);
    }
    return sum / 8.0;
}

// A bell of deviation uSigma, two texels a read: the filter between them weighs the pair. x: where, y: how much.
vec2 Pair(int i, int reach) {
    float near = float(2 * i - reach), far = near + 1.0;
    vec2  w    = exp(-0.5 * vec2(near * near, far * far) / (uSigma * uSigma)) * vec2(1.0, float(2 * i + 1 <= 2 * reach));
    return vec2(near + w.y / (w.x + w.y), w.x + w.y);
}

vec2 Blur() {
    int   reach   = min(int(ceil(2.0 * uSigma)), 7);
    vec2  pairs[8];
    for (int i = 0; i <= reach; ++i) pairs[i] = Pair(i, reach);
    vec2  sum     = vec2(0.0);
    float weights = 0.0;
    for (int y = 0; y <= reach; ++y) {
        for (int x = 0; x <= reach; ++x) {
            float w = pairs[x].y * pairs[y].y;
            sum += w * textureLod(uSource, vTexCoord + vec2(pairs[x].x, pairs[y].x) * uTexel, 0.0).rg;
            weights += w;
        }
    }
    return sum / weights;
}

void main() {
    if (uStep == 0) { Out = Down(); return; }
    vec2 mean = Blur();
    if (uStep == 2) { Out = mean; return; }
    float spread = max(mean.y - mean.x * mean.x, 0.0);
    float slope  = spread / (spread + uOwnSpread);
    vec2  region = uStep == 3 ? textureLod(uRegions, vTexCoord, 0.0).rg : vec2(1.0, 0.0);
    Out = vec2(region.x * slope, region.x * mean.x * (1.0 - slope) + region.y);
}
