uniform int   uChangedCount;
uniform vec4  uChangedAt[8];   // a ball the light has changed in
uniform float uChangedKept[8];
float changedKept(vec3 p, float most) {
    float kept = most;
    for (int i = 0; i < uChangedCount; ++i) {
        float far = smoothstep(uChangedAt[i].w, 2.0 * uChangedAt[i].w, distance(p, uChangedAt[i].xyz));
        kept = min(kept, mix(min(uChangedKept[i], most), most, far));
    }
    return kept;
}
