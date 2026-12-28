#version 430 core
// How near the nearest pane round each place is, by tiles of 32 x 32 pixels; then the least over the tiles about, one way at a time.
out float Out;

uniform sampler2D uSource;  // the panes' facts, then this shader's own
uniform int       uAcross;  // tiles to each side, and up and down; both 0: the first step
uniform int       uUp;

const float kNone = 1e6;
const int   kStep = 8;      // pixels between the 2 x 2 looked at: a pane thinner than this may be missed

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy), last = textureSize(uSource, 0) - 1;
    Out     = kNone;
    if (uAcross + uUp == 0) {
        for (int i = 0; i < 16; ++i) {
            vec4 metres = textureGather(uSource, vec2(min(p * 32 + ivec2(i & 3, i >> 2) * kStep + kStep / 2, last)) / vec2(last + 1), 3);
            metres      = mix(vec4(kNone), metres, greaterThan(metres, vec4(0.0)));
            Out         = min(Out, min(min(metres.x, metres.y), min(metres.z, metres.w)));
        }
        return;
    }
    int   far = uAcross + uUp;
    ivec2 way = uAcross > 0 ? ivec2(1, 0) : ivec2(0, 1);
    for (int i = -far; i <= far; ++i) Out = min(Out, texelFetch(uSource, clamp(p + i * way, ivec2(0), last), 0).x);
}
