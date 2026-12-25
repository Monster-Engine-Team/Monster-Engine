#version 430 core
// =============================================================================
// A particle's look, made here from noise (no textures), and lit as the scene
// is: the sun through its shadow cascades, the sky or the baked probes round
// the particle, and the lamps near it. Written premultiplied, for
// glBlendFunc(ONE, ONE_MINUS_SRC_ALPHA): what glows adds (alpha 0), what is
// a thing covers what is behind it (alpha up to 1), in the one pass.
//
// Kinds (SceneRenderer::ParticleKind):
//   0 smoke   a soft billow, darker where it is thick, its edge torn by noise;
//             lit through (the sun behind it brightens the edge)
//   1 fire    a flame's tongue: white-yellow inside, orange, red at the edge;
//             it goes to soot as it ages
//   2 spark   a streak of hot metal: white, then yellow and orange as it cools
//   3 chip    a fleck of something solid (concrete, wood, paint, earth): a
//             small ragged plate, lit like a surface that turns as it flies
//   4 drop    a liquid drop (blood, water): round and glossy, the light's spot
//   5 glint   a shard of glass: small, nearly clear, flashing as it turns
//   6 flash   a muzzle's flash: a star of short tongues round a bright middle
//   7 tracer  a bullet's trace: the path it covers while the shutter is open, a
//             hair of light with a white-hot middle, brightest at its head
//   8 trail   a piece of the thread of smoke a round leaves along its way: torn
//             by noise fixed in the world, its ends soft (pieces laid end to end
//             make one thread), lit as smoke is
// =============================================================================

#include "../include/pbr_types.glsl"
#include "../include/pbr_common.glsl"
#include "../include/shading_standard.glsl"
#include "../include/pbr_ibl.glsl"
#include "../include/pbr_fog.glsl"
#include "../include/pbr_contact_shadows.glsl"
#include "../include/point_lights.glsl"
#include "../include/scene_light.glsl"
#include "../include/sun_shadow.glsl"
#ifdef SE_AIR_VOLUME
#include "../include/air_volume_read.glsl"
#else
#include "../include/air_volume.glsl"
#endif

in vec2       vUV;
in vec4       vColor;
in vec4       vLightEm;
flat in float vKind;
in vec4       vMisc;
in vec3       vWorld;
in vec3       vSide;
in vec3       vUp;
in float      vLong;
in float      vRadius;

uniform vec3  uEye;
uniform mat4  uView;
uniform vec3  uLightDirection;  // towards the sun
uniform vec3  uLightColor;
uniform float uLightIntensity;
uniform float uAmbientStrength;
uniform float uShadowsEnabled;
uniform samplerCube uIrradianceMap;
uniform int   uHasIBLCubemaps;
uniform float uIBLIntensity;
uniform int   uHasSceneDepth;

out vec4 FragColor;

float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}
float noise2(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash12(i), hash12(i + vec2(1, 0)), u.x), mix(hash12(i + vec2(0, 1)), hash12(i + vec2(1, 1)), u.x), u.y);
}
float fbm(vec2 p) {
    float s = 0.0, a = 0.5;
    for (int i = 0; i < 4; ++i) {
        s += a * noise2(p);
        p  = mat2(1.6, 1.2, -1.2, 1.6) * p + 7.3;
        a *= 0.5;
    }
    return s;
}

// What lights a point that is not a surface (smoke), or a small one turned any way: the sun
// (with its shadow), what comes from round about (the air's own light volume where there is one, else
// the baked probes or the sky), and the lamps.
vec3 ambientAt(vec3 p, vec3 n) {
    vec3 sky = uHasIBLCubemaps == 1 ? texture(uIrradianceMap, n).rgb * uIBLIntensity : vec3(0.55, 0.6, 0.7) * uAmbientStrength * 0.3;
    if (uProbeOn == 1) sky = probeLight(p, n, sky);
    return airLight(p, n, sky);
}
float sunSeen(vec3 p) {
    if (uShadowsEnabled < 0.5 || uLightIntensity <= 0.0) return uLightIntensity > 0.0 ? 1.0 : 0.0;
    if (uUseCSM != 1) return cloudShade(p);
    float viewDepth = abs((uView * vec4(p, 1.0)).z);
    float shadow    = CalculateCascadedShadow(p, viewDepth, uLightDirection, uLightDirection);
    return (1.0 - shadow * sunShadowStrength()) * cloudShade(p);
}
vec3 lampsAt(vec3 p, vec3 n, float wrap) {
    vec3 sum = vec3(0.0);
    for (int i = 0; i < uPointLightCount && i < MAX_POINT_LIGHTS; ++i) {
        vec3  toLight = uPointLightPosRange[i].xyz - p;
        float d2      = dot(toLight, toLight);
        float range   = max(uPointLightPosRange[i].w, 0.01);
        if (d2 >= range * range) continue;
        vec3  l      = toLight * inversesqrt(max(d2, 1e-6));
        float cone   = spotCone(i, -l);
        if (cone <= 0.0) continue;
        float f      = d2 / (range * range);
        float window = saturate(1.0 - f * f);
        float NoL    = saturate((dot(n, l) + wrap) / (1.0 + wrap));
        sum += uPointLightColor[i].rgb * uPointLightColor[i].w * cone * window * window / max(d2, 0.04) * NoL * (1.0 / 3.14159265);
    }
    return sum;
}

vec3 heat(float t) {  // 0 dull red .. 1 white
    t = saturate(t);
    return mix(mix(vec3(0.55, 0.04, 0.0), vec3(1.0, 0.38, 0.05), smoothstep(0.0, 0.45, t)), vec3(1.0, 0.92, 0.7), smoothstep(0.5, 1.0, t));
}

void main() {
    int   kind = int(vKind + 0.5);
    float age  = vMisc.y, seed = vMisc.z;
    vec2  uv   = vUV;
    float r    = length(uv);
    vec3  toEye = normalize(uEye - vWorld);

    // Soft where it meets what is behind it (no hard line where a puff goes into the ground) and
    // where it nears the eye.
    float soft = 1.0;
    float here = length(vWorld - uEye);
    if (uHasSceneDepth == 1) {
        vec2  suv   = gl_FragCoord.xy / vec2(textureSize(uSsrDepth, 0));
        float d     = texture(uSsrDepth, suv).r * 2.0 - 1.0;
        float scene = uSsrProj.y / (d + uSsrProj.x);
        // (Both along the view's axis.)
        float mine = -(uView * vec4(vWorld, 1.0)).z;
        float reach = kind == 0 || kind == 1 ? max(vRadius * 0.8, 0.05) : max(vRadius * 2.0, 0.02);
        soft        = saturate((scene - mine) / reach);
    }
    soft *= saturate((here - 0.15) / 0.5);
    if (soft <= 0.0) discard;

    vec3  col   = vec3(0.0);
    float alpha = 0.0;

    if (kind == 0) {
        // ---- smoke, dust, steam ----
        vec2  p    = uv * 1.6 + seed * 17.0;
        float n    = fbm(p + vec2(age * 0.6, -age * 0.9));
        float n2   = fbm(p * 2.3 - age * 0.4);
        float edge = r + (n - 0.5) * 0.75 + (n2 - 0.5) * 0.25;
        float body = saturate(1.0 - smoothstep(0.35, 1.0, edge));
        body       = body * body * (0.65 + 0.7 * n);
        alpha      = body * vColor.a;
        if (alpha < 0.002) discard;
        // A billow's own shape: a ball, its face to the eye, bumped by the noise.
        vec2  b  = uv + (vec2(n, n2) - 0.5) * 0.6;
        vec3  nW = normalize(vSide * b.x + vUp * b.y + toEye * sqrt(saturate(1.0 - dot(b, b) * 0.6)));
        float sun   = sunSeen(vWorld);
        float NoL   = dot(nW, uLightDirection);
        float lit   = mix(0.25, 1.0, saturate(NoL * 0.5 + 0.5));
        // Light through it: the sun behind the puff shows at its thin edge.
        float through = pow(saturate(dot(-toEye, uLightDirection)), 6.0) * (1.0 - body) * 1.5;
        float thick   = mix(1.0, 0.55, body);  // inside a thick puff, less of any light
        vec3  amb     = mix(ambientAt(vWorld, vec3(0, -1, 0)), ambientAt(vWorld, vec3(0, 1, 0)), saturate(nW.y * 0.5 + 0.5));
        vec3  light   = amb * thick + uLightColor * uLightIntensity * sun * (lit * thick + through) * (1.0 / 3.14159265) + lampsAt(vWorld, nW, 0.6) + vLightEm.rgb;
        col           = vColor.rgb * light;
        // Smoke over a fire: lit from inside, from below.
        col += vColor.rgb * heat(0.45) * vLightEm.a * saturate(1.0 - uv.y) * (1.0 - age);
        col *= alpha;
    } else if (kind == 1) {
        // ---- fire ----
        vec2  p    = vec2(uv.x * 1.4, uv.y * 1.0 - age * 2.2) + seed * 11.0;
        float n    = fbm(p * 1.7);
        float tongue = saturate(1.0 - length(vec2(uv.x * (1.15 + 0.4 * uv.y), (uv.y + 0.2) * 0.85)) - (n - 0.5) * 0.9);
        tongue     = smoothstep(0.0, 0.75, tongue);
        float hot  = tongue * (1.0 - age * 0.8);
        if (tongue < 0.003) discard;
        vec3  glow = heat(hot * 1.15) * vColor.rgb * vLightEm.a;
        // Ageing flame: soot takes over.
        float soot = smoothstep(0.45, 1.0, age);
        vec3  dark = vec3(0.06, 0.055, 0.05) * (ambientAt(vWorld, vec3(0, 1, 0)) + uLightColor * uLightIntensity * 0.15);
        alpha      = tongue * vColor.a * (0.25 + 0.75 * soot);
        col        = glow * tongue * (1.0 - soot) + dark * alpha;
    } else if (kind == 2) {
        // ---- spark ----
        float across = abs(uv.x);
        float along  = uv.y;  // +1 the head, -1 the tail
        float core   = exp(-across * across * 9.0) * smoothstep(1.0, 0.6, abs(along)) * mix(0.25, 1.0, saturate(along * 0.5 + 0.5));
        if (core < 0.004) discard;
        float t      = (1.0 - age) * (0.75 + 0.25 * hash12(vec2(seed, floor(age * 30.0))));
        col          = heat(t) * vColor.rgb * vLightEm.a * core;
        alpha        = 0.0;
    } else if (kind == 3) {
        // ---- chip ----
        float a    = atan(uv.y, uv.x);
        float rim  = 0.62 + 0.3 * noise2(vec2(a * 1.6 + seed * 9.0, seed * 3.0));
        float in_  = 1.0 - smoothstep(rim - 0.08, rim, r);
        if (in_ < 0.01) discard;
        // A plate turning as it flies: its face to the eye now, now edge on.
        float turn = vMisc.x * 3.0 + age * 25.0 * (seed - 0.5);
        vec3  nW   = normalize(toEye * cos(turn) + vSide * sin(turn) + vUp * 0.3 * (uv.y));
        float sun  = sunSeen(vWorld);
        vec3  light = ambientAt(vWorld, nW) + uLightColor * uLightIntensity * sun * saturate(dot(nW, uLightDirection)) * (1.0 / 3.14159265) + lampsAt(vWorld, nW, 0.0) + vLightEm.rgb;
        float grain = 0.8 + 0.4 * noise2(uv * 6.0 + seed * 5.0);
        alpha = in_ * vColor.a;
        col   = vColor.rgb * grain * light * alpha;
    } else if (kind == 4) {
        // ---- drop ----
        vec2  q   = vec2(uv.x, uv.y * (vLong > 1.01 ? 1.0 : 1.0));
        float in_ = 1.0 - smoothstep(0.65, 0.95, length(q));
        if (in_ < 0.01) discard;
        vec2  b    = q / 0.95;
        vec3  nW   = normalize(vSide * b.x + vUp * b.y + toEye * sqrt(saturate(1.0 - dot(b, b))));
        float sun  = sunSeen(vWorld);
        vec3  amb  = ambientAt(vWorld, nW);
        vec3  h    = normalize(uLightDirection + toEye);
        float spec = pow(saturate(dot(nW, h)), 60.0) * 2.0;
        vec3  light = amb + uLightColor * uLightIntensity * sun * (saturate(dot(nW, uLightDirection)) * (1.0 / 3.14159265)) + lampsAt(vWorld, nW, 0.0);
        alpha = in_ * vColor.a;
        col   = (vColor.rgb * light + uLightColor * uLightIntensity * sun * spec * 0.04 + amb * 0.04) * alpha;
    } else if (kind == 5) {
        // ---- glint ----
        vec2  q    = abs(uv);
        float shard = 1.0 - smoothstep(0.55, 0.75, q.x + q.y * 0.6 + 0.2 * noise2(uv * 3.0 + seed * 7.0));
        if (shard < 0.01) discard;
        float turn  = vMisc.x * 3.0 + age * 30.0 * (seed - 0.4);
        vec3  nW    = normalize(toEye * cos(turn) + vSide * sin(turn));
        float sun   = sunSeen(vWorld);
        vec3  h     = normalize(uLightDirection + toEye);
        float flash = pow(saturate(dot(nW, h)), 200.0) * 25.0;
        vec3  amb   = ambientAt(vWorld, reflect(-toEye, nW));
        alpha = shard * vColor.a * 0.35;
        col   = (vColor.rgb * amb * 0.6 * alpha) + (uLightColor * uLightIntensity * sun * flash * 0.05 + amb * 0.15) * shard * vColor.a;
    } else if (kind == 7) {
        // ---- tracer ----
        float across = abs(uv.x);
        float along  = uv.y * 0.5 + 0.5;  // 0 the tail .. 1 the head
        float core   = exp(-across * across * 30.0);
        float halo   = exp(-across * across * 4.0) * 0.16;
        // Bright where the bullet is, fading back along where it was; its tip rounded off.
        float taper  = pow(along, 1.5) * smoothstep(1.0, 0.95, along);
        float shape  = (core + halo) * taper;
        if (shape < 0.002) discard;
        vec3  hot    = mix(vColor.rgb, vec3(1.0, 0.96, 0.86), core * core * 0.8 * along);
        col          = hot * vLightEm.a * shape * vColor.a;
        alpha        = 0.0;
    } else if (kind == 8) {
        // ---- a round's trail: one piece of its thread of smoke. Its ends fade over the round cap
        // the quad has past each end, so that two pieces laid end to end make one thread where
        // they meet; its width and thickness torn by noise fixed in the world (the same on both
        // pieces where they meet), drifting as it ages. Lit as smoke: the sky round it, the sun
        // through its shadows, the lamps near it.
        float across = abs(uv.x);
        float along  = uv.y * 0.5 + 0.5;
        float cap    = 0.5 / max(vLong, 1.0);  // the share of the quad's length each cap takes
        float ends   = saturate(along / (2.0 * cap)) * saturate((1.0 - along) / (2.0 * cap));
        float n      = fbm(vWorld.xz * 2.5 + vec2(vWorld.y * 3.0, -vWorld.y * 2.0) + vec2(age * 1.3, -age * 0.9));
        float n2     = fbm(vWorld.zx * 7.0 + age * 0.5);
        float width  = 0.45 + 0.55 * n;  // the share of the quad's half width the thread fills here
        float body   = exp(-across * across / (width * width) * 2.5) * (0.7 + 0.6 * n) * (0.8 + 0.4 * n2);
        alpha        = saturate(body * ends * vColor.a);
        if (alpha < 0.002) discard;
        float sun   = sunSeen(vWorld);
        float lit   = mix(0.45, 1.0, saturate(dot(toEye, uLightDirection) * -0.5 + 0.5));
        float through = pow(saturate(dot(-toEye, uLightDirection)), 6.0) * 1.2;
        vec3  amb   = mix(ambientAt(vWorld, vec3(0, -1, 0)), ambientAt(vWorld, vec3(0, 1, 0)), 0.65);
        vec3  light = amb + uLightColor * uLightIntensity * sun * (lit + through) * (1.0 / 3.14159265) + lampsAt(vWorld, toEye, 0.6) + vLightEm.rgb;
        col         = vColor.rgb * light * alpha;
    } else {
        // ---- flash ----
        float a     = atan(uv.y, uv.x);
        float rays  = pow(saturate(0.5 + 0.5 * cos(a * 5.0 + seed * 6.28)), 3.0);
        float shape = exp(-r * r * 9.0) + rays * exp(-r * 3.2) * 0.8;
        if (shape < 0.003) discard;
        col   = heat(0.95 - r * 0.6) * vColor.rgb * vLightEm.a * shape * (1.0 - age);
        alpha = 0.0;
    }
    FragColor = vec4(col, alpha) * soft;
}
