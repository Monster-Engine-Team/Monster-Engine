// The grid of views an octahedral impostor was photographed from (TextureMaterial::kShadingOctahedral): a square folded onto a
// sphere, or onto its upper half. All in the model's space.
#ifndef SE_OCTAHEDRAL_GLSL
#define SE_OCTAHEDRAL_GLSL
uniform vec4 uOctaPlace;  // the model's center, and half the width of a picture (m)
uniform vec4 uOctaGrid;   // views along a side, 1: of the whole sphere, the card's strips, cells along a side of their table
uniform vec4 uOctaHow;    // 1: the nearest picture, 2: one of three, picked by each pixel, 3: the three blended, 4: the three traced (octahedral.frag); the relief's share (0 flat, 1 whole), m a shadow is pushed back, the model's radius
uniform vec4 uOctaFine;   // how far the cut-off strays from uAlphaCutoff by a pattern that changes each frame (0 none, 1 wholly), steps
                          // into the relief, m a step may miss the relief by and still count, the power the three shares are raised to
uniform float uOctaFill;   // traced: metres of the ray hidden from a picture before the inside of the crown is taken to be there
uniform float uOctaFar;    // traced: m from the eye, for a copy of the model's own size, where the three pictures are blended instead; 0: nowhere
uniform float uOctaFiner;  // how many levels finer than a pixel the pictures are read: cut out after a blur, leaves grow together

float seOctaSign(float v) { return v < 0.0 ? -1.0 : 1.0; }

// `p` in [-1, 1] on both axes; the middle is straight up.
vec3 seOctaDirection(vec2 p) {
    if (uOctaGrid.y < 0.5) {
        vec2 turned = vec2(0.5 * (p.x + p.y), 0.5 * (p.x - p.y));
        return normalize(vec3(turned.x, 1.0 - abs(turned.x) - abs(turned.y), turned.y));
    }
    float height = 1.0 - abs(p.x) - abs(p.y);
    vec2  flat_  = height < 0.0 ? vec2((1.0 - abs(p.y)) * seOctaSign(p.x), (1.0 - abs(p.x)) * seOctaSign(p.y)) : p;
    return normalize(vec3(flat_.x, height, flat_.y));
}

vec2 seOctaPlaceOf(vec3 d) {
    d /= abs(d.x) + abs(d.y) + abs(d.z);
    if (uOctaGrid.y < 0.5) return vec2(d.x + d.z, d.x - d.z);
    return d.y < 0.0 ? vec2((1.0 - abs(d.z)) * seOctaSign(d.x), (1.0 - abs(d.x)) * seOctaSign(d.z)) : d.xz;
}

void seOctaAxes(vec3 toEye, out vec3 right, out vec3 up) {
    vec3 above = abs(toEye.y) > 0.9999 ? vec3(0.0, 0.0, -seOctaSign(toEye.y)) : vec3(0.0, 1.0, 0.0);
    right      = normalize(cross(above, toEye));
    up         = cross(toEye, right);
}
#endif
