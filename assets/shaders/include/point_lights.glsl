#ifndef POINT_LIGHTS_GLSL
#define POINT_LIGHTS_GLSL
#include "fragment_place.glsl"
// =============================================================================
// Point and spot lights without shadows (SceneRenderer::SetPointLights).
// =============================================================================
// uPointLightCount is 0 unless the renderer sets it, so a scene without point
// lights draws exactly as before. Needs pbr_types.glsl and shading_standard.glsl.

#include "traced_shadow.glsl"
#include "contact_shadow.glsl"
#include "light_profile.glsl"
#include "lamp_reach.glsl"

#define MAX_POINT_LIGHTS 256  // (SceneRenderer::kMaxPointLights)
// Which lamps reach which part of the view (SceneRenderer::BuildLightClusters): the view cut
// into 16 x 9 tiles and 16 slices in depth, each cell with the list of the lamps whose range
// touches it. A pixel then works out the lamps of its own cell only: a street of lamps costs
// a pixel what the two or three that light it cost. For each cell, where its list starts and
// how long it is; then the lists.
layout(std430, binding = 6) readonly buffer LightClusters { uint uClusterData[]; };
uniform vec4 uClusterInfo;    // x: 1 where the cells are filled (0: every lamp, pixel by pixel); y: the nearest slice's start (m); z: 1 / log(furthest / nearest)
uniform vec2 uClusterScreen;  // the picture's size in pixels

uniform int  uPointLightCount;
// The lamps in a block of their own, written when they change (SceneRenderer::BindLightingExtras):
// as loose uniforms the Vulkan backend copied all 16 KB of them for every draw.
layout(std140, binding = 2) uniform PointLightBlock {
    vec4 uPointLightPosRange[MAX_POINT_LIGHTS];  // xyz: world position, w: range (m)
    vec4 uPointLightColor[MAX_POINT_LIGHTS];     // rgb: colour, w: intensity
    // xyz: the way a spot points. w: 0 for a light that shines all round, else 2 + the cosine of
    // the cone's half angle.
    vec4 uPointLightDirCone[MAX_POINT_LIGHTS];
    // x: 0 for a light without a shadow map, else 1 + its layer in uSpotShadowMap. y: the same for
    // a lamp that shines all round, in uOmniShadowMap (a cube of depth each); below 0, for a lamp
    // with no map: -1 - its layer in uLampReach. z: 1 for light a
    // surface sends on (PointLightData::Bounce): no shadow at all, sent as from a matte patch
    // facing the spot's direction; 2 + the rest of the cone's share for a beam with a core (a
    // torch), w then 2 + the cosine of the core's half angle; 4 + its layer for a spot with a light
    // profile (light_profile.glsl).
    vec4 uPointLightExtra[MAX_POINT_LIGHTS];
};
layout(binding = 25) uniform samplerCubeArrayShadow uOmniShadowMap;
#ifndef SE_FEW_TEXTURES
layout(binding = 41) uniform sampler2DArray uLampReach;  // lamp_reach.glsl
#endif
#define MAX_SPOT_SHADOWS 8
uniform int  uSpotShadowCount;
uniform mat4 uSpotShadowMatrix[MAX_SPOT_SHADOWS];
layout(binding = 18) uniform sampler2DArrayShadow uSpotShadowMap;

// How much of light i reaches worldPos past what is drawn in its shadow map (1: all of it), read
// twice: loosely (moved off the surface along its normal, more where the light grazes it, and a
// margin nearer the lamp, so that a surface does not shadow itself) and strictly (at the surface
// itself). `sure`: the two agree, all lit or all dark. Where they do not (the foot of a thin wall,
// a corner, the edge of a shadow, a point the map does not cover) the caller follows a ray to the
// lamp through what stands still (traced_shadow.glsl): the map is a picture of the depths, a
// texel wide, and at those places a texel holds two things at once. The maps draw the sides
// facing the lamp pushed back by their slope and the far sides as they are (SceneRenderer).
// Without traced shapes, the loose reading alone, as before.

// Four taps of layer `layer` of the spots' maps round p (the map's frame), at depth z.
float spotTaps(int layer, vec3 p, float z) {
    float texel = 1.0 / float(textureSize(uSpotShadowMap, 0).x);
    float sum   = texture(uSpotShadowMap, vec4(p.xy + vec2(-0.75, -0.25) * texel, float(layer), z));
    sum        += texture(uSpotShadowMap, vec4(p.xy + vec2(0.25, -0.75) * texel, float(layer), z));
    sum        += texture(uSpotShadowMap, vec4(p.xy + vec2(0.75, 0.25) * texel, float(layer), z));
    sum        += texture(uSpotShadowMap, vec4(p.xy + vec2(-0.25, 0.75) * texel, float(layer), z));
    return sum * 0.25;
}

// How much of the shadow of what moves a lamp's map gives (SceneRenderer::ChooseLampShadows fades
// it out as the lamp's light gets small on the screen): sent as the part of its layer code past
// the whole number, 0 for all of it, 0.45 for none.
float shadowFade(float layer1) { return 1.0 - (layer1 - floor(layer1 + 0.5)) / 0.45; }

float spotShadow(int i, vec3 worldPos, vec3 normal, float NoL, bool twice, out bool sure) {
    sure = uOccluderCount <= 0;
    float layer1 = uPointLightExtra[i].x;
    if (layer1 < 0.5 || uSpotShadowCount == 0) return 1.0;
    int   layer = int(layer1 + 0.5) - 1;
    vec4  sc    = uSpotShadowMatrix[layer] * vec4(worldPos + normal * (0.015 + 0.045 * (1.0 - NoL)), 1.0);
    if (sc.w <= 0.0) return 1.0;
    vec3  p     = sc.xyz / sc.w * 0.5 + 0.5;
    if (p.x <= 0.0 || p.x >= 1.0 || p.y <= 0.0 || p.y >= 1.0 || p.z >= 1.0) return 1.0;
    float loose = spotTaps(layer, p, p.z - 0.0004);
    // Fading: what stands still is left to the ray (as for a lamp without a map), the map's
    // shade only that much of itself.
    float fade = shadowFade(layer1);
    if (fade < 0.999) {
        sure = false;
        return mix(1.0, loose, fade);
    }
    if (sure || !twice || loose < 1.0) return loose;  // (an edge: not sure, without asking twice; dark: no ray is asked for)
    vec4  sq    = uSpotShadowMatrix[layer] * vec4(worldPos, 1.0);
    vec3  q     = sq.xyz / sq.w * 0.5 + 0.5;
    float strict = spotTaps(layer, q, q.z);
    sure = loose == strict;
    return loose;
}

// The cube of a lamp that shines all round, read along d (from the lamp) at distance m along the
// face's own axis (each face a view 90 degrees wide, from 5 cm to the lamp's range): four taps a
// texel and a half apart.
float omniTaps(float layer, vec3 d, float m, float far) {
    const float near  = 0.05;
    m                 = max(m, near);
    float depth       = ((far + near) / (far - near) - (2.0 * far * near) / ((far - near) * m)) * 0.5 + 0.5;
    vec3  side        = normalize(cross(d, abs(d.y) < 0.9 * length(d) ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0))) * (m * 1.5 / 256.0);
    vec3  rise        = normalize(cross(d, side)) * (m * 1.5 / 256.0);
    float sum         = texture(uOmniShadowMap, vec4(d + side + rise, layer), depth);
    sum              += texture(uOmniShadowMap, vec4(d + side - rise, layer), depth);
    sum              += texture(uOmniShadowMap, vec4(d - side + rise, layer), depth);
    sum              += texture(uOmniShadowMap, vec4(d - side - rise, layer), depth);
    return sum * 0.25;
}

// (The margin is in metres, not in the depth the cube holds: that depth is far finer near the
// lamp than at its range, so a margin in it was a millimetre close by and decimetres far off.)
float omniShadow(int i, vec3 worldPos, vec3 normal, float NoL, bool twice, out bool sure) {
    sure = uOccluderCount <= 0;
    float layer1 = uPointLightExtra[i].y;
    if (layer1 < 0.5) return 1.0;
    vec3  lightPos = uPointLightPosRange[i].xyz;
    float far      = max(uPointLightPosRange[i].w, 0.5);
    vec3  d0       = worldPos - lightPos;
    float reach    = max(abs(d0.x), max(abs(d0.y), abs(d0.z)));
    float texel    = reach * (2.0 / 256.0);  // a texel of the cube, this far off
    vec3  d        = d0 + normal * (texel * (1.5 + 2.0 * (1.0 - NoL)) + 0.004);
    vec3  a        = abs(d);
    float cube     = floor(layer1 + 0.5) - 1.0;
    float loose    = omniTaps(cube, d, max(a.x, max(a.y, a.z)) - (0.006 + 0.25 * texel), far);
    float fade     = shadowFade(layer1);
    if (fade < 0.999) {
        sure = false;
        return mix(1.0, loose, fade);
    }
    if (sure || !twice || loose < 1.0) return loose;
    float strict   = omniTaps(cube, d0, reach - 0.0005, far);
    sure = loose == strict;
    return loose;
}

// How much of light i reaches along `fromLight` (unit, from the light to the point): 1 inside
// the cone, falling to 0 at its edge over the outer part of the angle. A beam with a core: 1 in
// the core, the rest of the cone its share of that, falling the same way at each edge. A spot with
// a light profile: the profile inside the cone, nothing outside (its edge is the profile's own).
float spotCone(int i, vec3 fromLight) {
    float w = uPointLightDirCone[i].w;
    if (w < 0.5) return 1.0;
    float c        = dot(uPointLightDirCone[i].xyz, fromLight);
    float cosOuter = w - 2.0;
    if (uPointLightExtra[i].z > 3.5) return c >= cosOuter ? lightProfile(uPointLightExtra[i].z - 4.0, uPointLightDirCone[i].xyz, fromLight) : 0.0;
    float cosInner = mix(cosOuter, 1.0, 0.45);
    float t        = clamp((c - cosOuter) / max(cosInner - cosOuter, 1e-4), 0.0, 1.0);
    float s        = t * t * (3.0 - 2.0 * t);
    float kind     = uPointLightExtra[i].z;
    if (kind > 1.5) {
        float cosCore = uPointLightExtra[i].w - 2.0;
        float cosHot  = mix(cosCore, 1.0, 0.45);
        float u       = clamp((c - cosCore) / max(cosHot - cosCore, 1e-4), 0.0, 1.0);
        s             = mix(s * (kind - 2.0), 1.0, u * u * (3.0 - 2.0 * u));
    }
    return s;
}

// Below this much light (pre-exposed, 1 about white on a white wall) no ray is followed to a lamp: its
// shadow's edge is then as fine as its map, not as the shapes. (In Meridian's hall the rays of such lamps
// took 2.8 of the scene's 6.0 ms.)
const float kFaintLamp = 0.08;

// Below this much of the same light a lamp does not count at all. (Six of them make a step of 8-bit black.)
const float kUnseenLamp = 0.0002;

// How far a surface can lift the light of one lamp: its highlight's peak over a matt face's (GGX's 1 / alpha^2).
float lampLift(PixelParams pixel) {
    float a = pixel.roughness + 0.01;  // (0.01: the least a lamp's own size adds)
    return 1.0 + max(max(pixel.f0.r, pixel.f0.g), pixel.f0.b) / (a * a);
}

// Inverse-square falloff, windowed to reach zero at the range (Karis 2013), so a
// light ends without a visible edge and lights beyond their range cost nothing.
vec3 evaluatePointLights(PixelParams pixel, ShadingData shading, vec3 worldPos, vec3 normal) {
    vec3 sum = vec3(0.0);
    vec3 face = SE_FACE(worldPos);  // the triangle's own, not the normal map's
    int  count = uPointLightCount, first = -1;
    float unseen = pixel.clearCoat > 0.0 ? 0.0 : kUnseenLamp / lampLift(pixel);
    if (uClusterInfo.x > 0.5) {
        float ahead = SE_AHEAD;  // m in front of the eye
        ivec3 cell  = ivec3(clamp(gl_FragCoord.xy / uClusterScreen * vec2(16.0, 9.0), vec2(0.0), vec2(15.0, 8.0)),
                            clamp(log(max(ahead, 1e-3) / uClusterInfo.y) * uClusterInfo.z * 16.0, 0.0, 15.0));
        int   at    = 2 * (cell.x + 16 * (cell.y + 9 * cell.z));
        first = int(uClusterData[at]);
        count = int(uClusterData[at + 1]);
    }
    for (int k = 0; k < count && k < MAX_POINT_LIGHTS; ++k) {
        int i = first < 0 ? k : int(uClusterData[first + k]);
        vec3  toLight = uPointLightPosRange[i].xyz - worldPos;
        float dist2   = dot(toLight, toLight);
        float range   = max(uPointLightPosRange[i].w, 0.01);
        if (dist2 >= range * range) continue;
        vec3  l       = toLight * inversesqrt(max(dist2, 1e-6));
        float NoL     = saturate(dot(normal, l));
        if (NoL <= 0.0) continue;  // (before the cone: a light profile is a texture's reading)
        float cone    = spotCone(i, -l);
        if (cone <= 0.0) continue;
        float f       = dist2 / (range * range);
        float window  = saturate(1.0 - f * f);
        Light light   = createDirectionalLight(l, uPointLightColor[i].rgb, uPointLightColor[i].w);
        light.attenuation = cone * window * window / max(dist2, 0.04);
        light.NoL         = NoL;
        if (uPointLightExtra[i].z > 0.5 && uPointLightExtra[i].z < 1.5) {
            // Bounced light: a lit matte patch some 30 cm across, not a bulb. It sends by the
            // cosine off its face (the spot's direction), so never onto its own surface; near it
            // the light is the patch's, not a point's; its highlight widened by the angle the
            // patch fills, as for a lamp below, and never sharp; no shadow of its own.
            light.attenuation = saturate(dot(uPointLightDirCone[i].xyz, -l)) * window * window / (dist2 + 0.04);
            PixelParams sheet = pixel;
            sheet.roughness   = clamp(max(pixel.roughness, 0.35) + 0.15 * inversesqrt(max(dist2, 0.01)), 0.0, 1.0);
            vec3 bounced      = surfaceShading(sheet, shading, light, 1.0);
            sum += uPhysical == 1 ? bounced : min(bounced, uPointLightColor[i].rgb * (uPointLightColor[i].w * light.attenuation * 3.0));
            continue;
        }
        if (light.attenuation * uPointLightColor[i].w * (pixel.subsurfacePower > 0.0 ? 1.0 : light.NoL) < unseen) continue;
#ifndef SE_FEW_TEXTURES
        // Behind a wall: dark by one reading, with no ray.
        if (uPointLightExtra[i].y < -0.5 && lampReachDark(uLampReach, -uPointLightExtra[i].y - 1.0, -toLight)) continue;
#endif
        bool  sure;
        bool  faint   = light.attenuation * uPointLightColor[i].w * light.NoL < kFaintLamp;  // (no ray for it: its map is read once)
        float visible = uPointLightDirCone[i].w < 0.5 ? omniShadow(i, worldPos, normal, light.NoL, !faint, sure) : spotShadow(i, worldPos, normal, light.NoL, !faint, sure);
        // Where the map cannot tell: a ray from just off the surface to just short of the lamp
        // (5 cm, where its map begins: a lamp's own fitting does not shadow it). Met, dark; else
        // the map's reading stays (it holds what moves, and a shadow's soft edge).
#ifndef SE_FEW_TEXTURES
        // In plain view of a lamp with no map: lit by four readings, with no ray.
        if (!sure && uPointLightExtra[i].y < -0.5 && lampReachLit(uLampReach, -uPointLightExtra[i].y - 1.0, -toLight, face)) sure = true;
#endif
        // A lamp that gives the point next to nothing: its map's reading is enough.
        if (!sure && faint) {
            float map  = uPointLightExtra[i].x + uPointLightExtra[i].y;
            float seen = map > 0.5 && shadowFade(map) > 0.999 ? 1.0 : -1.0;  // (one that fades leaves what stands still to the ray)
#ifndef SE_FEW_TEXTURES
            if (uPointLightExtra[i].y < -0.5) seen = lampReachSoft(uLampReach, -uPointLightExtra[i].y - 1.0, -toLight, face);
#endif
            if (seen >= 0.0) visible *= seen, sure = true;
        }
        if (visible <= 0.0) continue;
        if (!sure && occludedStatic(worldPos + normal * 0.004, uPointLightPosRange[i].xyz - l * 0.05)) continue;
        if (visible <= 0.0) continue;
        // And past what touches the surface there (a foot, a cup: contact_shadow.glsl), where the
        // lamp gives enough light for it to show.
#ifndef NO_CONTACT_SHADOW_HERE
        if (light.attenuation * uPointLightColor[i].w * light.NoL > 0.15) visible *= mix(1.0, contactLit(worldPos, normal, l, sqrt(dist2), uPointLightExtra[i].x + uPointLightExtra[i].y > 0.5 ? 12 : 5), smoothstep(0.08, 0.35, light.NoL));
#endif
        if (visible <= 0.0) continue;
        // A lamp is not a point: seen in a smooth surface it is a small disc, not a spark. The
        // surface is taken as rougher by the angle the lamp (about 6 cm across) fills from it
        // (Karis 2013), and no pixel is lit to more than a few times what falls on it.
        PixelParams wide = pixel;
        wide.roughness   = clamp(pixel.roughness + 0.03 * inversesqrt(max(dist2, 0.01)), 0.0, 1.0);
        vec3 lit = surfaceShading(wide, shading, light, visible);
        sum += uPhysical == 1 ? lit : min(lit, uPointLightColor[i].rgb * (uPointLightColor[i].w * light.attenuation * 3.0));
        // Light under the skin: on the lit side, the falloff towards the shade is softer and
        // takes the colour of what is under the surface (the characters' shader sets it).
        if (pixel.subsurfacePower > 0.0) {
            float wrap = saturate((light.NoL + 0.5) / 1.5);
            sum += pixel.subsurfaceColor * pixel.diffuseColor * (max(wrap * wrap - light.NoL, 0.0) * (1.0 / 3.14159265) * visible) * uPointLightColor[i].rgb *
                   (uPointLightColor[i].w * light.attenuation);
        }
    }
    return sum;
}

#endif
