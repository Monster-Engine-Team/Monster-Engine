#ifndef TRACED_SHADOW_GLSL
#define TRACED_SHADOW_GLSL
// =============================================================================
// Whether a straight line meets what stands still (SceneRenderer::SetStaticOccluders).
// =============================================================================
// The lamps' shadows of the level are followed as rays, from the point to the lamp, through
// a tree of boxes round boxes over the level's shapes: exact where things meet, however thin
// a wall (a shadow map pushed back to keep surfaces off their own shadow let a lamp through a
// thin wall where it met the next one). uOccluderCount is 0 unless the renderer sets it: then
// nothing is traced and the shadow maps hold everything, as before.

struct OccluderNode {
    vec3 lo;
    int  next;   // a leaf (count > 0): its first shape; else its second child (the first is the node after it)
    vec3 hi;
    int  count;  // a leaf: how many shapes; else -1 - the axis it is cut along
};
struct OccluderShape {
    vec4 centerKind;  // xyz: centre; w: 0 a box, 1 a ball, 2 a cylinder along its own y
    vec4 size;        // a box's half size; a ball's radius in x; a cylinder's radius in x, half its height in y; w: 1 if it glows
    vec4 rotation;    // a quaternion, xyz w
    vec4 color;       // rgb: the share of each colour it sends back (linear; 0: it sends nothing); a: 1 where that is what is drawn of it
    vec4 glow;        // rgb: emission before exposure. w: conductor roughness, negative for non-mirrors.
};
layout(std430, binding = 4) readonly buffer OccluderNodes { OccluderNode uOccNodes[]; };
layout(std430, binding = 5) readonly buffer OccluderShapes { OccluderShape uOccShapes[]; };
uniform int uOccluderCount;
uniform int uOccGlowing;  // 1: what glows is met too (else it is not there: a lamp stands in the bulb that glows for it)
bool occPast = false;     // (what glows let by all the same: for a ray to a lamp)
bool occThere(vec4 size) { return size.w < 0.5 || (uOccGlowing == 1 && !occPast); }

vec3 occRotate(vec4 q, vec3 v) { return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v); }

// 1 / d without dividing by zero (a ray along an axis).
vec3 occInverse(vec3 d) {
    return 1.0 / vec3(abs(d.x) < 1e-8 ? 1e-8 : d.x, abs(d.y) < 1e-8 ? 1e-8 : d.y, abs(d.z) < 1e-8 ? 1e-8 : d.z);
}

// Whether o + t d, t from 0 to len, meets shape s (starting inside it counts: inside matter is dark).
bool occHits(OccluderShape s, vec3 o, vec3 d, float len) {
    vec4  qi   = vec4(-s.rotation.xyz, s.rotation.w);
    vec3  lo   = occRotate(qi, o - s.centerKind.xyz);
    vec3  ld   = occRotate(qi, d);
    vec3  h    = s.size.xyz;
    int   kind = int(s.centerKind.w + 0.5);
    if (kind == 1) {
        float r = h.x, b = dot(lo, ld), c = dot(lo, lo) - r * r;
        if (c <= 0.0) return true;
        float disc = b * b - c;
        if (disc < 0.0) return false;
        float t = -b - sqrt(disc);
        return t >= 0.0 && t <= len;
    }
    vec3  inv = occInverse(ld);
    float tmin, tmax;
    if (kind == 2) {
        float ty0 = (-h.y - lo.y) * inv.y, ty1 = (h.y - lo.y) * inv.y;
        tmin = min(ty0, ty1);
        tmax = max(ty0, ty1);
        float a = ld.x * ld.x + ld.z * ld.z, b = lo.x * ld.x + lo.z * ld.z, c = lo.x * lo.x + lo.z * lo.z - h.x * h.x;
        if (a < 1e-10) {
            if (c > 0.0) return false;
        } else {
            float disc = b * b - a * c;
            if (disc < 0.0) return false;
            float q = sqrt(disc);
            tmin = max(tmin, (-b - q) / a);
            tmax = min(tmax, (-b + q) / a);
        }
    } else {
        vec3 t0 = (-h - lo) * inv, t1 = (h - lo) * inv;
        vec3 a = min(t0, t1), b = max(t0, t1);
        tmin = max(a.x, max(a.y, a.z));
        tmax = min(b.x, min(b.y, b.z));
    }
    return tmax >= max(tmin, 0.0) && tmin <= len;
}

// Whether the straight line from `from` to `to` meets anything that stands still.
bool occludedStatic(vec3 from, vec3 to) {
    if (uOccluderCount <= 0) return false;
    vec3  d   = to - from;
    float len = length(d);
    if (len < 1e-4) return false;
    d /= len;
    vec3 inv = occInverse(d);
    int  stack[32];
    int  sp = 0, i = 0;
    for (int guard = 0; guard < 4096; ++guard) {
        OccluderNode n  = uOccNodes[i];
        vec3         t0 = (n.lo - from) * inv, t1 = (n.hi - from) * inv;
        vec3         a  = min(t0, t1), b = max(t0, t1);
        float        tmin = max(max(a.x, a.y), max(a.z, 0.0)), tmax = min(min(b.x, b.y), min(b.z, len));
        if (tmin <= tmax) {
            if (n.count > 0) {
                for (int k = 0; k < n.count; ++k) {
                    if (occHits(uOccShapes[n.next + k], from, d, len) && occThere(uOccShapes[n.next + k].size)) return true;
                }
            } else {
                // The side the ray reaches first, first: what shadows a point is mostly near it.
                if (sp == 32) return true;  // (never, for a tree of this depth; but when in doubt, dark)
                bool back  = d[-n.count - 1] < 0.0;
                stack[sp++] = back ? i + 1 : n.next;
                i           = back ? n.next : i + 1;
                continue;
            }
        }
        if (sp == 0) return false;
        i = stack[--sp];
    }
    return true;  // (never: the walk ends long before)
}

// How far along o + t d shape s is met, t from 0 to len (0: o is inside it); below 0: not met.
float occEnter(OccluderShape s, vec3 o, vec3 d, float len) {
    vec4  qi   = vec4(-s.rotation.xyz, s.rotation.w);
    vec3  lo   = occRotate(qi, o - s.centerKind.xyz);
    vec3  ld   = occRotate(qi, d);
    vec3  h    = s.size.xyz;
    int   kind = int(s.centerKind.w + 0.5);
    if (kind == 1) {
        float r = h.x, b = dot(lo, ld), c = dot(lo, lo) - r * r;
        if (c <= 0.0) return 0.0;
        float disc = b * b - c;
        if (disc < 0.0) return -1.0;
        float t = -b - sqrt(disc);
        return t >= 0.0 && t <= len ? t : -1.0;
    }
    vec3  inv = occInverse(ld);
    float tmin, tmax;
    if (kind == 2) {
        float ty0 = (-h.y - lo.y) * inv.y, ty1 = (h.y - lo.y) * inv.y;
        tmin = min(ty0, ty1);
        tmax = max(ty0, ty1);
        float a = ld.x * ld.x + ld.z * ld.z, b = lo.x * ld.x + lo.z * ld.z, c = lo.x * lo.x + lo.z * lo.z - h.x * h.x;
        if (a < 1e-10) {
            if (c > 0.0) return -1.0;
        } else {
            float disc = b * b - a * c;
            if (disc < 0.0) return -1.0;
            float q = sqrt(disc);
            tmin = max(tmin, (-b - q) / a);
            tmax = min(tmax, (-b + q) / a);
        }
    } else {
        vec3 t0 = (-h - lo) * inv, t1 = (h - lo) * inv;
        vec3 a = min(t0, t1), b = max(t0, t1);
        tmin = max(a.x, max(a.y, a.z));
        tmax = min(b.x, min(b.y, b.z));
    }
    return tmax >= max(tmin, 0.0) && tmin <= len ? max(tmin, 0.0) : -1.0;
}

// The way out of shape s at a point p on its surface (world space).
vec3 occNormal(OccluderShape s, vec3 p) {
    vec4 qi   = vec4(-s.rotation.xyz, s.rotation.w);
    vec3 lp   = occRotate(qi, p - s.centerKind.xyz);
    vec3 h    = max(s.size.xyz, vec3(1e-6));
    int  kind = int(s.centerKind.w + 0.5);
    vec3 n;
    if (kind == 1) {
        n = lp;
    } else if (kind == 2) {
        n = abs(lp.y) / h.y > length(lp.xz) / h.x ? vec3(0.0, sign(lp.y), 0.0) : vec3(lp.x, 0.0, lp.z);
    } else {
        vec3 a = abs(lp) / h;
        n = a.x >= a.y && a.x >= a.z ? vec3(sign(lp.x), 0.0, 0.0) : a.y >= a.z ? vec3(0.0, sign(lp.y), 0.0) : vec3(0.0, 0.0, sign(lp.z));
    }
    return normalize(occRotate(s.rotation, n));
}

// closestStatic, and which shape it met (-1: none within len).
float closestStaticShape(vec3 from, vec3 d, float len, out int shape) {
    shape = -1;
    if (uOccluderCount <= 0) return len;
    vec3  inv  = occInverse(d);
    float best = len;
    int   stack[32];
    int   sp = 0, i = 0;
    for (int guard = 0; guard < 4096; ++guard) {
        OccluderNode n  = uOccNodes[i];
        vec3         t0 = (n.lo - from) * inv, t1 = (n.hi - from) * inv;
        vec3         a  = min(t0, t1), b = max(t0, t1);
        float        tmin = max(max(a.x, a.y), max(a.z, 0.0)), tmax = min(min(b.x, b.y), min(b.z, best));
        if (tmin <= tmax) {
            if (n.count > 0) {
                for (int k = 0; k < n.count; ++k) {
                    float t = occEnter(uOccShapes[n.next + k], from, d, best);
                    if (t >= 0.0 && (t < best || shape < 0) && occThere(uOccShapes[n.next + k].size)) best = t, shape = n.next + k;
                }
            } else if (sp < 32) {
                bool back  = d[-n.count - 1] < 0.0;
                stack[sp++] = back ? i + 1 : n.next;
                i           = back ? n.next : i + 1;
                continue;
            }
        }
        if (sp == 0) break;
        i = stack[--sp];
    }
    return best;
}

// How far from `from` along d (unit) the first thing that stands still is: `len` where nothing
// is met within it, 0 where `from` is inside something.
float closestStatic(vec3 from, vec3 d, float len) {
    int shape;
    return closestStaticShape(from, d, len, shape);
}

#endif
