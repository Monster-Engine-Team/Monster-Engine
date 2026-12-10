#version 430 core

// Each probe's light, its parts (local_gi_gather.frag) added up, blended over a few frames with
// what the same probe of the world held before (LocalGiPass). Six layers: all the bounced light
// a colour, then what came after the first bounce.

in vec2 vTexCoord;
layout(location = 0) out vec4 Out0;
layout(location = 1) out vec4 Out1;
layout(location = 2) out vec4 Out2;
layout(location = 3) out vec4 Out3;
layout(location = 4) out vec4 Out4;
layout(location = 5) out vec4 Out5;

uniform vec4  uGiInfo;       // xyz: probes along x, y, z
uniform vec4  uGiShift[2];   // probes each level's box moved by since the last frame
uniform float uGiBlend;      // the share of this frame's light taken (1: all of it)
uniform int   uGiSplit;      // parts a probe
layout(binding = 0) uniform sampler2DArray uPrev;
layout(binding = 1) uniform sampler2DArray uParts;

void main() {
    int   nx = int(uGiInfo.x + 0.5), ny = int(uGiInfo.y + 0.5), nz = int(uGiInfo.z + 0.5);
    ivec2 px = ivec2(gl_FragCoord.xy);
    int   level = px.y / ny;
    ivec3 c  = ivec3(px.x % nx, px.y % ny, px.x / nx);
    vec4  v[6];
    for (int l = 0; l < 6; ++l) {
        v[l] = vec4(0.0);
        for (int k = 0; k < uGiSplit; ++k) v[l] += texelFetch(uParts, ivec3(px.x * uGiSplit + k, px.y, l), 0);
    }
    ivec3 was = c + ivec3(round(uGiShift[level].xyz));
    if (uGiBlend < 1.0 && all(greaterThanEqual(was, ivec3(0))) && all(lessThan(was, ivec3(nx, ny, nz)))) {
        ivec2 at = ivec2(was.x + was.z * nx, was.y + level * ny);
        for (int l = 0; l < 6; ++l) v[l] = mix(texelFetch(uPrev, ivec3(at, l), 0), v[l], uGiBlend);
    }
    Out0 = v[0], Out1 = v[1], Out2 = v[2], Out3 = v[3], Out4 = v[4], Out5 = v[5];
}
