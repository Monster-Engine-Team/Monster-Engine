#version 430 core
// What is seen through a pane, bent by its shape and spread by its rough faces: kTaps ways out of the lobe, each of the
// same share of the light, each read from the size of the picture whose blur fills the gap to the next (Colbert and
// Krivanek 2007). The ways are the same every frame: nothing to settle, nothing to shimmer.
out vec4 FragColor;

uniform sampler2D uFront;       // glass_facts.glsl, pass 5
uniform sampler2D uBack;        // pass 6
uniform sampler2D uPicture;     // the full picture behind the glass
uniform sampler2D uDepth;       // the scene's, without the glass
uniform sampler2D uBehind;      // behind_pyramid.frag: colour
uniform sampler2D uNearness;
uniform float     uLastSize;    // the smallest size of the pyramid
uniform vec4      uBuilt;       // the pixels it was built of: first corner, last
uniform sampler2D uWide;        // uHalf 0: what uHalf 1 drew
uniform int       uHalf;        // 1: only the wide lobes, at half the size, where nothing finer is lost
#include "glass_view.glsl"
#include "glass_path.glsl"

const int   kTaps       = 8, kWideTaps = 16;
const float kGoldenTurn = 2.39996323;
const float kGapFill    = 0.42;   // a blur's deviation over the root of a way's own area (fitted against the reference)
const float kBaseBlur   = 1.29;   // pixels: the deviation of the pyramid's first size, texel, tent and filter together
const float kWide       = 6.0;    // pixels: a lobe's median radius from which half the size holds it
const float kClear      = 1e-4;   // alpha under which a face is polished

// (Outside, the pyramid holds an older frame.)
vec2 withinBuilt(vec2 uv, float size) {
    vec2 texel = exp2(ceil(size) + 1.0) / uPictureSize, first = max(uBuilt.xy / uPictureSize, 0.0) + texel;
    return clamp(uv, first, max(min(uBuilt.zw / uPictureSize, 1.0) - texel, first));
}

float metresBehind(vec2 uv, float size, float fallback) {
    vec2 near = textureLod(uNearness, withinBuilt(uv, size), size).rg;
    return near.y > 1e-3 ? near.y / max(near.x, 1e-6) : fallback;
}

// Where a way out of the pane meets what stands behind it, given its distance along the axis.
vec3 reach(vec3 from, vec3 way, float metres) { return from + way * (max(metres + from.z, 0.0) / max(-way.z, 0.02)); }

vec4 sharp(vec2 uv, float pane) {
    float metres = metresAhead(textureLod(uDepth, uv, 0.0).r);
    return metres < pane ? vec4(0.0) : vec4(textureLod(uPicture, uv, 0.0).rgb, 1.0);
}

vec4 blurred(vec2 uv, float pixels, float pane) {
    float size = log2(max(pixels, 1e-3) / kBaseBlur);
    size       = min(size, uLastSize);
    if (size >= 0.0) return textureLod(uBehind, withinBuilt(uv, size), size);
    vec4 fine = sharp(uv, pane);
    return size <= -1.0 ? fine : mix(fine, textureLod(uBehind, withinBuilt(uv, 0.0), 0.0), size + 1.0);
}

// How wide the lobe is on the picture, in pixels, and whether half the size is enough.
bool isWide(GlassPath path) {
    if (path.alpha <= kClear) return false;
    vec2  uv     = placeOnScreen(path.from);
    float behind = metresBehind(uv, 2.0, metresAhead(textureLod(uDepth, uv, 0.0).r));
    float away   = max(behind + path.from.z, 0.0) / max(behind, 0.01);
    return glassLobe(path).width.y * away * 0.5 * uProjection[1][1] * uPictureSize.y > kWide;
}

vec4 seeThrough(GlassPath path, float pane, int taps) {
    float behind = metresAhead(textureLod(uDepth, placeOnScreen(path.from), 0.0).r);
    if (path.alpha <= kClear) {
        for (int i = 0; i < 3; ++i) behind = metresAhead(textureLod(uDepth, placeOnScreen(reach(path.from, path.way, behind)), 0.0).r);
        return sharp(placeOnScreen(reach(path.from, path.way, behind)), pane);
    }
    behind = metresBehind(placeOnScreen(path.from), 2.0, behind);
    GlassLobe lobe  = glassLobe(path);
    float     focal = 0.5 * uProjection[1][1] * uPictureSize.y;
    vec4      sum   = vec4(0.0);
    for (int i = 0; i < taps; ++i) {
        float share  = (float(i) + 0.5) / float(taps), turn = float(i) * kGoldenTurn;
        float cut    = 1.0 - share * lobe.tail;
        float radius = sqrt(share * (2.0 - lobe.tail) / cut);
        vec2  slope  = radius * lobe.width * vec2(cos(turn), sin(turn)) + vec2(lobe.shift, 0.0);
        vec3  way    = normalize(path.way + lobe.across * slope.x + lobe.along * slope.y);
        // The way's own area among the slopes: the lobe's inverse, share by share.
        float gap    = kGapFill * sqrt(3.14159265 * (2.0 - lobe.tail) / float(taps) * lobe.width.x * lobe.width.y) / cut;
        float metres = behind;
        for (int k = 0; k < 2; ++k) {
            vec3  hit    = reach(path.from, way, metres);
            float pixels = focal * gap * distance(hit, path.from) / max(-hit.z, 0.01);
            metres = metresBehind(placeOnScreen(hit), clamp(log2(max(pixels, 1e-3) / kBaseBlur), 0.0, uLastSize), metres);
        }
        vec3 hit = reach(path.from, way, metres);
        sum += blurred(placeOnScreen(hit), focal * gap * distance(hit, path.from) / max(-hit.z, 0.01), pane);
    }
    return sum;
}

// The half size between its texels, those of this same pane only. a: 0 where there is none.
vec4 fromHalf(ivec2 p, vec4 front) {
    vec2  at   = (vec2(p) + 0.5) * 0.5 - 0.5;
    ivec2 base = ivec2(floor(at));
    vec4  sum  = vec4(0.0);
    for (int i = 0; i < 4; ++i) {
        ivec2 q      = base + ivec2(i & 1, i >> 1);
        vec2  w      = 1.0 - abs(at - vec2(q));
        float metres = texelFetch(uFront, clamp(q * 2, ivec2(0), textureSize(uFront, 0) - 1), 0).w;
        if (abs(metres - front.w) > 0.02 * front.w) continue;
        vec4 wide = texelFetch(uWide, clamp(q, ivec2(0), textureSize(uWide, 0) - 1), 0);
        sum += (w.x * w.y + 1e-3) * vec4(wide.rgb * wide.a, wide.a);
    }
    return sum;
}

void main() {
    ivec2 p     = ivec2(gl_FragCoord.xy) * (uHalf == 1 ? 2 : 1);
    vec4  front = texelFetch(uFront, p, 0);
    FragColor   = uHalf == 1 ? vec4(0.0) : texelFetch(uPicture, p, 0);
    if (front.w <= 0.0 || metresAhead(texelFetch(uDepth, p, 0).r) < 0.999 * front.w) return;  // no pane, or one behind the scene
    if (uHalf == 0) {
        vec4 wide = fromHalf(p, front);
        if (wide.a > 0.0) { FragColor.rgb = wide.rgb / wide.a; return; }
    }
    GlassPath path = glassPath(front, uBack, (vec2(p) + 0.5) / uPictureSize);
    if (path.alpha <= kClear && !path.bent) return;  // (a flat clear sheet: as it is)
    if (uHalf == 1 && !isWide(path)) return;
    vec4 seen = seeThrough(path, front.w, uHalf == 1 ? kWideTaps : kTaps);
    if (seen.a > 1e-3) FragColor = vec4(seen.rgb / seen.a, uHalf == 1 ? 1.0 : FragColor.a);
}
