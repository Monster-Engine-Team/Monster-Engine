bool worldBlocked(vec3 a, vec3 b) {
    vec3  d = b - a;
    float t = length(d), th;
    int   lv;
    ivec3 cell;
    return t > 1e-4 && (occludedStatic(a, b) || voxMarchElse(a, d / t, 0.0, t, lv, cell, th) || voxBack);
}
