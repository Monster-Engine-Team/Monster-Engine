// Whether a triangle is on one of the shapes: its corners and its middle within 2.5 cm of that shape's surface (a shape
// is a bevel smaller than what is drawn of it).
const float kOnShape = 0.025;
float occApart(OccluderShape s, vec3 p) {
    vec3 q = abs(occRotate(vec4(-s.rotation.xyz, s.rotation.w), p - s.centerKind.xyz)), h = s.size.xyz;
    int  kind = int(s.centerKind.w + 0.5);
    if (kind == 1) return length(q) - h.x;
    q = kind == 2 ? vec3(length(q.xz) - h.x, q.y - h.y, -1e3) : q - h;
    return length(max(q, vec3(0.0))) + min(max(q.x, max(q.y, q.z)), 0.0);
}
bool onShape(vec3 a, vec3 b, vec3 c) {
    if (uOccluderCount <= 0) return false;
    vec3 lo = min(a, min(b, c)), hi = max(a, max(b, c)), mid = (a + b + c) / 3.0;
    int  stack[32], sp = 0, i = 0;
    for (int guard = 0; guard < 4096; ++guard) {
        OccluderNode n = uOccNodes[i];
        if (all(greaterThanEqual(lo, n.lo - kOnShape)) && all(lessThanEqual(hi, n.hi + kOnShape))) {
            if (n.count <= 0 && sp < 32) { stack[sp++] = n.next, i = i + 1; continue; }
            for (int k = 0; k < n.count; ++k) {
                OccluderShape s = uOccShapes[n.next + k];
                if (max(max(abs(occApart(s, a)), abs(occApart(s, b))), max(abs(occApart(s, c)), abs(occApart(s, mid)))) < kOnShape) return true;
            }
        }
        if (sp == 0) return false;
        i = stack[--sp];
    }
    return false;
}
