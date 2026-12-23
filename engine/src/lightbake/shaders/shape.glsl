// How the light changes with the normal, out of what a texel holds. The formulas are written here and
// nowhere else: the shaders include this file, and so does Reader.cpp, as C++ over glm. So: numbers
// end in f, no swizzles, no `out`.
//
// `lean` is the mean direction of what arrives, each direction counted by its radiance, in the
// world's axes. Its length goes from 0 (the same from everywhere) to 1 (all from one direction).
// A shape has no unit: only its value along one normal over its value along another is used.

const int kReadLinear = 0;
const int kReadCurved = 1;

// Harmonics of the first order as they are. Under 0 when the lean is over a half: cut there.
float ShapeLinear(vec3 lean, vec3 n) {
    return max(1.0f + 2.0f * dot(lean, n), 0.0f);
}

// Geomerics' curve (Hazel; Frostbite, GDC 2018): the same mean and the same lean, never under 0.
float ShapeCurved(vec3 lean, vec3 n) {
    float length2 = dot(lean, lean);
    if (length2 < 1e-8f) return 1.0f;
    float size = sqrt(length2);
    float k    = min(size, 1.0f);
    float q    = max(0.5f + 0.5f * dot(lean, n) / size, 0.0f);
    float p    = 1.0f + 2.0f * k;
    float a    = (1.0f - k) / (1.0f + k);
    return a + (1.0f - a) * (p + 1.0f) * pow(q, p);
}

float Shape(vec3 lean, vec3 n, int reading) {
    return reading == kReadCurved ? ShapeCurved(lean, n) : ShapeLinear(lean, n);
}

// What multiplies the stored light to get the light along `n`. The light was traced along `own`, the
// surface's own normal: there this is 1, whatever the lean. The small number keeps a shape that is
// nearly 0 along `own` from blowing up what is beside it.
const float kLeastShape = 0.02f;

float Turned(vec3 lean, vec3 own, vec3 n, int reading) {
    return (Shape(lean, n, reading) + kLeastShape) / (Shape(lean, own, reading) + kLeastShape);
}

// Ambient and highlight: `share` of the light comes from the direction `to`, the rest does not change
// with the normal.
float TurnedAhd(vec3 to, float share, vec3 own, vec3 n) {
    float size = max(length(to), 1e-4f);
    float at   = max(dot(to, n) / size, 0.0f);
    float from = max(dot(to, own) / size, 0.0f);
    return 1.0f - share + share * (at + kLeastShape) / (from + kLeastShape);
}
