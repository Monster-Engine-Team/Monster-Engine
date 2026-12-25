// Light from all round known by its first three bands, one channel: its mean (w) and the mean of light times where it comes
// from (xyz); and the mean of light times the second band of where from: xx, yy (a third off each), xy, xz, and yz.
// Read as one far light, kDistinct of what comes from one side (Sloan 2008, "Extracting conventional lights from SH"), and
// the bands of the rest: the share with the least error against exact light in a hall, a dark room and a glass one (bands.py).
#ifndef AIR_LIGHT_SPLIT_GLSL
#define AIR_LIGHT_SPLIT_GLSL

const float kDistinct = 0.5;

struct AirBands {
    vec4  light;
    vec4  second;
    float yz;
};

// The second band along v (the first five moments' quadratic form, zz being less xx less yy).
float airAlongTwice(vec4 q, float yz, vec3 v) {
    return q.x * (v.x * v.x - v.z * v.z) + q.y * (v.y * v.y - v.z * v.z) + 2.0 * (q.z * v.x * v.y + q.w * v.x * v.z + yz * v.y * v.z);
}

// The far light taken out of the bands: its strength, and where it comes from.
float airTakeFar(inout AirBands b, out vec3 from) {
    float size = length(b.light.xyz), strong = kDistinct * min(size, b.light.w);
    from       = b.light.xyz / max(size, 1e-20);
    b.light   -= vec4(from, 1.0) * strong;
    b.second  -= strong * vec4(from.x * from.x - 1.0 / 3.0, from.y * from.y - 1.0 / 3.0, from.x * from.y, from.x * from.z);
    b.yz      -= strong * from.y * from.z;
    return strong;
}

// Irradiance over pi on something facing n: the clamped cosine's bands are 1, 2 and 15/8 of the mean's.
float airFacing(AirBands b, vec3 n) {
    vec3  from;
    float strong = airTakeFar(b, from);
    float rest   = b.light.w + 2.0 * dot(b.light.xyz, n) + 1.875 * airAlongTwice(b.second, b.yz, n);
    return max(rest + 4.0 * strong * max(dot(from, n), 0.0), 0.0);
}

// What air that scatters forwards by g (Henyey and Greenstein) sends to the eye that looks along `way`; its phase function
// times 4 pi, whose bands are 1, 3 g and 5 g^2.
float airSent(AirBands b, vec3 way, float g) {
    vec3  from;
    float strong = airTakeFar(b, from), d = 1.0 + g * g - 2.0 * g * dot(from, way);
    float rest   = b.light.w + 3.0 * g * dot(b.light.xyz, way) + 7.5 * g * g * airAlongTwice(b.second, b.yz, way);
    return max(rest + strong * (1.0 - g * g) / (d * sqrt(d)), 0.0);
}

#endif
