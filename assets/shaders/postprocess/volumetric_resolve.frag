#version 430 core

// The air of this frame, kept over the frames before it (half resolution). volumetric.frag steps
// each ray from a starting point that changes from pixel to pixel and from frame to frame: alone,
// a frame's air is grainy and the grain crawls. Here each texel is laid over what the same point
// of the world was last frame (found again through last frame's view), so that some ten frames'
// grain averages out. What was there last frame is first held inside what this frame has round
// the texel, so that nothing trails behind what moves or what comes out from behind a trunk.

in vec2 vTexCoord;
out vec4 FragColor;

uniform sampler2D uAirTexture;    // this frame's air (rgb scattered light, a what comes through)
uniform sampler2D uHistory;       // the air kept up to last frame
uniform sampler2D uDepthTexture;  // the scene's depth, full resolution
uniform mat4      uInvViewProj;   // this frame's
uniform mat4      uPrevViewProj;  // last frame's
uniform vec2      uAirTexel;      // one texel of the half-resolution targets
uniform float     uKeep;          // the share of the history kept (0: this frame alone)

float linearish(float d) { return 1.0 / max(1.0 - d, 1e-5); }  // grows with distance; enough to compare depths

void main() {
    float depth = texture(uDepthTexture, vTexCoord).r;
    float here  = linearish(depth);

    // This frame round the texel: its mean over the 3 x 3 nearest, each weighed by how near its
    // depth is (the mist in front of a trunk is not the sky's beside it), and the box spanned by
    // those as deep as it (a tenth either way). (With the whole 3 x 3 in the box, the ground just
    // come out from behind the player kept the little air in front of the player: a dark rim
    // trailed round the player as the camera swung.)
    vec4  sum = vec4(0.0), lo = vec4(1e9), hi = vec4(-1e9);
    float total = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec2  uv  = vTexCoord + vec2(float(x), float(y)) * uAirTexel;
            vec4  a   = texture(uAirTexture, uv);
            float d   = linearish(texture(uDepthTexture, uv).r);
            float rel = abs(d - here) / max(here, 1e-3);
            float w   = (x == 0 && y == 0 ? 2.0 : 1.0) / (1e-3 + rel * 24.0);
            sum   += a * w;
            total += w;
            if (rel <= 0.1) {
                lo = min(lo, a);
                hi = max(hi, a);
            }
        }
    }
    vec4 now = sum / max(total, 1e-6);
    if (uKeep <= 0.0) {
        FragColor = now;
        return;
    }

    // Where this point of the world was in last frame's picture.
    vec4 world = uInvViewProj * vec4(vTexCoord * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    world /= world.w;
    vec4 was = uPrevViewProj * world;
    vec2 then = was.w > 0.0 ? was.xy / was.w * 0.5 + 0.5 : vec2(-1.0);
    if (any(lessThan(then, vec2(0.0))) || any(greaterThan(then, vec2(1.0)))) {
        FragColor = now;  // not in last frame's picture
        return;
    }
    vec4 kept = clamp(texture(uHistory, then), lo, hi);
    FragColor = mix(now, kept, uKeep);
}
