#version 430 core
// How often each pixel was drawn, as colours, with their key bottom left (engine/renderer/OverdrawView.h).
layout(std430, binding = 0) readonly buffer Counts { uvec4 head; uvec2 counts[]; };  // engine/gfx/Overdraw.h: OverdrawCounts

uniform int  uShow;  // 0 shaded, 1 layers, 2 written, 3 lanes
uniform int  uKey;   // 1: with the key
uniform vec2 uSize;

out vec4 oColour;

const int   kSteps = 8;  // as OverdrawPass::shadedTimes has them; the colours: as OverdrawView::Colour
const vec3  kColours[kSteps] = vec3[](vec3(0.16, 0.10, 0.22), vec3(0.05, 0.16, 0.55), vec3(0.00, 0.55, 0.75), vec3(0.10, 0.65, 0.20),
                                      vec3(0.95, 0.88, 0.15), vec3(0.98, 0.52, 0.08), vec3(0.85, 0.08, 0.08), vec3(1.0));
const int   kLast[kSteps] = int[](0, 1, 2, 3, 4, 8, 16, 17);  // the most of each step; the last: or more
const float kCell = 34.0, kDot = 3.0;                         // the key's, in pixels

int stepOf(uint n) { return n <= 4u ? int(n) : n <= 8u ? 5 : n <= 16u ? 6 : 7; }

// 3 x 5 dots a digit, the top row in the highest bits.
bool digit(int d, ivec2 at) {
    const int kDigits[10] = int[](0x7B6F, 0x2C97, 0x73E7, 0x73CF, 0x5BC9, 0x79CF, 0x79EF, 0x7249, 0x7BEF, 0x7BCF);
    if (at.x < 0 || at.x > 2 || at.y < 0 || at.y > 4) return false;
    return ((kDigits[d] >> (at.y * 3 + 2 - at.x)) & 1) == 1;
}

bool key(vec2 p, out vec3 colour) {
    const vec2 q = p - vec2(16.0);
    if (q.x < 0.0 || q.y < 0.0 || q.x >= kCell * float(kSteps) || q.y >= kCell) return false;
    const int s = int(q.x / kCell);
    colour = kColours[s];
    const ivec2 dot_ = ivec2(floor((mod(q, kCell) - vec2(5.0, 9.0)) / kDot));
    const int   n    = kLast[s];
    const bool  ink  = n >= 10 ? digit(n / 10, dot_) || digit(n % 10, dot_ - ivec2(4, 0)) : digit(n, dot_ - ivec2(2, 0));
    if (ink) colour = s == 4 || s == 5 || s == 7 ? vec3(0.0) : vec3(1.0);
    return true;
}

void main() {
    vec3 colour;
    if (uKey == 1 && key(gl_FragCoord.xy, colour)) {
        oColour = vec4(colour, 1.0);
        return;
    }
    oColour = vec4(0.0, 0.0, 0.0, 1.0);
    if (head.x == 0u) return;
    const vec2 target = vec2(head.xy);  // the whole of it, in the middle of the window
    const vec2 at     = (gl_FragCoord.xy - 0.5 * uSize) * max(target.x / uSize.x, target.y / uSize.y) + 0.5 * target;
    if (any(lessThan(at, vec2(0.0))) || any(greaterThanEqual(at, target))) return;
    const uvec2 c = counts[uint(at.x) + uint(at.y) * head.x];
    if (c.x == 0u) return;
    const uint n = uShow == 0 ? c.x >> 16 : uShow == 1 ? c.x & 0xffffu : uShow == 2 ? c.y & 0xffffu : ((c.y >> 16) + 1u) / 3u;
    oColour = vec4(kColours[stepOf(n)], 1.0);
}
