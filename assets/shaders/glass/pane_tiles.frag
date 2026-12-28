#version 430 core
// How near the nearest pane round each place is, by tiles of 32 x 32 pixels; then the least over the tiles about.
out float Out;

uniform sampler2D uSource;  // the panes' facts, then this shader's own
uniform int       uSpread;  // tiles to each side, 0: the first step

const float kNone = 1e6;
const int   kStep = 4;      // pixels between the places looked at: a pane thinner than this may be missed

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy), last = textureSize(uSource, 0) - 1;
    Out     = kNone;
    if (uSpread == 0) {
        for (int i = 0; i < 64; ++i) {
            float d = texelFetch(uSource, min(p * 32 + ivec2(i & 7, i >> 3) * kStep + kStep / 2, last), 0).w;
            if (d > 0.0) Out = min(Out, d);
        }
        return;
    }
    for (int y = -uSpread; y <= uSpread; ++y)
        for (int x = -uSpread; x <= uSpread; ++x) Out = min(Out, texelFetch(uSource, clamp(p + ivec2(x, y), ivec2(0), last), 0).x);
}
