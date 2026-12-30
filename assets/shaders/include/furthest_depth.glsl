// furthest_depth.glsl - whether a box can be seen past what is drawn already: its nearest point
// against the furthest depth under it (the pyramid cluster_depth.comp makes).
#ifndef SE_FURTHEST_DEPTH
#define SE_FURTHEST_DEPTH

uniform mat4      uViewProj;  // the one uFurthest was drawn with
uniform sampler2D uFurthest;  // cluster_depth.comp's pyramid: the furthest depth under each texel
uniform int       uLevels;

// Whether something as near as `nearest`, within the rectangle lo to hi of the picture (0 to 1), can be seen past it.
bool seenPast(vec2 lo, vec2 hi, float nearest) {
    // The level at which the rectangle spans two texels a side at most.
    vec2  size  = vec2(textureSize(uFurthest, 0));
    vec2  span  = (clamp(hi, 0.0, 1.0) - clamp(lo, 0.0, 1.0)) * size;
    int   level = clamp(int(ceil(log2(max(max(span.x, span.y), 1.0)))), 0, uLevels - 1);
    ivec2 last  = textureSize(uFurthest, level) - 1;
    ivec2 a     = clamp(ivec2(floor(clamp(lo, 0.0, 1.0) * size)) >> level, ivec2(0), last);
    ivec2 b     = clamp(ivec2(floor(clamp(hi, 0.0, 1.0) * size)) >> level, ivec2(0), last);
    float furthest = 0.0;
    for (int j = a.y; j <= b.y; ++j)
        for (int i = a.x; i <= b.x; ++i) furthest = max(furthest, texelFetch(uFurthest, ivec2(i, j), level).r);
    return nearest - 2e-6 <= furthest;
}

// The same with up to kFine texels a side: a gap in what is in front hides nothing beside it. (8: of 4, 8, 16 and 32 the
// least time for a dense forest's frame.)
const int kFine = 8;
bool seenBetween(vec2 lo, vec2 hi, float nearest) {
    vec2  size  = vec2(textureSize(uFurthest, 0));
    ivec2 from  = ivec2(floor(clamp(lo, 0.0, 1.0) * size)), to = ivec2(floor(clamp(hi, 0.0, 1.0) * size));
    int   level = 0;
    while (level < uLevels - 1 && any(greaterThan((to >> level) - (from >> level), ivec2(kFine - 1)))) ++level;
    ivec2 last = textureSize(uFurthest, level) - 1, a = min(from >> level, last), b = min(to >> level, last);
    for (int j = a.y; j <= b.y; ++j)
        for (int i = a.x; i <= b.x; ++i)
            if (nearest - 2e-6 <= texelFetch(uFurthest, ivec2(i, j), level).r) return true;
    return false;
}

bool inFront(vec3 centre, vec3 half0, mat4 world) {
    mat4 m  = uViewProj * world;
    vec4 c  = m * vec4(centre, 1.0), x = m[0] * half0.x, y = m[1] * half0.y, z = m[2] * half0.z;
    vec2 lo = vec2(1e30), hi = vec2(-1e30);
    float nearest = 1e30;
    for (int i = 0; i < 8; ++i) {
        vec4 p = c + ((i & 1) != 0 ? x : -x) + ((i & 2) != 0 ? y : -y) + ((i & 4) != 0 ? z : -z);
        if (p.w <= 1e-4 || p.z < -p.w) return true;  // reaches the eye's plane
        vec3 q  = p.xyz / p.w * 0.5 + 0.5;
        lo      = min(lo, q.xy), hi = max(hi, q.xy);
        nearest = min(nearest, q.z);
    }
    if (any(lessThan(hi, vec2(0.0))) || any(greaterThan(lo, vec2(1.0)))) return true;  // (off that view: not known)
    return seenPast(lo, hi, nearest) && seenBetween(lo, hi, nearest);
}

#endif
