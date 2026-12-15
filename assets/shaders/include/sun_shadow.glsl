#ifndef SUN_SHADOW_GLSL
#define SUN_SHADOW_GLSL
// =============================================================================
// The sun's shadow, from the cascades (SceneRenderer, CascadedShadowMap): four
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
uniform int   uUseCSM;
layout(binding = 12) uniform sampler2DArray uShadowCascades;
uniform mat4  uCascadeMatrices[4];
uniform float uCascadeSplits[4];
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
    vec2 size = vec2(textureSize(uShadowCascades, 0).xy);
    for (int c = 0; c < 4; ++c) {
        mat4  M     = uCascadeMatrices[c];
        // The map's own axes in the world (it is an orthographic view): across, up, and into it.
        vec3  axisU = vec3(M[0][0], M[1][0], M[2][0]), axisV = vec3(M[0][1], M[1][1], M[2][1]), axisZ = vec3(M[0][2], M[1][2], M[2][2]);
        float texel = 2.0 / (length(axisU) * size.x);  // m a texel covers
        float depthPerMetre = 0.5 * length(axisZ);     // depth a metre into the map is
        float sinl  = sqrt(max(1.0 - ndotl * ndotl, 0.0));
        vec3  p     = worldPos + normal * (texel * (0.6 + 1.4 * sinl));
        vec4  clip  = M * vec4(p, 1.0);
        vec3  uvz   = clip.xyz / clip.w * 0.5 + 0.5;
        vec2  room  = 8.0 / size;  // for the widest filter
        if (uvz.z <= 0.0 || uvz.z >= 1.0 || any(lessThan(uvz.xy, room)) || any(greaterThan(uvz.xy, vec2(1.0) - room))) continue;
        float layer = float(c);
        // The surface's own depth a texel across and a texel up: what it is compared with there.
        float nz    = min(dot(normal, normalize(axisZ)), -0.12);
        vec2  slope = -vec2(dot(normal, normalize(axisU)), dot(normal, normalize(axisV))) / nz * (texel * depthPerMetre);
        float z     = uvz.z - texel * 0.35 * depthPerMetre;

        // 1. What stands in the way within `reach` texels, and its mean depth.
        float reach = clamp(0.06 / texel, 1.5, 6.0);
        float count = 0.0, depthSum = 0.0;
        for (int y = -1; y <= 1; ++y) {
            for (int x = -1; x <= 1; ++x) {
                vec2 o = vec2(x, y) * reach;
                vec4 d = textureGather(uShadowCascades, vec3(uvz.xy + o / size, layer), 0);
                vec4 s = step(d, vec4(z + dot(o, slope) - 0.7 * (abs(slope.x) + abs(slope.y))));
                count    += dot(s, vec4(1.0));
                depthSum += dot(s, d);
            }
        }
        if (count < 0.5) return 0.0;
        float shadow = 1.0;
        if (count < 35.5) {
            // 2. The edge, as wide as what casts it is far.
            float gap  = max(z - depthSum / count, 0.0) / depthPerMetre;  // m from what shades to the surface
            float soft = uSunSoftness > 0.0 ? uSunSoftness : 0.012;
            float r    = clamp(gap * soft / texel, 1.0, reach);
            float sum  = 0.0;
            for (int y = 0; y < 4; ++y) {
                for (int x = 0; x < 4; ++x) {
                    vec2 o = (vec2(x, y) - 1.5) * (r / 1.5);
                    sum += sunTap(uvz.xy + o / size, layer, z + dot(o, slope) - 0.7 * (abs(slope.x) + abs(slope.y)), size);
                }
            }
            shadow = sum / 16.0;
        }
        if (c == 3) {  // the last map ends: its shadow fades out over its last tenth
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
