#version 430 core
// The sun, by how much of its disc is seen, and the picture's strongest lights, without reading anything back. Steps in uStep:
//   0: what is over the threshold, small; 1: by tiles, how much, where its middle is and how wide it spreads;
//   2: the sun, then the strongest tiles, strongest first. A light across two tiles is two, each with its part: it moves over evenly.
layout(location = 0) out vec4 Light;  // rgb: light x share of the picture's area, a: its luminance
layout(location = 1) out vec4 Place;  // xy: its middle, 0 to 1 across the picture, z: variance, in picture widths squared

in vec2 vTexCoord;

uniform sampler2D uSource;
uniform sampler2D uPlaces;   // step 2: the tiles' places
uniform sampler2D uAdapted;  // step 0: the eye's adapted luminance
uniform int       uStep;
uniform int       uLights;
uniform vec2      uTexel;
uniform vec4      uExposure;  // scale, key (0: no adaptation), least, most
uniform float     uThreshold;
uniform sampler2D uDepth;      // the scene's; its sky is 1
uniform sampler2D uPicture;    // step 2: the whole picture
uniform vec2      uSunPlace;   // LensFlare::Sun
uniform vec2      uSunRadius;
uniform vec3      uSunLight;

float luminance(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }

void findBright() {
    float exposure = uExposure.x;
    if (uExposure.y > 0.0) exposure *= clamp(uExposure.y / max(texelFetch(uAdapted, ivec2(0), 0).r, 1e-4), uExposure.z, uExposure.w);
    vec3 sum = vec3(0.0);
    for (int i = 0; i < 4; ++i) {
        vec2 at = vTexCoord + (vec2(i & 1, i >> 1) * 4.0 - 2.0) * uTexel;
        vec3 c  = textureLod(uSource, at, 0.0).rgb;
        if (dot(uSunLight, uSunLight) > 0.0 && textureLod(uDepth, at, 0.0).r >= 1.0) continue;  // (the sky's one light is the sun)
        // (A soft start: nothing at the threshold, all of the light well over it.)
        sum += c * max(1.0 - uThreshold / max(luminance(c) * exposure, 1e-6), 0.0);
    }
    Light = vec4(min(sum * 0.25, vec3(6e4)), 1.0);
}

void gatherTile() {
    ivec2 size = textureSize(uSource, 0), tile = ivec2(gl_FragCoord.xy);
    ivec2 first = tile * size / ivec2(16, 9), last = (tile + 1) * size / ivec2(16, 9);
    vec3  sum = vec3(0.0);
    vec2  middle = vec2(0.0);
    float square = 0.0, tall = float(size.y) / float(size.x);
    for (int y = first.y; y < last.y; ++y)
        for (int x = first.x; x < last.x; ++x) {
            vec3 c = texelFetch(uSource, ivec2(x, y), 0).rgb;
            if (c.r + c.g + c.b <= 0.0) continue;
            float l  = luminance(c);
            vec2  at = (vec2(x, y) + 0.5) / vec2(size);
            sum += c;
            middle += l * at;
            square += l * dot(at * vec2(1.0, tall), at * vec2(1.0, tall));
        }
    float all = max(luminance(sum), 1e-9);
    middle /= all;
    Light = vec4(sum, luminance(sum)) / float(size.x * size.y);
    Place = vec4(middle, max(square / all - dot(middle * vec2(1.0, tall), middle * vec2(1.0, tall)), 0.0), 0.0);
}

ivec2 tileOf(int i) { return ivec2(i % 16, i / 16); }

// The disc's share that nothing stands before. Half floats and the sky's shader cut its light at 12; a cloud lit by it is
// under half of that.
float sunSeen() {
    const int kTaps = 64;
    float seen = 0.0;
    for (int i = 0; i < kTaps; ++i) {
        float turn = float(i) * 2.39996323;
        vec2  at   = uSunPlace + uSunRadius * sqrt((float(i) + 0.5) / float(kTaps)) * vec2(cos(turn), sin(turn));
        if (at != clamp(at, vec2(0.0), vec2(1.0)) || textureLod(uDepth, at, 0.0).r < 1.0) continue;
        vec3 c = textureLod(uPicture, at, 0.0).rgb;
        seen += smoothstep(6.0, 11.5, max(c.r, max(c.g, c.b)));
    }
    return seen / float(kTaps);
}

void pickStrongest() {
    int   wanted = int(gl_FragCoord.x) - 1;
    float next   = 0.0;
    Light = Place = vec4(0.0);
    if (wanted < 0) {
        if (dot(uSunLight, uSunLight) <= 0.0) return;
        vec3 light = uSunLight * sunSeen();
        Light = vec4(light, luminance(light));
        Place = vec4(uSunPlace, 0.5 * uSunRadius.x * uSunRadius.x, 0.0);
        return;
    }
    for (int i = 0; i < 144; ++i) {
        vec4 mine = texelFetch(uSource, tileOf(i), 0);
        if (mine.a <= 0.0) continue;
        int stronger = 0;
        for (int j = 0; j < 144; ++j) {
            float other = texelFetch(uSource, tileOf(j), 0).a;
            if (other > mine.a || (other == mine.a && j < i)) ++stronger;
        }
        if (stronger == wanted) Light = mine, Place = texelFetch(uPlaces, tileOf(i), 0);
        if (stronger == uLights - 1) next = mine.a;
    }
    // Less the first one left out: where the order changes, nothing appears or goes.
    if (Light.a > 0.0) Light *= max(1.0 - next / Light.a, 0.0);
}

void main() {
    Place = vec4(0.0);
    if (uStep == 0) findBright();
    else if (uStep == 1) gatherTile();
    else pickStrongest();
}
