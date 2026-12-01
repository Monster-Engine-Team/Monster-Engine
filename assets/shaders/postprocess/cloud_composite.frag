#version 430 core

// Lays the half-resolution clouds over the picture. The nine half-resolution texels round each
// pixel are blended, each by how near it is and by how near its depth is to the pixel's own: the
// grain the march's stagger leaves is smoothed away, and no cloud bleeds over the edge of a
// building that stands in front of it.

in vec2 vTexCoord;
out vec4 FragColor;

uniform sampler2D uSceneTexture;   // HDR, linear
uniform sampler2D uAirTexture;     // rgb: the cloud's light, a: what comes through it
uniform sampler2D uDepthTexture;   // the scene's depth, full resolution
uniform vec2      uAirTexel;       // one texel of the half-resolution target
uniform int       uShowThrough;    // 1: the picture is what comes through the clouds, white where all of it does (to measure them)

float linearish(float d) { return 1.0 / max(1.0 - d, 1e-5); }  // grows with distance; enough to compare depths

void main() {
    vec3  scene = texture(uSceneTexture, vTexCoord).rgb;
    float here  = linearish(texture(uDepthTexture, vTexCoord).r);
    vec2  base  = vTexCoord / uAirTexel - 0.5;
    vec2  mid   = (floor(base + 0.5) + 0.5) * uAirTexel;  // the nearest half-resolution texel's middle
    vec4  sum   = vec4(0.0);
    float total = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec2  uv = mid + vec2(float(x), float(y)) * uAirTexel;
            vec2  o  = (uv - vTexCoord) / uAirTexel;
            float w  = exp(-dot(o, o) * 0.9);
            float d  = linearish(texture(uDepthTexture, uv).r);  // the depth that texel was worked out at
            w       *= 1.0 / (1e-3 + abs(d - here) / max(here, 1e-3) * 24.0);
            sum   += texture(uAirTexture, uv) * w;
            total += w;
        }
    }
    vec4 air = total > 0.0 ? sum / total : texture(uAirTexture, vTexCoord);
    FragColor = uShowThrough == 1 ? vec4(vec3(air.a), 1.0) : vec4(scene * air.a + air.rgb, 1.0);
}
