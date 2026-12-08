#version 430 core

// The occlusion's mean over a square round the pixel (ssao.frag's slices turn in a 4 x 4 pattern:
// the mean is what is right), of what lies on the pixel's own surface only. A neighbour off the
// plane the pixel's normal gives (further back or in front, by more than a few hundredths of the
// distance) is another surface: a body against what is behind it. Averaged in as it was, the
// occlusion in the creases of the near one darkened a ring of the far one round it, and the far
// one's open sky lit the near one's outline (the halo of screen-space occlusion).

out float FragColor;
in vec2 vTexCoord;

uniform sampler2D uSSAOTexture;
uniform sampler2D uDepthTexture;
uniform sampler2D uNormalTexture;   // world normal, signed
uniform mat4 uInvProjection;
uniform mat4 uView;
uniform int uBlurSize;
uniform int uBilateral;             // 0: every neighbour counts (the plain box, to compare)

vec3 viewPosition(vec2 uv, float depth) {
    vec4 view = uInvProjection * vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    return view.xyz / view.w;
}

void main() {
    vec2  texel = 1.0 / vec2(textureSize(uSSAOTexture, 0));
    float depth = texture(uDepthTexture, vTexCoord).r;
    if (depth >= 1.0) {
        FragColor = 1.0;
        return;
    }
    vec3  P = viewPosition(vTexCoord, depth);
    vec3  N = texture(uNormalTexture, vTexCoord).rgb;
    bool  plane = uBilateral != 0 && length(N) > 0.1;
    N = plane ? normalize(mat3(uView) * normalize(N)) : vec3(0.0);
    // How far off the plane still counts as the same surface: 3% of the distance, and 2 cm.
    float reach = 0.03 * -P.z + 0.02;

    // With an even size the square's two edges fall on the same column (row) of the 4 x 4 pattern:
    // each edge at half weight, every cell of the pattern counts the same.
    float edge = (uBlurSize & 1) == 0 ? 0.5 : 1.0;
    float sum = 0.0, weight = 0.0;
    for (int x = -uBlurSize; x <= uBlurSize; ++x) {
        for (int y = -uBlurSize; y <= uBlurSize; ++y) {
            vec2  uv = vTexCoord + vec2(float(x), float(y)) * texel;
            float w  = (abs(x) == uBlurSize ? edge : 1.0) * (abs(y) == uBlurSize ? edge : 1.0);
            if (plane) {
                float d = texture(uDepthTexture, uv).r;
                if (d >= 1.0) continue;  // (the sky: nothing there to occlude)
                float off = abs(dot(viewPosition(uv, d) - P, N));
                w *= clamp(2.0 - 2.0 * off / reach, 0.0, 1.0);  // whole to half the reach, none at it
            }
            sum += w * texture(uSSAOTexture, uv).r;
            weight += w;
        }
    }
    FragColor = clamp(sum / max(weight, 1e-4), 0.0, 1.0);
}
