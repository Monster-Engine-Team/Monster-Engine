#version 430 core
// The answer see_through.frag is measured against (post_bench glass): the same pane and picture, thousands of ways a pixel
// sampled face by face, each followed through the depth step by step. Draws uSamples more of them, added up by blending.
out vec4 FragColor;

uniform sampler2D uFront;
uniform sampler2D uBack;
uniform sampler2D uPicture;
uniform sampler2D uDepth;
uniform int       uSamples;
uniform int       uSeed;
#include "glass_view.glsl"
#include "glass_path.glsl"

uint state;
float random() {  // PCG, Jarzynski and Olano 2020
    state = state * 747796405u + 2891336453u;
    uint w = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return float((w >> 22u) ^ w) * 2.3283064365e-10;
}

// Heitz 2018, "Sampling the GGX distribution of visible normals", listing 1.
vec3 visibleNormal(vec3 v, float a) {
    vec3  h = normalize(vec3(a * v.xy, v.z));
    float l = dot(h.xy, h.xy);
    vec3  x = l > 0.0 ? vec3(-h.y, h.x, 0.0) / sqrt(l) : vec3(1.0, 0.0, 0.0), y = cross(h, x);
    float r = sqrt(random()), turn = 6.2831853 * random();
    float t1 = r * cos(turn), t2 = r * sin(turn), s = 0.5 * (1.0 + h.z);
    t2 = (1.0 - s) * sqrt(max(1.0 - t1 * t1, 0.0)) + s * t2;
    vec3 n = t1 * x + t2 * y + sqrt(max(1.0 - t1 * t1 - t2 * t2, 0.0)) * h;
    return normalize(vec3(a * n.xy, max(n.z, 1e-6)));
}

float smithLambda(float c, float a) { return 0.5 * (sqrt(1.0 + a * a * max(1.0 / max(c * c, 1e-9) - 1.0, 0.0)) - 1.0); }

float logGamma(float x) {  // Stirling after a shift by 5
    float shift = 0.0;
    for (int i = 0; i < 5; ++i) shift -= log(x), x += 1.0;
    return shift + (x - 0.5) * log(x) - x + 0.91893853 + 1.0 / (12.0 * x);
}

// Through one rough face; `way` in the face's frame, z against the light. weight 0: it did not come through.
vec3 throughFace(vec3 way, float a, float ratio, inout float weight) {
    vec3  m = visibleNormal(-way, a);
    vec3  o = refract(way, m, ratio);
    if (dot(o, o) == 0.0 || o.z >= 0.0) { weight = 0.0; return way; }
    float c = -dot(way, m), t = -dot(o, m);
    float s = (ratio * c - t) / (ratio * c + t), p = (c - ratio * t) / (c + ratio * t);
    float in_ = smithLambda(-way.z, a), out_ = smithLambda(-o.z, a);
    weight *= (1.0 - 0.5 * (s * s + p * p)) * (1.0 + in_) * exp(logGamma(1.0 + in_) + logGamma(1.0 + out_) - logGamma(2.0 + in_ + out_));
    return o;
}

vec3 follow(vec3 from, vec3 way) {
    const int kSteps = 48;
    way.z = min(way.z, -0.02);
    float near = 1.0 / -from.z, before = 0.0, now = 0.0;
    for (int i = 1; i <= kSteps; ++i) {  // even steps in 1 / distance are even on the screen
        float metres = 1.0 / mix(near, 1e-3, float(i) / float(kSteps));
        now = (metres + from.z) / -way.z;
        vec3 q = from + way * now;
        if (metresAhead(textureLod(uDepth, placeOnScreen(q), 0.0).r) < -q.z) break;
        before = now;
    }
    for (int i = 0; i < 8; ++i) {
        float mid = 0.5 * (before + now);
        vec3  q   = from + way * mid;
        if (metresAhead(textureLod(uDepth, placeOnScreen(q), 0.0).r) < -q.z) now = mid; else before = mid;
    }
    return from + way * now;
}

void main() {
    ivec2 p     = ivec2(gl_FragCoord.xy);
    vec4  front = texelFetch(uFront, p, 0);
    if (front.w <= 0.0) discard;
    state = uint(p.x) * 1973u + uint(p.y) * 9277u + uint(uSeed) * 26699u + 1u;
    random();
    vec2      uv   = gl_FragCoord.xy / uPictureSize;
    GlassPath path = glassPath(front, uBack, uv);
    vec3 z = path.normal, x = normalize(cross(abs(z.y) < 0.9 ? vec3(0, 1, 0) : vec3(1, 0, 0), z)), y = cross(z, x);
    vec3 way = vec3(dot(path.way, x), dot(path.way, y), dot(path.way, z));
    vec4 sum = vec4(0.0);
    for (int i = 0; i < uSamples; ++i) {
        float weight = 1.0;
        vec3  w = throughFace(way, path.alpha, 1.0 / kIndex, weight);
        if (weight > 0.0) w = throughFace(w, path.alpha, kIndex, weight);
        if (weight <= 0.0) continue;
        vec2 at = placeOnScreen(follow(path.from, x * w.x + y * w.y + z * w.z));
        if (metresAhead(textureLod(uDepth, at, 0.0).r) < front.w) continue;  // (what stands before the pane is not behind it)
        sum += weight * vec4(textureLod(uPicture, at, 0.0).rgb, 1.0);
    }
    FragColor = sum;
}
