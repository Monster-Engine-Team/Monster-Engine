#ifndef CONTACT_SHADOW_GLSL
#define CONTACT_SHADOW_GLSL
// =============================================================================
// This frame's depth, as the scene's shaders read it (unit 27, bound by
// SceneRenderer::BindLightingExtras), and the shadow of what touches.
// =============================================================================
// A shadow map is a picture from the lamp, a few centimetres to the texel, pushed
// back so that a surface does not shadow itself: where a foot meets the floor, a
// cup the table, the last centimetres of the shadow are missing and the thing
// seems to float. For those a short ray is walked from the point towards the
// light through the depth of the picture itself: what stands in its way there,
// close by, shadows it. Only what is on the screen can (it is the shadow maps'
// work beyond that), and nothing further than uContactShadow from the point.

layout(binding = 27) uniform sampler2D uSsrDepth;  // this frame's depth
uniform mat4  uSsrViewProj;                        // the world to the screen, now
uniform vec4  uSsrProj;                            // x, y: the projection's [2][2] and [3][2] (depth to distance)
uniform float uShadeTurn;                          // which of 8 frames in turn this is, from 1, for the resolve over time to average (0: there is none)
uniform float uContactShadow;                      // m the ray is walked (0: none)

// How far ahead of the eye the depth buffer's value at uv is.
float ssrSceneAhead(vec2 uv) { return uSsrProj.y / (textureLod(uSsrDepth, uv, 0.0).r * 2.0 - 1.0 + uSsrProj.x); }

// How much of a light towards l (the light `reach` m away at most) gets to p past what
// touches it: 1 all of it, 0 none. The caller fades it out where the light only grazes the
// surface: there the ray runs along the surface itself, and its own bumps would speckle it. `steps`: how many along the ray (the sun 10; a lamp, one of
// many, 5).
float contactLit(vec3 p, vec3 n, vec3 l, float reach, int steps) {
    if (uContactShadow <= 0.0) return 1.0;
    vec4  c0    = uSsrViewProj * vec4(p, 1.0);
    float ahead = c0.w;
    if (ahead <= 0.05 || ahead > 30.0) return 1.0;  // too far to see a shadow that short
    float len   = min(uContactShadow, reach * 0.9);
    // Off the surface by what the depth buffer cannot tell apart at this distance.
    vec3  from  = p + n * (0.006 + 0.0025 * ahead);
#ifdef SE_SURFACE_FAST
    // Half the steps, at other places each frame: the resolve over time sees them all.
    if (uShadeTurn > 0.5) steps = (steps + 1) / 2;
    float grain = fract(52.9829189 * fract(dot(gl_FragCoord.xy + 5.588238 * uShadeTurn, vec2(0.06711056, 0.00583715))));
#else
    float grain = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
#endif
    // (The projection is linear: the point t along the ray is at f0 + fl t on the screen, two
    // products for the whole ray instead of one a step.)
    vec4 f0 = uSsrViewProj * vec4(from, 1.0), fl = uSsrViewProj * vec4(l, 0.0);
    for (int i = 0; i < steps; ++i) {
        float t    = len * (float(i) + grain + 0.35) / float(steps);
        vec4  clip = f0 + fl * t;
        if (clip.w <= 0.02) break;
        vec2 at = clip.xy / clip.w * 0.5 + 0.5;
        if (any(lessThan(at, vec2(0.0))) || any(greaterThan(at, vec2(1.0)))) break;
        // Behind what the picture shows there, but not far behind (that is something nearer the
        // eye passing in front, not a thing in the light's way: a ball in front of a wall would
        // lay a dark rim on the wall round itself).
        float behind = clip.w - ssrSceneAhead(at);
        if (behind > 0.004 + 0.002 * ahead && behind < 0.035 + 0.006 * ahead) {
            float along = t / len;
            return along * along * along;  // met close by: dark; near the ray's end: fading out
        }
    }
    return 1.0;
}

#endif
