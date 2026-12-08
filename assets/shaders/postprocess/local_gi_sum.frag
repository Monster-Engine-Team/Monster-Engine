#version 430 core

// Each probe's light, its parts (local_gi_gather.frag) added up, blended over a few frames with
// what the same probe of the world held before (LocalGiPass).

in vec2 vTexCoord;
layout(location = 0) out vec4 OutRed;
layout(location = 1) out vec4 OutGreen;
layout(location = 2) out vec4 OutBlue;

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
    vec4  r = vec4(0.0), g = vec4(0.0), b = vec4(0.0);
    for (int k = 0; k < uGiSplit; ++k) {
        ivec2 at = ivec2(px.x * uGiSplit + k, px.y);
        r += texelFetch(uParts, ivec3(at, 0), 0);
        g += texelFetch(uParts, ivec3(at, 1), 0);
        b += texelFetch(uParts, ivec3(at, 2), 0);
    }
    ivec3 was = c + ivec3(round(uGiShift[level].xyz));
    if (uGiBlend < 1.0 && all(greaterThanEqual(was, ivec3(0))) && all(lessThan(was, ivec3(nx, ny, nz)))) {
        ivec2 at = ivec2(was.x + was.z * nx, was.y + level * ny);
        r = mix(texelFetch(uPrev, ivec3(at, 0), 0), r, uGiBlend);
        g = mix(texelFetch(uPrev, ivec3(at, 1), 0), g, uGiBlend);
        b = mix(texelFetch(uPrev, ivec3(at, 2), 0), b, uGiBlend);
    }
    OutRed = r, OutGreen = g, OutBlue = b;
}
