// The share of the half sphere by the cosine that is open at a surface, as far as what is within `reach` shuts it: one slice through the
// eye's way at a time, the integral of each in closed form (Jimenez et al. 2016, "Practical Realtime Strategies for Accurate Indirect
// Occlusion", equations 7 and 10).
uniform vec3 uEye, uEyeRight, uEyeUp;
const int kOcclusionSteps = 3;  // a side

float occlusionSide(ivec2 px, vec3 p, vec3 v, vec2 along, float pixels, float reach, float jitter, float lowest) {
    float highest = lowest;
    for (int i = 0; i < kOcclusionSteps; ++i) {
        float s  = (float(i) + jitter) / float(kOcclusionSteps);
        ivec2 q  = px + ivec2(round(along * max(s * pixels, float(i + 1))));
        if (any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, uScreen))) break;
        vec4 at = surfaceAt(q);
        if (at.w <= 0.0) continue;
        vec3  d = at.xyz - p;
        float l = length(d), fade = clamp(2.0 - 2.0 * l / reach, 0.0, 1.0);  // (whole to half the reach, none at its end)
        highest = max(highest, mix(lowest, dot(d, v) / max(l, 1e-5), fade));
    }
    return highest;
}
float occlusionSlice(ivec2 px, vec4 at, vec3 n, float turn, float jitter, float pixels) {
    vec3  p = at.xyz, v = normalize(uEye - p);
    vec2  o = vec2(cos(turn), sin(turn));
    vec3  across = uEyeRight * o.x + uEyeUp * o.y, side = across - v * dot(across, v), axis = normalize(cross(across, v));
    vec3  flat1 = n - axis * dot(n, axis);
    float size = length(flat1), cosN = clamp(dot(flat1, v) / max(size, 1e-5), -1.0, 1.0), lean = sign(dot(side, flat1)) * acos(cosN);
    float reach = pixels * uPixelScale * at.w;
    float h1 = acos(occlusionSide(px, p, v, o, pixels, reach, jitter, cos(lean + 0.5 * kPi)));
    float h0 = -acos(occlusionSide(px, p, v, -o, pixels, reach, jitter, cos(lean - 0.5 * kPi)));
    h0 = lean + max(h0 - lean, -0.5 * kPi), h1 = lean + min(h1 - lean, 0.5 * kPi);
    vec2 h = vec2(h0, h1);
    vec2 arc = 0.25 * (-cos(2.0 * h - lean) + cosN + 2.0 * h * sin(lean));
    return size * (arc.x + arc.y);
}
