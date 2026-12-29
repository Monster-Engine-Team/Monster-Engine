// The light of a lamp or of the sun with nothing in the way, over pi and for a radiance of 1. Times
// what the shadow map says is seen of it, this is what arrives. Read by the shaders and, as C++, by
// Shadow.cpp: numbers end in f, no swizzles.

// A ball of light seen from a surface: `sine2` is the square of the sine of half the angle it fills,
// `cosine` that between the normal and its middle. Exact, also where the surface cuts it.
float BallLight(float cosine, float sine2) {
    sine2 = min(sine2, 0.9999f);
    if (cosine * abs(cosine) >= sine2) return sine2 * cosine;
    if (cosine * abs(cosine) <= -sine2) return 0.0f;
    float sine = sqrt(max(1.0f - cosine * cosine, 1e-12f));
    float x    = sqrt(1.0f / sine2 - 1.0f);
    float y    = clamp(-x * cosine / sine, -1.0f, 1.0f);
    float rest = sine * sqrt(1.0f - y * y);
    return max((cosine * acos(y) - x * rest) * sine2 + atan(rest / x), 0.0f) * 0.31830989f;
}

float LampLight(vec3 at, vec3 n, vec3 lamp, float radius) {
    vec3  to     = lamp - at;
    float apart2 = dot(to, to);
    return BallLight(dot(n, to) / sqrt(apart2), radius * radius / apart2);
}

// The sun is given by its irradiance on a surface that faces it: times that, not a radiance.
float SunLight(vec3 n, vec3 to, float radius) {
    float s = sin(radius);
    return BallLight(dot(n, to), s * s) / (s * s) * 0.31830989f;
}
