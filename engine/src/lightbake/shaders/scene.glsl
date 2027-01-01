// The scene as rays see it. `scene` is the World's address, defined before this is read.

struct Point {
    vec3 at;      // off the surface, on the side of `face`
    vec3 normal;  // the vertices' ones between the corners, on the side of `face`
    vec3 face;
};

struct Met {
    uint  triangle;
    vec2  weights;  // of the second and third corners
    float distance;
    bool  back;
};

#ifndef LIFT
#define LIFT 8.0
#endif

const float kPi = 3.14159265358979;

float Luminance(vec3 c) {
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

// Only rounding along the geometric normal can push the origin into the surface.
float Clearance(vec3 at, vec3 face) {
    return max(1.0, dot(abs(at), abs(face))) * (LIFT / 16777216.0);
}

// Barycentric reconstruction depends on the edges of this hit, not distant geometry.
float EdgeError(vec3 ab, vec3 ac) {
    const vec3 extent = max(abs(ab), abs(ac));
    return max(max(extent.x, extent.y), extent.z) * (LIFT / 16777216.0);
}

void Frame(vec3 n, out vec3 x, out vec3 y) {  // Duff et al. 2017
    const float s = n.z >= 0.0 ? 1.0 : -1.0, a = -1.0 / (s + n.z), b = n.x * n.y * a;
    x = vec3(1.0 + s * n.x * n.x * a, s * b, -s * n.x);
    y = vec3(b, s + n.y * n.y * a, -n.y);
}

vec3 AroundNormal(vec3 n, vec3 local) {
    vec3 x, y;
    Frame(n, x, y);
    return normalize(local.x * x + local.y * y + local.z * n);
}

vec4 Bilinear(Vec4s texels, uint first, uint width, uint height, vec2 uv, bool clampV) {
    const vec2 p = uv * vec2(width, height) - 0.5, f = floor(p), w = p - f;
    ivec2      a = ivec2(f), b = a + 1;
    const int  iw = int(width), ih = int(height);
    a.x = ((a.x % iw) + iw) % iw;
    b.x = ((b.x % iw) + iw) % iw;
    if (clampV) {
        a.y = clamp(a.y, 0, ih - 1);
        b.y = clamp(b.y, 0, ih - 1);
    } else {
        a.y = ((a.y % ih) + ih) % ih;
        b.y = ((b.y % ih) + ih) % ih;
    }
    const uint low = first + uint(a.y) * width, high = first + uint(b.y) * width;
    return mix(mix(texels.at[low + a.x], texels.at[low + b.x], w.x), mix(texels.at[high + a.x], texels.at[high + b.x], w.x), w.y);
}

vec4 TextureOf(uint triangle, vec2 weights) {
    const Triangle t = scene.world.triangles.at[triangle];
    const Surface  s = scene.world.surfaces.at[t.material];
    if (s.width == 0) return vec4(1.0);
    const vec2 uv = scene.world.uvs.at[t.corner.x] * (1.0 - weights.x - weights.y) + scene.world.uvs.at[t.corner.y] * weights.x +
                    scene.world.uvs.at[t.corner.z] * weights.y;
    return Bilinear(scene.world.texels, s.texel, s.width, s.height, uv, false);
}

bool Hole(uint triangle, vec2 weights) {
    return TextureOf(triangle, weights).a < 0.5;
}

// Whether a ray crosses the triangle as if it were not there: by the bits of the ray, so that one that is
// asked twice about a triangle answers the same, and others each by themselves.
bool Crosses(uint triangle, vec3 from, vec3 direction) {
    const float through = scene.world.surfaces.at[scene.world.triangles.at[triangle].material].through;
    if (through <= 0.0) return false;
    uint        h    = triangle * 0x9e3779b9u + 0x7f4a7c15u;
    const uvec3 bits[2] = {floatBitsToUint(from), floatBitsToUint(direction)};
    for (int i = 0; i < 6; ++i) {
        h = (h ^ bits[i / 3][i % 3]) * 747796405u + 2891336453u;
        h ^= h >> 15;
    }
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    return float((h ^ (h >> 22u)) >> 8) * (1.0 / 16777216.0) < through;
}

uint RayTriangle(int geometry, int primitive) {
    return uint(primitive) + (geometry == 0 ? 0 : scene.world.firstHoled);
}

uint rays = 0;  // traced by this invocation

bool Nearest(vec3 from, vec3 direction, out Met met, bool solidOnly) {
    ++rays;
    rayQueryEXT q;
    rayQueryInitializeEXT(q, accelerationStructureEXT(scene.world.tree), gl_RayFlagsNoneEXT, 0xff, from, 0.0, direction, 1e30);
    while (rayQueryProceedEXT(q)) {
        const uint triangle = RayTriangle(rayQueryGetIntersectionGeometryIndexEXT(q, false), rayQueryGetIntersectionPrimitiveIndexEXT(q, false));
        if (solidOnly ? scene.world.surfaces.at[scene.world.triangles.at[triangle].material].through > 0.0 : Crosses(triangle, from, direction)) continue;
        if (!Hole(triangle, rayQueryGetIntersectionBarycentricsEXT(q, false))) rayQueryConfirmIntersectionEXT(q);
    }
    if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT) return false;
    met.triangle = RayTriangle(rayQueryGetIntersectionGeometryIndexEXT(q, true), rayQueryGetIntersectionPrimitiveIndexEXT(q, true));
    met.weights  = rayQueryGetIntersectionBarycentricsEXT(q, true);
    met.distance = rayQueryGetIntersectionTEXT(q, true);
    return true;
}

bool Nearest(vec3 from, vec3 direction, out Met met) {
    return Nearest(from, direction, met, false);
}

// Whether a ray leaves something through this triangle: it meets its back, and it is no sheet.
bool FromInside(uint triangle, vec3 direction) {
    const Triangle t = scene.world.triangles.at[triangle];
    if (scene.world.surfaces.at[t.material].sheet != 0) return false;
    const vec3 a = scene.world.positions.at[t.corner.x];
    return dot(cross(scene.world.positions.at[t.corner.y] - a, scene.world.positions.at[t.corner.z] - a), direction) > 0.0;
}

// How many shut things a point is in, as a ray from it tells: the faces it leaves through less those it enters
// through, all the way out. As Bvh::Depth, but for what rays may cross: a case of glass is not in the way.
int Depth(vec3 from, vec3 direction) {
    ++rays;
    int         depth = 0;
    rayQueryEXT q;
    rayQueryInitializeEXT(q, accelerationStructureEXT(scene.world.tree), gl_RayFlagsNoOpaqueEXT, 0xff, from, 0.0, direction, 1e30);
    while (rayQueryProceedEXT(q)) {
        const uint     triangle = RayTriangle(rayQueryGetIntersectionGeometryIndexEXT(q, false), rayQueryGetIntersectionPrimitiveIndexEXT(q, false));
        const Surface  surface  = scene.world.surfaces.at[scene.world.triangles.at[triangle].material];
        if (surface.through > 0.0 || surface.sheet != 0 || Hole(triangle, rayQueryGetIntersectionBarycentricsEXT(q, false))) continue;
        depth += FromInside(triangle, direction) ? 1 : -1;
    }
    return depth;
}

// `pastGlow`: what glows does not stop it.
bool Clear(vec3 from, vec3 direction, float farthest, bool pastGlow) {
    ++rays;
    rayQueryEXT q;
    rayQueryInitializeEXT(q, accelerationStructureEXT(scene.world.tree), gl_RayFlagsTerminateOnFirstHitEXT, 0xff, from, 0.0, direction, farthest);
    while (rayQueryProceedEXT(q)) {
        const uint triangle = RayTriangle(rayQueryGetIntersectionGeometryIndexEXT(q, false), rayQueryGetIntersectionPrimitiveIndexEXT(q, false));
        if (pastGlow && scene.world.surfaces.at[scene.world.triangles.at[triangle].material].glow != vec3(0.0)) continue;
        if (!Hole(triangle, rayQueryGetIntersectionBarycentricsEXT(q, false)) && !Crosses(triangle, from, direction)) rayQueryConfirmIntersectionEXT(q);
    }
    return rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT;
}

// The place a ray met, on the side it came from. The point is kept eight clearances away from the
// triangle's edges: lifted off a floor at the foot of a wall, it could come out behind the wall. It
// holds down to corners of 7 degrees.
Point PointOf(vec3 direction, inout Met met) {
    const Triangle t = scene.world.triangles.at[met.triangle];
    const vec3     a = scene.world.positions.at[t.corner.x], ab = scene.world.positions.at[t.corner.y] - a, ac = scene.world.positions.at[t.corner.z] - a;
    const vec3     across = cross(ab, ac);
    const float    area   = length(across);
    Point          p;
    p.face   = across / area;
    met.back = dot(p.face, direction) > 0.0;

    const vec3 middle = a + (ab * met.weights.x + ac * met.weights.y);
    const float lift  = Clearance(middle, p.face) + EdgeError(ab, ac);
    const vec3 inset  = min(vec3(length(ac - ab), length(ac), length(ab)) * (8.0 * lift / area), vec3(0.3));
    vec3       w      = max(vec3(1.0 - met.weights.x - met.weights.y, met.weights), inset);
    w /= w.x + w.y + w.z;
    p.normal = scene.world.normals.at[t.corner.x] * w.x + scene.world.normals.at[t.corner.y] * w.y + scene.world.normals.at[t.corner.z] * w.z;
    p.normal = dot(p.normal, p.normal) > 0.0 ? normalize(p.normal) : p.face;
    if (dot(p.normal, p.face) < 0.0) p.normal = -p.normal;
    if (met.back) {
        p.face   = -p.face;
        p.normal = -p.normal;
    }
    p.at = a + (ab * w.y + ac * w.z);
    p.at += p.face * lift;
    return p;
}

// ---- what gives light ----

struct Beam {
    vec3  direction;
    float reach;
    vec3  light;    // radiance over the density it was picked with
    float density;  // by solid angle
    bool  pastGlow;
    uint  triangle;  // of FromGlower: the one picked, where on it, and whether its back is seen
    vec2  weights;
    bool  back;
};

// A direction inside the cone around `axis` whose half angle has 1 - cos = height.
vec3 InCone(vec3 axis, float height, vec2 u) {
    const float h = height * u.x, r = sqrt(max(0.0, h * (2.0 - h))), turn = 2.0 * kPi * u.y;
    return AroundNormal(axis, vec3(r * cos(turn), r * sin(turn), 1.0 - h));
}

// 1 - cos of the half angle a ball covers, without the loss of 1 - sqrt(1 - s2) for a small one.
float ConeOf(float radius, float distance2) {
    const float s2 = min(radius * radius / distance2, 1.0);
    return s2 / (1.0 + sqrt(1.0 - s2));
}

// What a lamp's own formula leaves of its light at a point `d` metres off. 1 for a plain one.
float BulbShare(Bulb bulb, vec3 at, float d) {
    float share = 1.0;
    if (bulb.outer >= -1.0) share = smoothstep(bulb.outer, bulb.inner, dot(at - bulb.at, bulb.to) / d);
    if (bulb.range > 0.0) {
        const float part = d / bulb.range, window = clamp(1.0 - part * part * part * part, 0.0, 1.0);
        share *= window * window;
    }
    if (d < bulb.least) share *= d * d / (bulb.least * bulb.least);
    return share;
}

bool FromBulb(Bulb bulb, vec3 at, vec2 u, out Beam beam) {
    const vec3  to = bulb.at - at;
    const float d2 = dot(to, to);
    if (d2 <= bulb.radius * bulb.radius) return false;
    const float d = sqrt(d2), height = ConeOf(bulb.radius, d2), h = height * u.x;
    beam.direction = InCone(to / d, height, u);
    beam.reach     = d * (1.0 - h) - sqrt(max(0.0, bulb.radius * bulb.radius - d2 * h * (2.0 - h)));  // the near side
    beam.density = 1.0 / (2.0 * kPi * height);
    beam.light   = bulb.radiance / beam.density * BulbShare(bulb, at, d);
    beam.pastGlow = bulb.pastGlow != 0;
    return true;
}

bool FromSun(vec2 u, out Beam beam) {
    if (scene.world.sunRadiance == vec3(0.0)) return false;
    beam.direction = InCone(scene.world.sunTo, scene.world.sunHeight, u);
    beam.reach     = 1e30;
    beam.density   = 1.0 / (2.0 * kPi * scene.world.sunHeight);
    beam.light     = scene.world.sunRadiance / beam.density;
    beam.pastGlow  = false;
    return true;
}

float GlowerDensity(vec3 glow, float distance2, float cosine) {
    return Luminance(glow) / scene.world.glowerPower * distance2 / max(cosine, 1e-20);
}

bool FromGlower(vec3 at, float choice, vec2 u, out Beam beam) {
    if (scene.world.glowerCount == 0) return false;
    uint low = 0, high = scene.world.glowerCount;  // the last one with below <= choice
    while (high - low > 1) {
        const uint middle = (low + high) / 2;
        if (scene.world.glowers.at[middle].below <= choice)
            low = middle;
        else
            high = middle;
    }
    const uint     triangle = scene.world.glowers.at[low].triangle;
    const Triangle t        = scene.world.triangles.at[triangle];
    const vec3     glow     = scene.world.surfaces.at[t.material].glow;
    const vec3     a = scene.world.positions.at[t.corner.x], ab = scene.world.positions.at[t.corner.y] - a, ac = scene.world.positions.at[t.corner.z] - a;
    const float    root    = sqrt(1.0 - u.x);
    const vec2     weights = vec2(root * (1.0 - u.y), root * u.y);
    if (triangle >= scene.world.firstHoled && Hole(triangle, weights)) return false;
    const vec3 face = normalize(cross(ab, ac));
    vec3       to   = a + (ab * weights.x + ac * weights.y);
    beam.triangle = triangle;
    beam.weights  = weights;
    beam.back     = dot(face, at - to) < 0.0;
    to += face * ((beam.back ? -1.0 : 1.0) * (Clearance(to, face) + EdgeError(ab, ac)));
    to -= at;
    const float d2 = dot(to, to);
    if (d2 == 0.0) return false;
    beam.reach        = sqrt(d2);
    beam.direction    = to / beam.reach;
    const float along = abs(dot(face, beam.direction));
    if (along < 1e-6) return false;
    beam.density = GlowerDensity(glow, d2, along);
    beam.light   = glow / beam.density;
    beam.pastGlow = false;
    return true;
}

vec2 SkyUv(vec3 d) {
    const float level = length(d.xz);
    return vec2(0.5 - (level > 0.0 ? atan(-d.z, d.x) : 0.0) / (2.0 * kPi), atan(d.y, level) / kPi + 0.5);
}

vec3 SkyAt(vec2 uv) {
    return Bilinear(scene.world.sky, 0, scene.world.skyWidth, scene.world.skyHeight, uv, true).rgb;
}

float SkyDensity(vec2 uv, float cosine) {
    const uvec2 p = min(uvec2(uv * vec2(scene.world.skyWidth, scene.world.skyHeight)), uvec2(scene.world.skyWidth, scene.world.skyHeight) - 1);
    return scene.world.skyDensity.at[p.y * scene.world.skyWidth + p.x] / (2.0 * kPi * kPi * max(cosine, 1e-20));
}

// The last cell of a rising row whose start is not above `u`, and how far along it `u` falls.
float Cell(Floats rows, uint first, uint count, float u) {
    uint low = 0, high = count;
    while (high - low > 1) {
        const uint middle = (low + high) / 2;
        if (rows.at[first + middle] <= u)
            low = middle;
        else
            high = middle;
    }
    const float from = rows.at[first + low], to = rows.at[first + low + 1];
    return float(low) + (to > from ? min((u - from) / (to - from), 0.99999994) : 0.5);
}

bool FromSky(vec2 u, out Beam beam) {
    if (scene.world.skyWidth == 0) return false;
    const float y  = Cell(scene.world.skyRows, 0, scene.world.skyHeight, u.y);
    const uint  row = min(uint(y), scene.world.skyHeight - 1);
    const float x   = Cell(scene.world.skyColumns, row * (scene.world.skyWidth + 1), scene.world.skyWidth, u.x);
    const vec2  uv = vec2(x / float(scene.world.skyWidth), y / float(scene.world.skyHeight));
    const float around = (0.5 - uv.x) * 2.0 * kPi, up = (uv.y - 0.5) * kPi;
    beam.direction = vec3(cos(up) * cos(around), sin(up), -cos(up) * sin(around));
    beam.reach     = 1e30;
    beam.density   = SkyDensity(uv, cos(up));
    if (!(beam.density > 0.0)) return false;
    beam.light    = SkyAt(uv) / beam.density;
    beam.pastGlow = false;
    return true;
}
