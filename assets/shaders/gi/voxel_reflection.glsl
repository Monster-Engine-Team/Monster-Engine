#ifdef SE_GATHER_RAY
uniform samplerCube uSky;
uniform float uMaxDistance, uSkyScale, uSkyLod;
vec3 reflectedSky(vec3 d, float rough) { return textureLod(uSky, d, uSkyLod).rgb * uSkyScale; }
#else
uniform float uMaxDistance;
vec3 reflectedSky(vec3 d, float rough);
#endif
#ifdef SE_MIRRORS
uniform vec3 uMirrorSunDir, uMirrorSunLight;

// The existing shape tree removes sub-voxel self hits at close contacts. Stop at
// any intervening mesh or moving body, and keep the number of mirror bounces bounded.
vec3 reflectedShapes(vec3 p, vec3 n, vec3 d, float rough, out float firstHit) {
    firstHit = -1.0;
    vec3 throughput = vec3(1.0), result = vec3(0.0);
    float alpha = rough * rough;
    for (int bounce = 0; bounce < 5; ++bounce) {
        vec3 origin = p + n * (bounce == 0 ? 0.0008 : 0.00025);
        int shape, level;
        float limit = closestStaticShape(origin, d, uMaxDistance, shape);
        if (limit == 0.0 && bounce == 0 && shape >= 0 && dot(occNormal(uOccShapes[shape], origin), d) > 0.0) {
            origin += n * max(0.0, -occApart(uOccShapes[shape], origin) + 0.0005);
            limit = closestStaticShape(origin, d, uMaxDistance, shape);
        }
        ivec3 cell;
        float dist;
        if (voxMarchElse(origin, d, 0.0, limit, level, cell, dist)) {
            vec3 inside = origin + d * (dist + 0.05 * voxSize(level));
            return result + throughput * voxRadianceCone(level, cell, inside, d, alpha * dist);
        }
        if (shape < 0) return result + throughput * reflectedSky(d, sqrt(alpha));
        OccluderShape hit = uOccShapes[shape];
        p = origin + d * limit;
        n = occNormal(hit, p);
        float r = hit.glow.w;
        if (r < 0.0 || r >= 0.4 || limit <= 0.0) {
            vec3 light;
            if (voxHeldAt(p, n, light)) result += throughput * light;
            break;
        }
        if (bounce == 0) firstHit = limit;
        float cosine = clamp(-dot(d, n), 0.0, 1.0);
        throughput *= mix(hit.color.rgb, vec3(1.0), pow(1.0 - cosine, 5.0));
        alpha = min(1.0, alpha + r * r);
        d = reflect(d, n);
        float alignment = dot(d, uMirrorSunDir);
        if (alignment > 0.95 && dot(n, uMirrorSunDir) > 0.0) {
            float a2 = max(alpha * alpha, 1e-5);
            float den = 0.5 * (1.0 - min(alignment, 1.0)) * (1.0 - a2) + a2;
            float peak = a2 / (12.56637 * den * den);
            peak = min(peak, 1.0 / max(16.0 * rough * rough, 1e-4));
            vec3 start = p + n * 0.0005;
            if (closestStatic(start, uMirrorSunDir, uMaxDistance) >= uMaxDistance &&
                !voxMarchElse(start, uMirrorSunDir, 0.0, uMaxDistance, level, cell, dist))
                result += throughput * uMirrorSunLight * peak;
        }
    }
    return result;
}
#endif
