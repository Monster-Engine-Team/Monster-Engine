#ifndef SUN_SHADOW_GLSL
#define SUN_SHADOW_GLSL
// =============================================================================
// The sun's shadow, from the cascades (SceneRenderer, CascadedShadowMap): six
// maps of the scene's depth seen from the sun, each covering more ground than
// the one before, the first the finest.
//
// The maps hold the side of everything that faces the sun. (They held the far
// side: a wall's shadow then began at its inner face, and where the wall met
// another, or a ball the floor, light and shadow stood at the same depth and a
// line of light came through.) What keeps a lit surface from shading itself is
// worked out from the surface: its own depth at each texel read, from the way
// it slopes away from the sun.
//
// The shadow's edge is as wide as the thing that casts it is far from the
// surface (the sun is not a point): sharp at a post's foot, soft at its top's
// shadow. First what stands in the way round the point is looked for, and how
// far in front of the surface it is; then the edge is filtered that wide.
// Where nothing is in the way, or everything, the answer is known after the
// first step and the second is not taken.
// =============================================================================
#include "sun_reach.glsl"
#include "pass_facts.glsl"
SE_PASS_FACT(int, uUseCSM, 1);
layout(binding = 12) uniform sampler2DArray uShadowCascades;
uniform mat4  uCascadeMatrices[6];  // (CascadedShadowMap.h: CASCADE_COUNT)
uniform float uCascadeSplits[6];
uniform int   uSunCascades;         // how many there are: the near four, or the far ones too
#ifdef SE_SURFACE_FAST
// The maps' own axes in the world, the same for a whole frame (SceneRenderer::SendCascades): across,
// up and into each, of length 1; w: the metres a texel covers, then the depth a metre in is.
uniform vec4  uCascadeAcross[6];
uniform vec4  uCascadeUp[6];
uniform vec4  uCascadeInto[6];
#endif
uniform float uSunSoftness;  // the tangent of the sun's half angle, as it softens a shadow's edge (0: 0.012)

int getCascadeIndex(float viewDepth) {
    for (int i = 0; i < 4; i++) {
        if (viewDepth < uCascadeSplits[i]) return i;
    }
    return 3;
}

// The four texels round uv, each 1 where something stands nearer the sun than depth z, weighted
// as the hardware filters a texture.
float sunTap(vec2 uv, float layer, float z, vec2 size) {
    vec2 t = uv * size - 0.5;
    vec2 f = fract(t);
    vec4 d = textureGather(uShadowCascades, vec3((floor(t) + 1.0) / size, layer), 0);
    vec4 s = step(d, vec4(z));
    return mix(mix(s.w, s.z, f.x), mix(s.x, s.y, f.x), f.y);
}

// How much of the sun is hidden at worldPos (0 none, 1 all), for a surface facing `normal`.
// (`viewDepth` is not used: the finest cascade that covers the point is the one read.)
float CalculateCascadedShadow(vec3 worldPos, float viewDepth, vec3 normal, vec3 lightDir) {
    float ndotl = dot(normal, lightDir);
    if (ndotl <= 0.0) return 1.0;  // faces away: the sun does not reach it anyway
    if (sunReachDark(vec4(worldPos, 0.05))) return 1.0;  // under a roof: no map read
    vec2 size = vec2(textureSize(uShadowCascades, 0).xy);
    for (int c = 0; c < uSunCascades; ++c) {
        mat4  M     = uCascadeMatrices[c];
#ifdef SE_SURFACE_FAST
        vec3  axisU = uCascadeAcross[c].xyz, axisV = uCascadeUp[c].xyz, axisZ = uCascadeInto[c].xyz;
        float texel = uCascadeAcross[c].w, depthPerMetre = uCascadeInto[c].w;
#else
        // The map's own axes in the world (it is an orthographic view): across, up, and into it.
        vec3  axisU = vec3(M[0][0], M[1][0], M[2][0]), axisV = vec3(M[0][1], M[1][1], M[2][1]), axisZ = vec3(M[0][2], M[1][2], M[2][2]);
        float texel = 2.0 / (length(axisU) * size.x);  // m a texel covers
        float depthPerMetre = 0.5 * length(axisZ);     // depth a metre into the map is
        axisU = normalize(axisU), axisV = normalize(axisV), axisZ = normalize(axisZ);
#endif
        float sinl  = sqrt(max(1.0 - ndotl * ndotl, 0.0));
        vec3  p     = worldPos + normal * (texel * (0.6 + 1.4 * sinl));
        vec4  clip  = M * vec4(p, 1.0);
        vec3  uvz   = clip.xyz / clip.w * 0.5 + 0.5;
        vec2  room  = 10.0 / size;  // for the widest filter
        if (uvz.z <= 0.0 || uvz.z >= 1.0 || any(lessThan(uvz.xy, room)) || any(greaterThan(uvz.xy, vec2(1.0) - room))) continue;
        float layer = float(c);
        // The surface's own depth a texel across and a texel up: what it is compared with there.
        float nz    = min(dot(normal, axisZ), -0.12);
        vec2  slope = -vec2(dot(normal, axisU), dot(normal, axisV)) / nz * (texel * depthPerMetre);
        float z     = uvz.z - texel * 0.35 * depthPerMetre;

#ifdef SE_SURFACE_FAST
        // With a resolve over time: the same two steps from 4 and 6 places on a disc, turned by
        // the pixel and the frame, in place of 9 and 16.
        if (uShadeTurn > 0.5) {
            float lean  = 0.7 * (abs(slope.x) + abs(slope.y));
            float reach = clamp(0.06 / texel, 1.5, 6.0);
            float turn  = 6.2831853 * fract(52.9829189 * fract(dot(gl_FragCoord.xy + 5.588238 * uShadeTurn, vec2(0.06711056, 0.00583715))));
            vec2  o     = vec2(cos(turn), sin(turn));
            float count = 0.0, depthSum = 0.0;
            for (int i = 0; i < 4; ++i) {
                vec2 q = o * (reach * 1.2 * sqrt((float(i) + 0.5) / 4.0));
                vec4 d = textureGather(uShadowCascades, vec3(uvz.xy + q / size, layer), 0);
                vec4 s = step(d, vec4(z + dot(q, slope) - lean));
                count    += dot(s, vec4(1.0));
                depthSum += dot(s, d);
                o = vec2(dot(o, vec2(-0.737369, -0.675490)), dot(o, vec2(0.675490, -0.737369)));  // the golden angle on
            }
            if (count < 0.5) return 0.0;
            float shadow = 1.0;
            if (count < 15.5) {
                float gap  = max(z - depthSum / count, 0.0) / depthPerMetre;
                float soft = uSunSoftness > 0.0 ? uSunSoftness : 0.012;
                float r    = clamp(gap * soft / texel, 1.0, reach);
                float sum  = 0.0;
                for (int i = 0; i < 6; ++i) {
                    vec2 q = o * (r * 1.13 * sqrt((float(i) + 0.5) / 6.0));
                    sum += sunTap(uvz.xy + q / size, layer, z + dot(q, slope) - lean, size);
                    o = vec2(dot(o, vec2(-0.737369, -0.675490)), dot(o, vec2(0.675490, -0.737369)));
                }
                shadow = sum / 6.0;
            }
            if (c == uSunCascades - 1) {
                vec2 a = abs(uvz.xy * 2.0 - 1.0);
                shadow *= 1.0 - smoothstep(0.9, 1.0, max(a.x, a.y));
            }
            return shadow;
        }
#endif

        // 1. What stands in the way within `reach` texels, and its mean depth.
        float reach = clamp(0.09 / texel, 1.5, 9.0);
        float count = 0.0, depthSum = 0.0;
        // A static disc avoids aligned sampling gaps on distant foliage shadows.
        float turn = 6.2831853 * fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
        vec2 axis = vec2(cos(turn), sin(turn));
        const mat2 spin = mat2(-0.737369, 0.675490, -0.675490, -0.737369);
        float lean = 0.7 * (abs(slope.x) + abs(slope.y));
        for (int i = 0; i < 9; ++i) {
            vec2 o = axis * (reach * sqrt(float(i) * 0.125));
            vec4 d = textureGather(uShadowCascades, vec3(uvz.xy + o / size, layer), 0);
            vec4 s = step(d, vec4(z + dot(o, slope) - lean));
            count    += dot(s, vec4(1.0));
            depthSum += dot(s, d);
            axis = spin * axis;
        }
        if (count < 0.5) return 0.0;
        float shadow = 1.0;
        if (count < 35.5) {
            // 2. The edge, as wide as what casts it is far.
            float gap  = max(z - depthSum / count, 0.0) / depthPerMetre;  // m from what shades to the surface
            float soft = uSunSoftness > 0.0 ? uSunSoftness : 0.012;
            float r    = clamp(gap * soft / texel, 1.0, reach);
            float sum  = 0.0;
            for (int i = 0; i < 16; ++i) {
                vec2 o = axis * (r * sqrt((float(i) + 0.5) / 16.0));
                sum += sunTap(uvz.xy + o / size, layer, z + dot(o, slope) - lean, size);
                axis = spin * axis;
            }
            shadow = sum / 16.0;
        }
        if (c == uSunCascades - 1) {  // the last map ends: its shadow fades out over its last tenth
            vec2 a = abs(uvz.xy * 2.0 - 1.0);
            shadow *= 1.0 - smoothstep(0.9, 1.0, max(a.x, a.y));
        }
        return shadow;
    }
    return 0.0;
}

// The sun through glass (SceneRenderer::RenderGlassShadows): for each cascade, what the panes
// between the sun and a point let through (multiplied pane by pane) and the nearest pane's depth
// in the map. The light that reaches a point behind glass is coloured and dimmed by it; nothing
// changes in front of the glass. (Our own: Unreal's raster shadows leave translucent glass out.)
#ifdef SE_FEW_TEXTURES
vec3 SunThroughGlass(vec3 worldPos, vec3 normal) { return vec3(1.0); }
#else
uniform int uGlassShadowOn;
layout(binding = 38) uniform sampler2DArray uGlassShadowColour;
layout(binding = 39) uniform sampler2DArray uGlassShadowDepth;

vec3 SunThroughGlass(vec3 worldPos, vec3 normal) {
    if (uGlassShadowOn != 1) return vec3(1.0);
    vec2 size = vec2(textureSize(uGlassShadowColour, 0).xy);
    for (int c = 0; c < 4; ++c) {
        vec4 clip = uCascadeMatrices[c] * vec4(worldPos + normal * 0.02, 1.0);
        vec3 uvz  = clip.xyz / clip.w * 0.5 + 0.5;
        if (uvz.z <= 0.0 || uvz.z >= 1.0 || any(lessThan(uvz.xy, 1.0 / size)) || any(greaterThan(uvz.xy, vec2(1.0) - 1.0 / size))) continue;
        vec4  d       = textureGather(uGlassShadowDepth, vec3(uvz.xy, float(c)), 0);
        float nearest = min(min(d.x, d.y), min(d.z, d.w));
        if (uvz.z <= nearest) return vec3(1.0);
        return textureLod(uGlassShadowColour, vec3(uvz.xy, float(c)), 0.0).rgb;
    }
    return vec3(1.0);
}
#endif

#endif
