#version 430 core
// =============================================================================
// The noise clouds are cut from, one slice of a 3D texture a draw (CloudPass).
// Every channel repeats without a seam.
//   uKind 0, the shape (128 cubed):  r  Perlin billowed by Worley ("Perlin-Worley"),
//                                    g, b, a  Worley at 2, 4 and 8 times the cells
//   uKind 1, the detail (64 cubed):  r, g, b  Worley at three scales (eats the edges)
// =============================================================================
in vec2 vTexCoord;
out vec4 FragColor;

uniform float uSlice;  // 0..1 through the volume
uniform int   uKind;

vec3 hash33(vec3 p) {
    uvec3 q = uvec3(ivec3(p)) * uvec3(1597334673U, 3812015801U, 2798796415U);
    q       = (q.x ^ q.y ^ q.z) * uvec3(1597334673U, 3812015801U, 2798796415U);
    return vec3(q) * (1.0 / float(0xffffffffU));
}

// Worley: 1 at a cell's point, falling to 0 between them. `cells` cells to the repeat.
float worley(vec3 uvw, float cells) {
    vec3  p = uvw * cells, i = floor(p), f = fract(p);
    float least = 1e9;
    for (int x = -1; x <= 1; ++x)
        for (int y = -1; y <= 1; ++y)
            for (int z = -1; z <= 1; ++z) {
                vec3 o = vec3(x, y, z);
                vec3 h = hash33(mod(i + o, vec3(cells))) * 0.7 + 0.15;
                vec3 d = o + h - f;
                least  = min(least, dot(d, d));
            }
    return 1.0 - clamp(sqrt(least), 0.0, 1.0);
}
float worleyFbm(vec3 uvw, float cells) { return worley(uvw, cells) * 0.625 + worley(uvw, cells * 2.0) * 0.25 + worley(uvw, cells * 4.0) * 0.125; }

// Gradient noise that repeats every `cells`.
float gradient(vec3 uvw, float cells) {
    vec3 p = uvw * cells, i = floor(p), f = fract(p);
    vec3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float n = 0.0;
    float c[8];
    for (int k = 0; k < 8; ++k) {
        vec3 o = vec3(k & 1, (k >> 1) & 1, (k >> 2) & 1);
        vec3 g = hash33(mod(i + o, vec3(cells)) + 17.0) * 2.0 - 1.0;
        c[k]   = dot(normalize(g + 1e-4), f - o);
    }
    n = mix(mix(mix(c[0], c[1], u.x), mix(c[2], c[3], u.x), u.y), mix(mix(c[4], c[5], u.x), mix(c[6], c[7], u.x), u.y), u.z);
    return n;
}
float perlinFbm(vec3 uvw, float cells) {
    float sum = 0.0, amp = 0.5, total = 0.0;
    for (int o = 0; o < 5; ++o) {
        sum   += amp * gradient(uvw, cells);
        total += amp;
        cells *= 2.0;
        amp   *= 0.5;
    }
    return sum / total * 0.9 + 0.5;  // about 0..1
}
float remap(float x, float a, float b, float c, float d) { return c + (x - a) / (b - a) * (d - c); }

void main() {
    vec3 uvw = vec3(vTexCoord, uSlice);
    if (uKind == 0) {
        float perlin = clamp(perlinFbm(uvw, 4.0), 0.0, 1.0);
        float w      = worleyFbm(uvw, 4.0);
        // Billows: the gradient noise's rounded lumps, sharpened by the cells.
        float pw = clamp(remap(perlin, w - 1.0, 1.0, 0.0, 1.0), 0.0, 1.0);
        FragColor = vec4(pw, worleyFbm(uvw, 8.0), worleyFbm(uvw, 16.0), worleyFbm(uvw, 32.0));
    } else {
        FragColor = vec4(worleyFbm(uvw, 2.0), worleyFbm(uvw, 4.0), worleyFbm(uvw, 8.0), 1.0);
    }
}
