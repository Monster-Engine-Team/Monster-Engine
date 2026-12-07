#ifndef SCENE_LIGHT_GLSL
#define SCENE_LIGHT_GLSL
// =============================================================================
// Scene lighting set by SceneRenderer: how dark the sun's shadow is, and a volume
// of baked light probes (SceneRenderer::SetLightProbes).
// =============================================================================
// Every uniform here is 0 unless the renderer sets it, and 0 means "as before":
// a program that knows nothing of these draws exactly as it did. The 3D samplers
// name their own texture units, so they never share one with a 2D sampler (which
// would make the draw call invalid) whether or not anything binds them.

// How much of the sun a shadow takes away. 0 (not set): 0.65, the engine's old look,
// where a third of the sun gets through any roof. 1: a shadow is a shadow.
uniform float uShadowStrength;

// Clouds and smoke between the sun and the scene (CloudPass): cloudShade(worldPos).
#include "cloud_shade.glsl"
float sunShadowStrength() { return uShadowStrength > 0.0 ? uShadowStrength : 0.65; }

// A surface whose normal changes within a pixel (a relief map seen from far, a rounded edge) has
// highlights smaller than the pixel: they flicker and spark. The roughness is raised by how much
// the normal turns across the pixel (Kaplanyan and Hill 2016, as Filament does it).
float specularAntiAliasing(float perceptualRoughness, vec3 worldNormal) {
    vec3  du = dFdx(worldNormal), dv = dFdy(worldNormal);
    float variance = 0.25 * (dot(du, du) + dot(dv, dv));
    float a  = perceptualRoughness * perceptualRoughness;
    float a2 = clamp(a * a + min(2.0 * variance, 0.18), 0.0, 1.0);
    return sqrt(sqrt(a2));
}

// What a pixel may be: a number, not negative, no brighter than anything lit can be.
vec3 safeRadiance(vec3 c) {
    if (any(isnan(c)) || any(isinf(c))) return vec3(0.0);
    return clamp(c, vec3(0.0), vec3(uPhysical == 1 ? PHYSICAL_MAX_RADIANCE : 16.0));
}

// -----------------------------------------------------------------------------
// Light probes: a box of probes on a regular grid, each the light arriving there
// from every side as first-order spherical harmonics, already turned into
// irradiance. One texture for each colour: x = from all round, yzw = how it leans
// towards +X, +Y, +Z. Irradiance on a surface facing n: x + dot(yzw, n).
// -----------------------------------------------------------------------------
uniform int   uProbeOn;            // 0: no volume
layout(binding = 15) uniform sampler3D uProbeR;
layout(binding = 16) uniform sampler3D uProbeG;
layout(binding = 17) uniform sampler3D uProbeB;
uniform vec3  uProbeMin;           // world position of the first probe
uniform vec3  uProbeInvSpan;       // 1 / (last probe - first probe)
uniform vec3  uProbeCount;         // probes along x, y, z
uniform float uProbeNormalOffset;  // m: sampled this far off the surface, away from the wall behind it
uniform float uProbeSkyRef;        // what a probe under the open sky holds (luma): reflections of the sky fade below it

float probeLuma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }

// How far each probe sees, each way: for every probe a small tile (the directions folded onto a
// square, an octahedral map) of the mean distance to what stands round it and the mean of that
// distance squared; a probe inside something holds -1. Reading between probes, one that does not
// see the point is left out: the light of the far side of a wall does not come through the wall.
layout(binding = 24) uniform sampler2D uProbeReach;
uniform vec4 uProbeReachInfo;      // x: tiles to a row, y: texels to a tile's side, z: 1 where there is one, w: the furthest a probe measures

vec2 probeOct(vec3 d) {
    d /= max(abs(d.x) + abs(d.y) + abs(d.z), 1e-9);
    vec2 e = d.xy;
    if (d.z < 0.0) e = (vec2(1.0) - abs(d.yx)) * vec2(d.x >= 0.0 ? 1.0 : -1.0, d.y >= 0.0 ? 1.0 : -1.0);
    return e * 0.5 + 0.5;
}

// The probes' four numbers for each colour at worldPos, for a surface facing n. Returns how far
// the volume covers the point: 1 inside, 0 a cell outside. The eight probes round the point each
// count by how near they are and only as far as they see it (LightBake.cpp does the same sum).
float probeCoefficients(vec3 worldPos, vec3 n, out vec4 cr, out vec4 cg, out vec4 cb) {
    cr = cg = cb = vec4(0.0);
    if (uProbeOn == 0) return 0.0;
    vec3  q    = worldPos + n * uProbeNormalOffset;
    vec3  p    = (q - uProbeMin) * uProbeInvSpan;  // 0..1 from the first probe to the last
    vec3  cell = 1.0 / max(uProbeCount - vec3(1.0), vec3(1.0));
    vec3  in3  = min(p, vec3(1.0) - p) / cell + vec3(1.0);
    float w    = clamp(min(in3.x, min(in3.y, in3.z)), 0.0, 1.0);
    if (w <= 0.0) return 0.0;
    vec3 inside = clamp(p, vec3(0.0), vec3(1.0));
    vec3 uvw    = (inside * (uProbeCount - vec3(1.0)) + vec3(0.5)) / uProbeCount;
    if (uProbeReachInfo.z > 0.5) {
        vec3  g      = inside * (uProbeCount - vec3(1.0));
        ivec3 last   = ivec3(uProbeCount) - ivec3(1);
        ivec3 base   = min(ivec3(g), max(last - ivec3(1), ivec3(0)));
        vec3  f      = g - vec3(base);
        vec3  metres = vec3(uProbeInvSpan.x > 0.0 ? 1.0 / uProbeInvSpan.x : 0.0, uProbeInvSpan.y > 0.0 ? 1.0 / uProbeInvSpan.y : 0.0, uProbeInvSpan.z > 0.0 ? 1.0 / uProbeInvSpan.z : 0.0) * cell;
        float tile   = uProbeReachInfo.y;
        int   perRow = max(int(uProbeReachInfo.x), 1);
        vec2  atlas  = vec2(textureSize(uProbeReach, 0));
        float total  = 0.0, all = 0.0;  // what the probes that see the point weigh; what they would if all saw it
        for (int k = 0; k < 8; ++k) {
            ivec3 o  = ivec3(k & 1, (k >> 1) & 1, (k >> 2) & 1);
            ivec3 c  = min(base + o, last);
            vec3  t  = mix(vec3(1.0) - f, f, vec3(o));
            float wt = t.x * t.y * t.z;
            if (wt <= 0.0) continue;
            vec3  to    = q - (uProbeMin + vec3(c) * metres);
            float dist  = length(to);
            vec3  dir   = dist > 1e-3 ? to / dist : vec3(0.0, 1.0, 0.0);
            int   index = c.x + int(uProbeCount.x) * (c.y + int(uProbeCount.y) * c.z);
            vec2  origin = vec2(float(index % perRow), float(index / perRow)) * tile;
            vec2  m     = textureLod(uProbeReach, (origin + clamp(probeOct(dir) * tile, vec2(0.5), vec2(tile - 0.5))) / atlas, 0.0).rg;
            if (m.x < 0.0) continue;  // inside something
            float sees = 1.0;
            if (dist > 1e-3) {
                if (dist > m.x && m.x < 0.98 * uProbeReachInfo.w) {
                    float var = abs(m.y - m.x * m.x), d = dist - m.x, c3 = var / (var + d * d);
                    sees = c3 * c3 * c3;
                    if (sees < 0.2) sees *= sees * sees / 0.04;  // a probe that barely sees the point counts for next to nothing
                    // ... and the further past what the probe sees the point lies, the less: half
                    // as far again as the wall, and it is behind the wall.
                    sees *= clamp(1.0 - d / (0.5 * m.x + 0.05), 0.0, 1.0);
                }
                float wrap = (dot(-dir, n) + 1.0) * 0.5;
                wt *= wrap * wrap + 0.2;
            }
            cr += (wt * sees) * texelFetch(uProbeR, c, 0);
            cg += (wt * sees) * texelFetch(uProbeG, c, 0);
            cb += (wt * sees) * texelFetch(uProbeB, c, 0);
            total += wt * sees;
            all   += wt;
        }
        if (all > 1e-6) {
            // Where few of the probes see the point, their light is not made up to a whole: a
            // place no probe sees comes out dark, not lit by the far side of its wall.
            float k = 1.0 / max(total, 0.25 * all);
            cr *= k, cg *= k, cb *= k;
            return w;
        }
    }
    cr = texture(uProbeR, uvw), cg = texture(uProbeG, uvw), cb = texture(uProbeB, uvw);
    return w;
}

// The irradiance the probes give a surface at worldPos facing n, and `ambient`, the light there
// from all round. Returns how far the volume covers the point.
float lightProbes(vec3 worldPos, vec3 n, out vec3 irradiance, out vec3 ambient) {
    vec4  r, g, b;
    float w = probeCoefficients(worldPos, n, r, g, b);
    ambient    = vec3(r.x, g.x, b.x);
    irradiance = max(ambient + vec3(dot(r.yzw, n), dot(g.yzw, n), dot(b.yzw, n)), ambient * 0.1);
    return w;
}

// Baked light on the mesh itself (a lightmap, LightBake.h): the light that falls on the surface
// from everything but the sun's and the lamps' own rays, texel by texel. Where a mesh has it,
// it takes the probes' place for that surface.
uniform int uHasLightmap;
layout(binding = 23) uniform sampler2D uLightmap;
// -----------------------------------------------------------------------------
// Local reflections: a room's own picture of itself (a cubemap made at one point
// of it, blurred by roughness as the sky's is), shown on what is inside the
// room's box. The reflected ray is followed to the box's wall and the picture is
// read from there, so that a floor mirrors the wall that stands on it and not a
// wall far away (parallax-corrected, "box projected"). Where boxes overlap the
// first of the list shows.
// -----------------------------------------------------------------------------
#define MAX_REFLECTION_PROBES 16
uniform int  uReflCount;                              // 0: none
layout(binding = 19) uniform samplerCubeArray uReflMaps;  // every room's picture, one after the other
uniform vec4 uReflMin[MAX_REFLECTION_PROBES];         // the box's low corner; w: the map's last mip
uniform vec4 uReflMax[MAX_REFLECTION_PROBES];         // its high corner; w: m outside it over which it fades
uniform vec4 uReflPos[MAX_REFLECTION_PROBES];         // where the picture was made; w: the ambient luma there (0: not known)

// The room's light arriving along `r` at worldPos, for a surface of this roughness, already
// times how far a box covers the point (returned: 0 none, 1 wholly). `ambientRef`: the ambient
// luma where the picture was made, weighted the same way.
float localReflection(vec3 worldPos, vec3 r, float perceptualRoughness, out vec3 radiance, out float ambientRef) {
    radiance   = vec3(0.0);
    ambientRef = 0.0;
    float total = 0.0;
    for (int i = 0; i < uReflCount && i < MAX_REFLECTION_PROBES; ++i) {
        vec3  lo = uReflMin[i].xyz, hi = uReflMax[i].xyz;
        vec3  in3 = min(worldPos - lo, hi - worldPos);
        float w   = clamp(1.0 + min(in3.x, min(in3.y, in3.z)) / max(uReflMax[i].w, 1e-3), 0.0, 1.0) * (1.0 - total);
        if (w <= 0.0) continue;
        vec3  p   = clamp(worldPos, lo, hi);
        vec3  d   = vec3(abs(r.x) > 1e-5 ? r.x : 1e-5, abs(r.y) > 1e-5 ? r.y : 1e-5, abs(r.z) > 1e-5 ? r.z : 1e-5);
        vec3  t3  = max((hi - p) / d, (lo - p) / d);
        float t   = max(min(t3.x, min(t3.y, t3.z)), 0.0);
        vec3  dir = p + r * t - uReflPos[i].xyz;
        radiance   += textureLod(uReflMaps, vec4(dir, float(i)), perceptualRoughness * uReflMin[i].w).rgb * w;
        ambientRef += uReflPos[i].w * w;
        total      += w;
    }
    return total;
}

// -----------------------------------------------------------------------------
// Reflections of what is on the screen. A room's picture is taken from one point
// and laid on the room's walls: what stands in the room (a ball on a table, a
// chair on a polished floor) is mirrored in the wrong place, or not at all, most
// of all where two things touch. Here the reflected ray is walked through this
// frame's depth; where it meets a surface that is on the screen, the colour that
// surface had in the last frame is what is mirrored. Smooth surfaces only (a
// rough one mirrors a blur of everything, which the room's picture gives).
// -----------------------------------------------------------------------------
// This frame's depth (unit 27), uSsrViewProj, uSsrProj and ssrSceneAhead are contact_shadow.glsl's.
#include "contact_shadow.glsl"
uniform int  uSsrOn;                                  // 0: none
uniform float uSsrSharp;                              // 1: a rough surface's reflection is not blurred (to compare)
layout(binding = 26) uniform sampler2D uSsrHistory;   // the last frame's picture, before the lens
layout(binding = 28) uniform sampler2D uSsrNormal;    // this frame's normals; w - 1: how much of a mirror the surface is
layout(binding = 29) uniform sampler2D uSsrAlbedo;    // ... and its colours
uniform mat4 uSsrPrevViewProj;                        // ... and in the last frame


// Walks the ray from `from` along r through this frame's depth. True where it meets something
// that is on the screen: `hit`, how far along; `gap`, how far behind the screen's surface there
// the point found lies; `uv`, where on the screen. Strides grow with the way gone (2.5 cm at
// first), each pixel starting a little further or nearer than the next (`grain`): the steps then
// show as a fine grain, not as bands.
bool ssrMarch(vec3 from, vec3 r, float grain, out float hit, out float gap, out vec2 uv) {
    hit = 0.0, gap = 0.0, uv = vec2(0.0);
    float stride = 0.025, before = 0.0, t = 0.02 + stride * grain;
    int   traced = 0;
    for (int i = 0; i < 48; ++i) {
        vec4 clip = uSsrViewProj * vec4(from + r * t, 1.0);
        vec2 at   = clip.xy / max(clip.w, 1e-4) * 0.5 + 0.5;
        if (clip.w <= 0.02 || any(lessThan(at, vec2(0.0))) || any(greaterThan(at, vec2(1.0)))) {
            // Off the screen. What the ray meets may yet be on it, short of the edge, between
            // this step and the last: stepped again from there, shorter (else where the screen's
            // reflection gives way to the room's picture is as ragged as the steps are long).
            if (stride < 0.01) return false;
            stride *= 0.25;
            t = before + stride;
            continue;
        }
        float behind = clip.w - ssrSceneAhead(at);
        if (behind > 0.0) {
            // Behind what the screen shows there. Met it, unless it is far behind (a ball's far
            // side is not on the screen either: within 40 cm its near side stands for it).
            if (behind > stride * 1.5 + 0.4) {
                // Far behind: the ray went behind something, and met it on its hidden side or
                // passed it by. The shapes that stand still say which (traced_shadow.glsl); met,
                // its near side stands for it; passed by, the walk goes on. (Without them, a
                // floor mirroring a ball showed the room through the ball's underside, streak by
                // streak, where the rays passed under its near side.)
                if (uOccluderCount <= 0 || traced >= 3) return false;
                ++traced;
                if (occludedStatic(from + r * before, from + r * t)) {
                    hit = t, gap = 0.0, uv = at;
                    return true;
                }
                before = t;
                stride *= 1.14;
                t += stride;
                continue;
            }
            float lo = before, hi = t;
            for (int k = 0; k < 6; ++k) {
                float mid = 0.5 * (lo + hi);
                vec4  c   = uSsrViewProj * vec4(from + r * mid, 1.0);
                if (c.w - ssrSceneAhead(c.xy / c.w * 0.5 + 0.5) > 0.0) hi = mid;
                else lo = mid;
            }
            vec4 c = uSsrViewProj * vec4(from + r * hi, 1.0);
            uv     = c.xy / c.w * 0.5 + 0.5;
            gap    = c.w - ssrSceneAhead(uv);  // how far behind, once found
            hit    = hi;
            return true;
        }
        before = t;
        stride *= 1.14;
        t += stride;
    }
    return false;
}

// The colour a point of the world had on the screen in the last frame, and how far to trust it
// (it fades out towards the screen's edges).
bool ssrHistory(vec3 p, float spread, out vec3 seen, out float trust) {
    seen = vec3(0.0), trust = 0.0;
    vec4 then = uSsrPrevViewProj * vec4(p, 1.0);
    if (then.w <= 0.02) return false;
    vec2 was  = then.xy / then.w * 0.5 + 0.5;
    vec2 edge = smoothstep(vec2(0.0), vec2(0.06), was) * smoothstep(vec2(0.0), vec2(0.06), vec2(1.0) - was);
    // `spread`: how wide, in radians seen from p's mirror... as a width at p over its distance
    // from the eye: that many pixels of the picture are averaged (its smaller copies).
    float pixels = spread / max(then.w, 0.05) * 0.5 * float(textureSize(uSsrHistory, 0).y) * max(uSsrProj.z, 1.0);
    seen      = textureLod(uSsrHistory, was, clamp(log2(max(pixels, 1.0)), 0.0, 5.0)).rgb;
    if (any(isnan(seen)) || any(isinf(seen))) return false;
    trust = edge.x * edge.y;
    return true;
}

// rgb: the light arriving along r at worldPos from what is on the screen; a: how far to trust it
// (0: the ray met nothing that is on the screen).
vec4 screenReflection(vec3 worldPos, vec3 n, vec3 r, float perceptualRoughness) {
    if (uSsrOn == 0 || perceptualRoughness > 0.45 || dot(r, n) <= 0.0) return vec4(0.0);
    float grain = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    vec3  from  = worldPos + n * 0.015;
    float hit, gap, trust;
    vec2  uv;
    vec3  seen;
    if (!ssrMarch(from, r, grain, hit, gap, uv)) return vec4(0.0);
    // A rough surface mirrors a blur: each point of it, a cone of directions round r, wider the
    // rougher (about its roughness squared, in radians) and so wider the further off what it
    // mirrors is: a chair's leg is sharp where it meets a waxed floor and soft higher up.
    float alpha = perceptualRoughness * perceptualRoughness;
    if (!ssrHistory(from + r * hit, uSsrSharp > 0.5 ? 0.0 : hit * alpha * 1.4, seen, trust)) return vec4(0.0);
    trust *= (1.0 - smoothstep(0.25, 0.45, perceptualRoughness)) * (1.0 - smoothstep(8.0, 14.0, hit)) * (1.0 - smoothstep(0.15, 0.45, gap));
    // A mirror's colour on the screen is what it shows the eye, not what it shows this ray:
    // chrome on a polished floor mirrored the floor mirroring the chrome, frame after frame, the
    // light of neither ever coming in, down to black. There the ray is followed one bounce
    // further: through the screen again, else to the room's picture (which follows mirrors).
    vec4  nm     = textureLod(uSsrNormal, uv, 0.0);
    float mirror = clamp(nm.w - 1.0, 0.0, 1.0);
    if (mirror > 0.0 && dot(nm.xyz, nm.xyz) > 0.25) {
        vec3  m  = normalize(nm.xyz), p = from + r * hit;
        vec3  r2 = reflect(r, m), room;
        float ref;
        float wr    = localReflection(p, r2, 0.0, room, ref);
        vec3  there = room + seen * (1.0 - wr);
        float hit2, gap2, trust2;
        vec2  uv2;
        vec3  seen2;
        if (dot(r2, m) > 0.0 && ssrMarch(p + m * 0.015, r2, grain, hit2, gap2, uv2) && ssrHistory(p + m * 0.015 + r2 * hit2, 0.0, seen2, trust2)) {
            // ... but not another mirror's colour on the screen: that is the eye's view again.
            float other = clamp(textureLod(uSsrNormal, uv2, 0.0).w - 1.0, 0.0, 1.0);
            there = mix(there, seen2, trust2 * (1.0 - smoothstep(8.0, 14.0, hit2)) * (1.0 - smoothstep(0.15, 0.45, gap2)) * (1.0 - other));
        }
        // The metal's colour, whiter towards grazing (Schlick).
        vec3 f0 = textureLod(uSsrAlbedo, uv, 0.0).rgb;
        float c = clamp(dot(-r, m), 0.0, 1.0), c5 = pow(1.0 - c, 5.0);
        seen = mix(seen, (f0 + (1.0 - f0) * c5) * there, mirror);
    }
    return vec4(min(seen, vec3(16.0)), trust);
}
// The indirect light of a surface. `skyDiffuse` and `skySpecular` are what the sky gives it (the
// environment map, as if nothing stood between). Where a probe volume covers the point, the
// probes' light takes the diffuse part's place and the sky's reflection is cut down to how open
// to the sky the place is; a reflection of the room's own light is added: the room's picture
// where a local reflection covers the point (times `mirrored`, the share of its surroundings the
// surface reflects), else a soft one from the probes (times `specularColor`). `baked`: the
// surface's own baked light (rgb: irradiance; a: 1 where it has one), which then stands for the
// probes'. `skyOpen` (1 with no volume) is that openness, for whatever else comes from the sky.
// Light bounced off what is not baked (what moves), worked out from the picture before the
// scene is drawn (BouncePass): what falls on the surface from there.
layout(binding = 30) uniform sampler2D uBounce;
// The light the ground in the open sends back up (SceneRenderer::SetGroundBounce): what falls on it
// from the sun and the sky, times its colour. The sky's picture knows nothing of the level's own
// ground (it shows a dark forest floor): without this, whatever faces away from the sun under an
// open sky is lit by the sky's upper half alone and comes out near black. Zero: none.
uniform vec3 uGroundBounce;
uniform vec2 uBounceTexel;  // one over the picture's size (0: none)

vec3 indirectWithProbes(vec3 skyDiffuse, vec3 skySpecular, vec3 worldPos, vec3 n, vec3 reflected, vec3 diffuseColor, vec3 specularColor, vec3 mirrored,
                        float perceptualRoughness, vec4 baked, out float skyOpen) {
    skyOpen = 1.0;
    vec3  e = baked.rgb, ambient = baked.rgb, er = baked.rgb;
    float w = baked.a;
    if (baked.a < 0.5) {
        vec4 cr, cg, cb;
        w = probeCoefficients(worldPos, n, cr, cg, cb);
        ambient = vec3(cr.x, cg.x, cb.x);
        e       = max(ambient + vec3(dot(cr.yzw, n), dot(cg.yzw, n), dot(cb.yzw, n)), ambient * 0.1);
        er      = max(ambient + vec3(dot(cr.yzw, reflected), dot(cg.yzw, reflected), dot(cb.yzw, reflected)), ambient * 0.1);
    }
    vec3  room;
    float roomRef;
    float wRoom = localReflection(worldPos, reflected, perceptualRoughness, room, roomRef);
    if (wRoom > 0.0) {
        // The picture was made at one point of the room: a corner darker or lighter than that
        // point reflects it darker or lighter by as much (the baked light says by how much).
        float there = roomRef / wRoom;
        float k     = (w > 0.0 && there > 1e-4) ? mix(1.0, clamp(probeLuma(ambient) / there, 0.0, 2.0), w) : 1.0;
        room *= mirrored * k;
    }
    vec3 diffuse = skyDiffuse, far = skySpecular, soft = vec3(0.0);
    if (w > 0.0) {
        float open = uProbeSkyRef > 0.0 ? clamp(probeLuma(ambient) / uProbeSkyRef, 0.0, 1.0) : 1.0;
        skyOpen    = mix(1.0, open, w);
        diffuse    = mix(skyDiffuse, diffuseColor * e * (1.0 / 3.14159265), w);
        far        = skySpecular * skyOpen;
        soft       = er * (1.0 / 3.14159265) * specularColor * w;
    }
    // From the half of all directions below the horizon: all of it for a face looking down, half
    // for a wall, none for one looking up. Only where no baked light covers the point (that has
    // its own bounce), and under the sky.
    diffuse += diffuseColor * uGroundBounce * ((1.0 - w) * skyOpen * 0.5 * (1.0 - n.y) * (1.0 / 3.14159265));
    if (uBounceTexel.x > 0.0) diffuse += diffuseColor * textureLod(uBounce, gl_FragCoord.xy * uBounceTexel, 0.0).rgb * (1.0 / 3.14159265);
    // What the surface mirrors: the surroundings (the room's picture, the sky), or, where the
    // reflected ray meets something that is on the screen, that.
    vec3 mirror = (far + soft) * (1.0 - wRoom) + room;
    vec4 seen   = screenReflection(worldPos, n, reflected, perceptualRoughness);
    if (seen.a > 0.0) mirror = mix(mirror, seen.rgb * mirrored, seen.a);
    return diffuse + mirror;
}

#endif