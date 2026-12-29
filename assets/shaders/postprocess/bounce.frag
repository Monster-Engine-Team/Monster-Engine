#version 430 core

// =============================================================================
// Light bounced off what the baked light does not know: whatever moves (a car, a
// person, a door) and whatever stands where nothing was baked. At half the
// resolution: from each point a few rays through the picture's own depth, a
// couple of metres at most; where one meets such a surface, the light that
// surface sent out in the last frame comes back along it. What is baked is not
// taken again (its bounce is in the baked map and the probes already: the
// G-buffer's albedo says in its alpha which is which).
// The result is grainy, a few rays to the point: bounce_blur.frag smooths it.
// =============================================================================

#include "../include/traced_shadow.glsl"

vec2 probeOct(vec3 d) {
    d /= max(abs(d.x) + abs(d.y) + abs(d.z), 1e-9);
    vec2 e = d.xy;
    if (d.z < 0.0) e = (vec2(1.0) - abs(d.yx)) * vec2(d.x >= 0.0 ? 1.0 : -1.0, d.y >= 0.0 ? 1.0 : -1.0);
    return e * 0.5 + 0.5;
}
#include "../include/local_gi.glsl"

in vec2 vTexCoord;
out vec4 FragColor;

layout(binding = 0) uniform sampler2D uDepth;    // this frame's depth
layout(binding = 1) uniform sampler2D uNormal;   // its normals (world)
layout(binding = 2) uniform sampler2D uAlbedo;   // a: 1 where the surface's own bounce is not baked
layout(binding = 3) uniform sampler2D uHistory;  // the last frame's picture, before the lens
uniform mat4  uViewProj, uInvViewProj, uPrevViewProj;
uniform vec4  uProj;   // x, y: the projection's [2][2] and [3][2]
uniform float uReach;  // m a ray goes
uniform float uSkipGround;  // 1: what faces up is left out (the ground's bounce is given whole, by uGroundBounce)
// A moving light whose bounce off what stands still the probes give already (LocalGiPass): what it
// lights there is not taken again from the picture. xyz where, w m it reaches (0: none); xyz the
// way it points, w the cosine of its cone.
uniform vec4  uGiLightPos, uGiLightDir;
// 1: those probes also follow that light on off what stands still, every bounce (LocalGiPass's
// feedback): what they light there (local_gi.glsl) is not taken again either.
uniform int   uGiTake;

const int   kRays  = 6;
const int   kSteps = 6;
const float kPi    = 3.14159265;

float ahead(vec2 uv) { return uProj.y / (textureLod(uDepth, uv, 0.0).r * 2.0 - 1.0 + uProj.x); }

void main() {
    float depth = textureLod(uDepth, vTexCoord, 0.0).r;
    if (depth >= 0.99999) {
        FragColor = vec4(0.0);
        return;
    }
    vec4  wp   = uInvViewProj * vec4(vTexCoord * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec3  p    = wp.xyz / wp.w;
    vec3  n    = normalize(textureLod(uNormal, vTexCoord, 0.0).xyz);
    float here = (uViewProj * vec4(p, 1.0)).w;
    if (here > 40.0 || any(isnan(n))) {
        FragColor = vec4(0.0);
        return;
    }
    vec3  t     = normalize(abs(n.y) < 0.95 ? cross(n, vec3(0.0, 1.0, 0.0)) : cross(n, vec3(1.0, 0.0, 0.0)));
    vec3  b     = cross(n, t);
    float grain = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    vec3  from  = p + n * (0.012 + 0.004 * here);
    vec3  sum   = vec3(0.0);
    for (int k = 0; k < kRays; ++k) {
        // Spread as the cosine: each ray then weighs the same.
        float u   = (float(k) + 0.5) / float(kRays);
        float phi = 2.0 * kPi * (float(k) * 0.618034 + grain);
        float r   = sqrt(u);
        vec3  d   = t * (r * cos(phi)) + b * (r * sin(phi)) + n * sqrt(1.0 - u);
        for (int i = 0; i < kSteps; ++i) {
            float s    = uReach * pow((float(i) + 0.5 + 0.5 * grain) / float(kSteps), 1.5);
            vec3  q    = from + d * s;
            vec4  clip = uViewProj * vec4(q, 1.0);
            if (clip.w <= 0.05) break;
            vec2 at = clip.xy / clip.w * 0.5 + 0.5;
            if (any(lessThan(at, vec2(0.0))) || any(greaterThan(at, vec2(1.0)))) break;
            float behind = clip.w - ahead(at);
            if (behind < 0.01 + 0.004 * here) continue;
            if (behind > 0.30 + 0.02 * here) continue;  // something nearer the eye, passing in front
            // Met. A surface whose bounce is not baked, facing this way: the light it gave.
            // (A mirror is left out: what it shows on the screen is what the eye sees in it, a lamp
            // or the sky, not light it sends this way.)
            vec4 nm  = textureLod(uNormal, at, 0.0);
            vec3 met = normalize(nm.xyz);
            if (textureLod(uAlbedo, at, 0.0).a > 0.5 && nm.w < 1.5 && dot(met, d) < 0.15 && (uSkipGround < 0.5 || met.y < 0.85)) {
                vec3 taken = vec3(0.0);
                if (uGiLightPos.w > 0.0) {
                    // The surface met, where the picture has it: in the light's cone and standing
                    // still (a ray from here meets something still within a hand of it)?
                    vec4  mw  = uInvViewProj * vec4(at * 2.0 - 1.0, textureLod(uDepth, at, 0.0).r * 2.0 - 1.0, 1.0);
                    vec3  m   = mw.xyz / mw.w, lm = m - uGiLightPos.xyz, to = m - from;
                    float far = length(lm), len = length(to);
                    bool  cone = far < uGiLightPos.w && dot(lm, uGiLightDir.xyz) > uGiLightDir.w * far;
                    if ((cone || uGiTake != 0) && len > 1e-3) {
                        float still = closestStatic(from, to / len, len + 0.1);
                        if (still < len + 0.099 && still > len - 0.15) {
                            if (cone) break;
                            // Out of the cone: what the probes light it with is theirs to send on.
                            vec3 facing, mirrored;
                            localGi(m, met, met, facing, mirrored);
                            taken = textureLod(uAlbedo, at, 0.0).rgb * facing * (1.0 / kPi);
                        }
                    }
                }
                vec4 was = uPrevViewProj * vec4(q, 1.0);
                vec2 uv  = was.xy / max(was.w, 1e-4) * 0.5 + 0.5;
                if (was.w > 0.05 && all(greaterThan(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)))) {
                    vec3 light = max(textureLod(uHistory, uv, 0.0).rgb - taken, vec3(0.0));
                    if (!any(isnan(light)) && !any(isinf(light))) sum += min(light, vec3(6.0));
                }
            }
            break;
        }
    }
    FragColor = vec4(sum * (kPi / float(kRays)), 1.0);
}
