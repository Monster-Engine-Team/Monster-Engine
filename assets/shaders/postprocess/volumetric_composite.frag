#version 430 core

// Lays the half-resolution volumetric light over the picture: the scene seen through the air,
// plus what the air scatters. The four half-resolution texels round each pixel are weighted by
// how near their depth is to the pixel's own, so that the mist does not bleed over the edge of
// what stands in front of it.

in vec2 vTexCoord;
out vec4 FragColor;

uniform sampler2D uSceneTexture;   // HDR, linear
uniform sampler2D uAirTexture;     // rgb: scattered light, a: what comes through
uniform sampler2D uDepthTexture;   // the scene's depth, full resolution
uniform vec2      uAirTexel;       // one texel of the half-resolution target

float linearish(float d) { return 1.0 / max(1.0 - d, 1e-5); }  // grows with distance; enough to compare depths

void main() {
    vec3  scene = texture(uSceneTexture, vTexCoord).rgb;
    float here  = linearish(texture(uDepthTexture, vTexCoord).r);
    vec2  base  = vTexCoord / uAirTexel - 0.5;
    vec2  f     = fract(base);
    vec2  uv0   = (floor(base) + 0.5) * uAirTexel;
    vec4  sum   = vec4(0.0);
    float total = 0.0;
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 2; ++x) {
            vec2  uv = uv0 + vec2(float(x), float(y)) * uAirTexel;
            float d  = linearish(texture(uDepthTexture, uv).r);  // the depth that texel was worked out at
            float w  = (x == 0 ? 1.0 - f.x : f.x) * (y == 0 ? 1.0 - f.y : f.y);
            w       *= 1.0 / (1e-3 + abs(d - here) / max(here, 1e-3) * 24.0);
            sum   += texture(uAirTexture, uv) * w;
            total += w;
        }
    }
    vec4 air = total > 0.0 ? sum / total : texture(uAirTexture, vTexCoord);
    FragColor = vec4(scene * air.a + air.rgb, 1.0);
}
