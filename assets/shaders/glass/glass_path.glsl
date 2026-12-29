// The way of the light through a pane with smooth faces (Snell), and the spread rough ones give it.
#include "../include/glass_facts.glsl"

const float kIndex = 1.5;  // window glass: a mirror of 4 % straight on

struct GlassPath {
    vec3  from;     // where it leaves the pane
    vec3  way;      // where to, length 1
    vec3  normal;   // the pane's face towards the eye
    float alpha;    // GGX width of its faces
    float cosine;   // of the eye's ray to that face
    bool  bent;
};

// Through two faces, as image-space refraction does it (Wyman 2005): in at the front, out at the back face found where
// the bent ray meets it. A sheet's back face is its mesh's own plane, no thickness between.
GlassPath glassPath(vec4 front, sampler2D backFaces, vec2 uv) {
    GlassPath path;
    vec3 eyeRay   = rayThrough(uv);
    vec3 seen     = normalize(eyeRay);
    vec3 shaded   = unpackGlassNormal(front.x);
    path.normal   = unpackGlassNormal(front.y);
    path.alpha    = front.z >= 2.0 ? front.z - 2.0 : front.z;
    path.cosine   = clamp(-dot(seen, path.normal), 0.05, 1.0);
    path.from     = eyeRay * front.w;
    path.way      = seen;
    path.bent     = false;
    vec3 inside   = refract(seen, dot(shaded, seen) < 0.0 ? shaded : path.normal, 1.0 / kIndex);
    vec3 backNormal = path.normal;
    vec4 back     = texture(backFaces, uv);
    if (front.z >= 2.0 && back.w > front.w) {
        vec3 out_ = path.from;
        for (int i = 0; i < 3; ++i) {
            out_ = path.from + inside * max(back.w - front.w, 0.0) / max(-inside.z, 0.05);
            vec4 there = texture(backFaces, placeOnScreen(out_));
            if (there.w <= front.w) break;
            back = there;
        }
        path.from  = out_;
        backNormal = -unpackGlassNormal(back.x);
    } else if (distance(shaded, path.normal) < 1e-3) {
        return path;  // a flat sheet: straight through
    }
    path.bent   = true;
    vec3 leaves = refract(inside, backNormal, kIndex);
    path.way    = dot(leaves, leaves) > 0.0 ? leaves : inside;  // (past the critical angle: nothing of the light goes on; shown as within)
    return path;
}

// The light that leaves a thin pane with two rough faces, as slopes round `way`: fitted to a Monte Carlo of both faces
// (GGX, Walter et al. 2007; normals as in Heitz 2018), lobefit.py in the notes. Widths are the median radius.
struct GlassLobe {
    vec3  across, along;  // unit, square to the way: in the plane of incidence, and out of it
    vec2  width;
    float shift;          // of its middle, in the plane of incidence
    float tail;           // 1: GGX's own; under it, cut shorter
};

GlassLobe glassLobe(GlassPath path) {
    GlassLobe lobe;
    float a = max(path.alpha, 1e-5), s = 1.0 / path.cosine;
    vec3 across = path.normal - dot(path.normal, path.way) * path.way;
    lobe.across = dot(across, across) > 1e-6 ? normalize(across) : normalize(cross(path.way, vec3(0.0, 1.0, 0.0)));
    lobe.along  = cross(path.way, lobe.across);
    float inPlane    = 1.972 * pow(s, 1.295) / (1.0 + 1.413 * pow(a, 1.046) * pow(s, 1.881));
    float outOfPlane = 1.790 * (1.0 + 1.133 * (s - 1.0) / (s + 2.309)) / (1.0 + 1.210 * pow(a, 1.407) * pow(s, 0.524));
    lobe.width = (kIndex - 1.0) * a * vec2(inPlane, outOfPlane);
    lobe.shift = -(s - 1.0) * 0.932 * a * pow(s, -1.398) / (pow(a, 1.109) + 1.810 * pow(s, -1.538));
    lobe.tail  = clamp(0.961 - 0.120 * a - 0.074 * (s - 1.0) / s, 0.0, 0.99);
    return lobe;
}
