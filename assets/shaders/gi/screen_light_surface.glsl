// The surfaces the eye sees, from the G-buffer.
uniform sampler2D uDepth, uNormal;
uniform mat4      uInvViewProj;
uniform ivec2     uScreen;
uniform float     uPixelScale;  // m a pixel, 1 m before the eye

// A pixel's place in the world and how far before the eye it is (w 0: no surface there).
vec4 surfaceAt(ivec2 px) {
    float depth = texelFetch(uDepth, px, 0).r;
    if (depth >= 0.99999) return vec4(0.0);
    vec4 w = uInvViewProj * vec4((vec2(px) + 0.5) / vec2(uScreen) * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    return vec4(w.xyz / w.w, 1.0 / w.w);
}
