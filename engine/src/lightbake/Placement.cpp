#include "engine/lightbake/Placement.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <stdexcept>

#include "engine/lightbake/Parallel.h"

namespace se::bake {

using glm::dvec2;
using glm::dvec3;
using glm::ivec2;

namespace {

struct Corners {
    dvec3 p[3], n[3];
    dvec3 face;
};
Corners CornersOf(const Scene& scene, uint32_t mesh, uint32_t triangle) {
    const Mesh& m = scene.meshes[mesh];
    Corners     c;
    for (int k = 0; k < 3; ++k) {
        const uint32_t v = m.index[triangle * 3 + k];
        c.p[k]           = m.position[v];
        c.n[k]           = m.normal[v];
    }
    const dvec3 n = glm::cross(c.p[1] - c.p[0], c.p[2] - c.p[0]);
    c.face        = glm::length(n) > 0.0 ? glm::normalize(n) : c.n[0];
    return c;
}

// A large translation parallel to a surface does not require a larger normal offset.
double SurfaceLift(const vec3& at, const dvec3& face) {
    return 2e-5 + 2.4e-7 * glm::dot(glm::abs(dvec3(at)), glm::abs(face));
}

Place RawPlaceOn(const Corners& c, const SurfacePoint& point) {
    const double u = point.u, v = point.v, w = 1.0 - u - v;
    return {vec3(w * c.p[0] + u * c.p[1] + v * c.p[2]), vec3(glm::normalize(w * c.n[0] + u * c.n[1] + v * c.n[2])), vec3(c.face)};
}

void Frame(const dvec3& n, dvec3& x, dvec3& y) {
    x = glm::normalize(glm::cross(std::abs(n.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0), n));
    y = glm::cross(n, x);
}

// NoBack: four rays, low and all round, meet nothing from behind, and one more leaves nothing it was in.
// Buried, inside something: more than half of what more rays meet is met from behind, and that is a quarter
// of the view or more. With a way out, check the depth along the face normal too: a single upright sheet
// beside the point can account for every hit from behind, without covering it. Or
// nine rays in ten leave more things than they enter: in a floor that lies on a block, or in a panel with
// something let into it, what the first of them meet are fronts.
enum class Around { NoBack, Open, Buried };
Around LookAround(const Bvh& bvh, const dvec3& from, const dvec3& face) {
    dvec3 x, y;
    Frame(face, x, y);
    int        back = 0, front = 0;
    const auto way = [&](double around, double up) {
        const double flat = std::sqrt(1.0 - up * up);
        return glm::normalize(flat * (std::cos(around) * x + std::sin(around) * y) + up * face);
    };
    const auto look = [&](double around, double up) {
        Hit hit;
        if (bvh.Closest(from, way(around, up), 0.0, 1e30, hit)) ++(hit.back ? back : front);
    };
    constexpr double kTurn = 2.0 * std::numbers::pi;
    for (int i = 0; i < 4; ++i) look((i + 0.37) * kTurn / 4.0, 0.05);
    constexpr int kMore = 16;
    const auto    leaves = [&](int i) { return bvh.Depth(from, way(i * kTurn * 0.61803398875, (i + 0.5) / kMore)) > 0; };
    const bool    in = leaves(kMore - 1);
    if (!back && !in) return Around::NoBack;
    std::optional<bool> deep;  // asked as soon as the rays left cannot change what the count says
    for (int i = 0; i < kMore; ++i) {
        look(i * kTurn * 0.61803398875, (i + 0.5) / kMore);
        if (deep || back * 2 <= kMore + 4) continue;
        deep = bvh.Depth(from, face) > 0;
        if (*deep) return Around::Buried;
    }
    if (back > front && back * 4 >= kMore + 4 && (back + front == kMore + 4 || (deep ? *deep : bvh.Depth(from, face) > 0))) return Around::Buried;
    int missed = in ? 0 : 1;
    for (int i = 0; i < kMore - 1 && missed * 10 <= kMore; ++i) missed += !leaves(i);
    return missed * 10 <= kMore ? Around::Buried : Around::Open;
}

float OpenAt(const Bvh& bvh, const dvec3& from, const dvec3& face) {
    dvec3 x, y;
    Frame(face, x, y);
    double        sum   = 0.0;
    constexpr int kRays = 32;
    for (int i = 0; i < kRays; ++i) {
        const double up = std::sqrt((i + 0.5) / kRays), flat = std::sqrt(1.0 - up * up), around = i * 2.0 * std::numbers::pi * 0.61803398875;
        Hit          hit;
        const bool   met = bvh.Closest(from, glm::normalize(flat * (std::cos(around) * x + std::sin(around) * y) + up * face), 0.0, 1.0, hit);
        sum += !met ? 1.0 : hit.back ? 0.0 : double(hit.distance);
    }
    return static_cast<float>(sum / kRays);
}

// Moves a point along its surface until it is `clear` off what stands on it. A ray that starts
// exactly on a wall does not meet it, and far from the origin many points round to exactly there.
dvec3 Clear(const Scene& scene, const Bvh& bvh, dvec3 from, const dvec3& face, double clear) {
    // Most points have nothing about them that these rays could meet.
    const double height = glm::dot(from, face), slack = 0.25 * (OffsetsAt(vec3(from)).lift);
    const auto   there  = [&](const vec3* c) {
        const double a = glm::dot(dvec3(c[0]), face) - height, b = glm::dot(dvec3(c[1]), face) - height, d = glm::dot(dvec3(c[2]), face) - height;
        if (std::max({a, b, d}) < -slack || std::min({a, b, d}) > slack) return false;
        // A slanting triangle's box is far larger than it is: its plane has to cross the box round the point.
        const dvec3 n = glm::cross(dvec3(c[1]) - dvec3(c[0]), dvec3(c[2]) - dvec3(c[0])), size = glm::abs(n);
        return std::abs(glm::dot(n, from - dvec3(c[0]))) <= 1.5 * clear * (size.x + size.y + size.z);
    };
    if (!bvh.Any(from - 1.5 * clear, from + 1.5 * clear, there)) return from;
    dvec3 x, y;
    Frame(face, x, y);
    for (int pass = 0; pass < 3; ++pass) {
        bool moved = false;
        for (int i = 0; i < 8; ++i) {
            const double around = (i + 0.21) * std::numbers::pi / 4.0;
            const dvec3  d      = std::cos(around) * x + std::sin(around) * y;
            Hit          hit;
            if (!bvh.Closest(from - 1.2 * clear * d, d, 0.0, 2.4 * clear, hit)) continue;
            const Corners c     = CornersOf(scene, hit.mesh, hit.triangle);
            const dvec3   side  = c.face - glm::dot(c.face, face) * face;
            const double  slope2 = glm::dot(side, side), off = glm::dot(from - c.p[0], c.face);
            // A sheet can be lit on either side. Moving every point to its front takes samples
            // across the wall, even when the charts were correctly split at the contact.
            if (slope2 < 0.01 || std::abs(off) >= clear * 0.99) continue;
            from += side * ((std::copysign(clear, off) - off) / slope2);
            moved = true;
        }
        if (!moved) break;
    }
    return from;
}

struct Entry {
    uint32_t texel, mesh, triangle;
};

struct Shape {
    dvec2    p[3];
    double   twice = 0.0;  // its area, signed
    uint32_t mesh = 0, triangle = 0;

    bool Weights(const dvec2& at, double& u, double& v) const {
        const dvec2 d = at - p[0], a = p[1] - p[0], b = p[2] - p[0];
        u = (d.x * b.y - d.y * b.x) / twice, v = (a.x * d.y - a.y * d.x) / twice;
        return u >= -1e-9 && v >= -1e-9 && u + v <= 1.0 + 1e-9;
    }
};

// The part of the triangle in the square from `low` to `low` + 1, as a fan around its first corner.
int ClipToTexel(const Shape& s, const dvec2& low, dvec2* out) {
    dvec2 poly[2][12] = {{s.p[0], s.p[1], s.p[2]}};
    int   count = 3, now = 0;
    for (int side = 0; side < 4; ++side) {
        const int    axis = side & 1;
        const double edge = low[axis] + (side >> 1), sign = side >> 1 ? -1.0 : 1.0;
        int          kept = 0;
        for (int i = 0; i < count; ++i) {
            const dvec2  a = poly[now][i], b = poly[now][(i + 1) % count];
            const double da = sign * (a[axis] - edge), db = sign * (b[axis] - edge);
            if (da >= 0.0) poly[1 - now][kept++] = a;
            if ((da >= 0.0) != (db >= 0.0)) poly[1 - now][kept++] = a + (b - a) * (da / (da - db));
        }
        now   = 1 - now;
        count = kept;
        if (count < 3) return 0;
    }
    std::copy(poly[now], poly[now] + count, out);
    return count;
}

double Fraction(double x) {
    return x - std::floor(x);
}

// Up to `wanted` points over the part of the texel that is on `shapes`.
std::vector<SurfacePoint> Spread(const std::vector<Shape>& shapes, int x, int y, int wanted) {
    std::vector<SurfacePoint> points;
    uint32_t                  h = static_cast<uint32_t>(x) * 73856093u ^ static_cast<uint32_t>(y) * 19349663u;
    h                           = (h ^ (h >> 15)) * 2246822519u, h ^= h >> 13;
    const double a = (h & 0xffffu) / 65536.0, b = (h >> 16) / 65536.0;
    const auto   add = [&](const Shape& s, double u, double v) {
        u = std::clamp(u, 0.0, 1.0), v = std::clamp(v, 0.0, 1.0 - u);
        points.push_back({s.mesh, s.triangle, static_cast<float>(u), static_cast<float>(v)});
    };
    // A sequence over the whole square, what misses left out: the same points a full texel has.
    for (int i = 0; i < wanted * 8 && static_cast<int>(points.size()) < wanted; ++i) {
        const dvec2 at(x + Fraction(a + (i + 1) * 0.7548776662466927), y + Fraction(b + (i + 1) * 0.5698402909980532));
        for (const Shape& s : shapes)
            if (double u, v; s.Weights(at, u, v)) {
                add(s, u, v);
                break;
            }
    }
    if (static_cast<int>(points.size()) * 2 >= wanted) return points;
    // Thin pieces: over their area, whatever its shape.
    points.clear();
    struct Part {
        const Shape* shape;
        dvec2        p[3];
        double       until;
    };
    std::vector<Part> parts;
    double            area = 0.0;
    for (const Shape& s : shapes) {
        dvec2     poly[12];
        const int count = ClipToTexel(s, dvec2(x, y), poly);
        for (int i = 2; i < count; ++i) {
            const dvec2 e1 = poly[i - 1] - poly[0], e2 = poly[i] - poly[0];
            area += std::abs(e1.x * e2.y - e1.y * e2.x);
            parts.push_back({&s, {poly[0], poly[i - 1], poly[i]}, area});
        }
    }
    if (!(area > 0.0)) return points;
    for (int i = 0; i < wanted; ++i) {
        const double which = (i + 0.5) / wanted * area;
        const Part&  part  = *std::find_if(parts.begin(), parts.end() - 1, [&](const Part& p) { return which < p.until; });
        double       s = Fraction(a + (i + 1) * 0.7548776662466927), t = Fraction(b + (i + 1) * 0.5698402909980532), u, v;
        if (s + t > 1.0) s = 1.0 - s, t = 1.0 - t;
        part.shape->Weights(part.p[0] + s * (part.p[1] - part.p[0]) + t * (part.p[2] - part.p[0]), u, v);
        add(*part.shape, u, v);
    }
    return points;
}

// Whether something stands on a flat surface between `low` and `high`, or hangs low over it: as high as
// Raised looks and as far to the side as Clear does.
bool Stands(const Bvh& bvh, const Corners& own, const dvec3& low, const dvec3& high, float texelsPerMetre) {
    const Offsets off    = OffsetsAt(vec3(glm::max(glm::abs(low), glm::abs(high))));
    const double  over   = 2.0 * 0.1 / texelsPerMetre + off.lift, side = 1.5 * off.clear;
    const auto    height = [&](const dvec3& p) { return glm::dot(p - own.p[0], own.face); };
    const auto    near   = [&](const vec3* c) {
        const double a = height(c[0]), b = height(c[1]), d = height(c[2]);
        return std::max({a, b, d}) > 0.5 * off.lift && std::min({a, b, d}) <= over + side;
    };
    return bvh.Any(glm::min(low, low + over * own.face) - side, glm::max(high, high + over * own.face) + side, near);
}

Shape ShapeOf(const Unwrap& unwrap, uint32_t mesh, uint32_t triangle) {
    Shape s{.mesh = mesh, .triangle = triangle};
    for (int k = 0; k < 3; ++k) s.p[k] = dvec2(unwrap.meshes[mesh].uv[unwrap.meshes[mesh].index[triangle * 3 + k]]) * dvec2(unwrap.width, unwrap.height);
    const dvec2 a = s.p[1] - s.p[0], b = s.p[2] - s.p[0];
    s.twice = a.x * b.y - a.y * b.x;
    return s;
}

// Finds the texels that each triangle is in.
struct Raster {
    const Scene&                         scene;
    const Unwrap&                        unwrap;
    const Bvh&                           bvh;
    const std::vector<std::vector<int>>& charts;
    float                                reach;
    bool                                 nearOnly;

    static constexpr int kTile = 16;  // texels across

    // Whether nothing stands on the triangle's plane from texel `low` to before `high`, nor on what those read.
    bool Bare(const Shape& s, const ivec2& low, const ivec2& high) const {
        const Corners own = CornersOf(scene, s.mesh, s.triangle);
        if (s.twice == 0.0 || (scene.meshes[s.mesh].smooth && std::ranges::any_of(own.n, [&](const dvec3& n) { return glm::dot(n, own.face) < 1.0 - 1e-9; }))) return false;
        dvec3 from(1e300), to(-1e300);
        for (int k = 0; k < 4; ++k) {
            double u, v;
            s.Weights(dvec2(k & 1 ? high.x + reach : low.x - reach, k & 2 ? high.y + reach : low.y - reach), u, v);
            const dvec3 at = (1.0 - u - v) * own.p[0] + u * own.p[1] + v * own.p[2];
            from = glm::min(from, at), to = glm::max(to, at);
        }
        return !Stands(bvh, own, from, to, unwrap.Density(s.mesh));
    }

    void Tile(const Shape& s, const ivec2& low, const ivec2& high, std::vector<Entry>& entries, std::vector<int>& owner) const {
        if (nearOnly && Bare(s, low, high)) return;
        const vec2 p[3] = {vec2(s.p[0]), vec2(s.p[1]), vec2(s.p[2])};
        for (int y = low.y; y < high.y; ++y)
            for (int x = low.x; x < high.x; ++x) {
                const vec2     middle(x + 0.5f, y + 0.5f);
                const uint32_t at = static_cast<uint32_t>(y * unwrap.width + x);
                if (!Meets(middle, reach, p[0], p[1], p[2])) continue;
                owner[at] = charts[s.mesh][s.triangle];
                if (s.twice == 0.0 || !Meets(middle, 0.5f, p[0], p[1], p[2])) continue;
                if (!nearOnly || !Bare(s, {x, y}, {x + 1, y + 1})) entries.push_back({at, s.mesh, s.triangle});
            }
    }

    // By texel, and those of a texel in the order of the triangles. `owner`: the chart that reads each texel.
    std::vector<Entry> Entries(std::vector<int>& owner) const {
        const ivec2                     size(unwrap.width, unwrap.height);
        std::vector<std::vector<Shape>> shapes(static_cast<size_t>((size.y + kTile - 1) / kTile));  // by rows of tiles
        const auto                      box = [&](const Shape& s) {
            const vec2 a = vec2(s.p[0]), b = vec2(s.p[1]), c = vec2(s.p[2]);
            return std::pair(glm::max(ivec2(glm::min(a, glm::min(b, c)) - reach), 0), glm::min(ivec2(glm::max(a, glm::max(b, c)) + reach) + 1, size));
        };
        for (uint32_t m = 0; m < unwrap.meshes.size(); ++m)
            for (uint32_t t = 0; t < charts[m].size() && !unwrap.meshes[m].byVertex; ++t) {
                const Shape s = ShapeOf(unwrap, m, t);
                const auto [low, high] = box(s);
                for (int row = low.y / kTile; row * kTile < high.y; ++row) shapes[row].push_back(s);
            }
        std::vector<std::vector<Entry>> found(shapes.size());
        Parallel(shapes.size(), [&](size_t row) {
            const int top = static_cast<int>(row) * kTile;
            for (const Shape& s : shapes[row]) {
                const auto [low, high] = box(s);
                for (int x = low.x / kTile * kTile; x < high.x; x += kTile) Tile(s, glm::max(low, ivec2(x, top)), glm::min(high, ivec2(x, top) + kTile), found[row], owner);
            }
            std::stable_sort(found[row].begin(), found[row].end(), [](const Entry& a, const Entry& b) { return a.texel < b.texel; });
        }, 1);
        std::vector<Entry> all;
        for (const auto& some : found) all.insert(all.end(), some.begin(), some.end());
        return all;
    }
};

// The points of a texel where nothing but its own flat surface is near: none has to move, they all see
// each other, and what one of them is inside of they all are, so three are asked: no points when inside.
// Nothing: ask about each by itself.
std::optional<std::vector<Place>> PlaceAlike(const Scene& scene, const Bvh& bvh, const std::vector<Shape>& shapes, const std::vector<SurfacePoint>& points, float texelsPerMetre) {
    // Smooth meshes need the per-point curvature and clearance checks in PlaceAt.
    if (points.empty() || scene.meshes[points.front().mesh].smooth) return {};
    std::vector<Place> places;
    const Corners      own = CornersOf(scene, points[0].mesh, points[0].triangle);
    const auto         cornersOf = [&](const SurfacePoint& p) { return p.mesh == points[0].mesh && p.triangle == points[0].triangle ? own : CornersOf(scene, p.mesh, p.triangle); };
    dvec3              low(1e300), high(-1e300);
    places.reserve(points.size());
    for (const SurfacePoint& p : points) {
        places.push_back(RawPlaceOn(cornersOf(p), p));
        low = glm::min(low, dvec3(places.back().at)), high = glm::max(high, dvec3(places.back().at));
    }
    const Offsets off    = OffsetsAt(vec3(glm::max(glm::abs(low), glm::abs(high))));
    const auto    height = [&](const dvec3& p) { return glm::dot(p - own.p[0], own.face); };
    for (const Shape& s : shapes) {
        const Corners c = CornersOf(scene, s.mesh, s.triangle);
        if (scene.meshes[s.mesh].smooth || glm::dot(c.face, own.face) < 1.0 - 1e-9 || std::ranges::any_of(c.p, [&](const dvec3& p) { return std::abs(height(p)) > 0.5 * off.lift; })) return {};
    }
    if (Stands(bvh, own, low, high, texelsPerMetre)) return {};
    for (size_t i = 0; i < points.size(); ++i) {
        const Corners c    = cornersOf(points[i]);
        const double  u = points[i].u, v = points[i].v;
        places[i].at = vec3((1.0 - u - v) * c.p[0] + u * c.p[1] + v * c.p[2] + SurfaceLift(places[i].at, c.face) * c.face);
    }
    const Around first = LookAround(bvh, dvec3(places[0].at), own.face);
    if (first == Around::NoBack) return places;
    for (const size_t i : {places.size() / 2, places.size() - 1})
        if ((LookAround(bvh, dvec3(places[i].at), own.face) == Around::Buried) != (first == Around::Buried)) return {};
    if (first == Around::Buried) places.clear();
    return places;
}

}  // namespace

Offsets OffsetsAt(const glm::vec3& at) {
    const double step = 1.2e-7 * std::max({std::abs(at.x), std::abs(at.y), std::abs(at.z)});  // between two floats there
    return {2e-5 + 2.0 * step, 5e-5 + 4.0 * step};
}

Place RawPlace(const Scene& scene, const SurfacePoint& point) {
    return RawPlaceOn(CornersOf(scene, point.mesh, point.triangle), point);
}

bool PlaceAt(const Scene& scene, const Bvh& bvh, const SurfacePoint& point, const PlacementAsk& ask, Place& place) {
    const Corners c = CornersOf(scene, point.mesh, point.triangle);
    const double  w[3] = {1.0 - point.u - point.v, point.u, point.v};
    place              = RawPlaceOn(c, point);
    const Offsets off  = OffsetsAt(place.at);
    dvec3         on   = w[0] * c.p[0] + w[1] * c.p[1] + w[2] * c.p[2];
    dvec3         from = on + SurfaceLift(place.at, c.face) * c.face;
    if (ask.clear) from = Clear(scene, bvh, from, c.face, off.clear);
    if (ask.dropBuried && LookAround(bvh, from, c.face) == Around::Buried) return false;
    if (ask.rounded && scene.meshes[point.mesh].smooth) {
        // Where the round shape would be: half way to the planes across the corners, which for an arc is exact.
        dvec3 up(0.0);
        bool  bulges = true;
        for (int k = 0; k < 3; ++k) {
            const double under = glm::dot(c.p[k] - on, c.n[k]);
            if (under < -off.lift) bulges = false;
            up += 0.5 * w[k] * std::max(0.0, under) * c.n[k];
        }
        const double height = glm::length(up);
        if (bulges && (height == 0.0 || !bvh.Blocked(from, up / height, 0.0, height + off.clear))) {
            from += up;
            place.face = place.normal;  // from out there nothing of its own is in the way of the round shape's view
        }
    }
    place.at = vec3(from);
    return true;
}

dvec3 Raised(const Bvh& bvh, const Place& place, float texelsPerMetre) {
    double height = 0.1 / texelsPerMetre;
    Hit    hit;
    if (bvh.Closest(dvec3(place.at), dvec3(place.face), 0.0, 2.0 * height, hit)) height = 0.5 * hit.distance;
    return dvec3(place.at) + height * dvec3(place.face);
}

bool Apart(const Bvh& bvh, const dvec3& a, const dvec3& b) {
    const double far = glm::length(b - a);
    return far > 0.0 && bvh.Blocked(a, (b - a) / far, 0.0, far);
}

Placement PlaceTexels(const Scene& scene, const Unwrap& unwrap, const Bvh& bvh, Filter filter, const PlacementAsk& ask) {
    Placement          out;
    const auto charts = ChartsOf(unwrap);
    out.owner.assign(static_cast<size_t>(unwrap.width) * unwrap.height, -1);
    const std::vector<Entry> entries = Raster{scene, unwrap, bvh, charts, Reach(filter), ask.nearOnly}.Entries(out.owner);
    std::vector<size_t> first;
    for (size_t i = 0; i < entries.size(); ++i)
        if (!i || entries[i].texel != entries[i - 1].texel) first.push_back(i);
    first.push_back(entries.size());
    out.touched = first.size() - 1;

    // The occupied area is known only after rasterization. Bound both arrays before reserving
    // them, retaining the same low-discrepancy sequence and the full ray budget per texel.
    int samples = ask.points;
    if (ask.maxPoints && out.touched) {
        const size_t perTexel = ask.maxPoints / out.touched;
        if (perTexel < 4) throw std::runtime_error("Placement budget too small for four subtexel samples per occupied texel");
        if (perTexel < static_cast<size_t>(samples)) samples = static_cast<int>(perTexel);
    }

    struct Piece {
        std::vector<Place> places;
        std::vector<vec2>  uv;
        dvec3              seed;  // its first point, raised
        Place              anchor;
        dvec3              raised;
        float              open = 0.0f;
    };
    constexpr size_t                kPieces = 4, kTogether = 1u << 15;
    std::vector<std::vector<Piece>> together(std::min(out.touched, kTogether));
    const auto                      place = [&](size_t i, std::vector<Piece>& pieces) {
        std::vector<Shape> shapes;
        for (size_t e = first[i]; e < first[i + 1]; ++e) shapes.push_back(ShapeOf(unwrap, entries[e].mesh, entries[e].triangle));
        const int x = static_cast<int>(entries[first[i]].texel) % unwrap.width, y = static_cast<int>(entries[first[i]].texel) / unwrap.width;
        const std::vector<SurfacePoint>   points = Spread(shapes, x, y, samples);
        std::optional<std::vector<Place>> alike;
        if (ask.quick && ask.dropBuried && ask.clear && ask.split) alike = PlaceAlike(scene, bvh, shapes, points, unwrap.Density(entries[first[i]].mesh));
        if (alike && alike->empty()) return;
        for (size_t k = 0; k < points.size(); ++k) {
            const SurfacePoint& point = points[k];
            Place               at;
            if (alike) at = (*alike)[k];
            else if (!PlaceAt(scene, bvh, point, ask, at)) continue;
            const dvec3 raised = alike ? dvec3(at.at) : Raised(bvh, at, unwrap.Density(point.mesh));
            auto        home   = std::find_if(pieces.begin(), pieces.end(), [&](const Piece& p) { return alike || !ask.split || !Apart(bvh, p.seed, raised); });
            if (home == pieces.end()) {
                if (pieces.size() < kPieces) {
                    Piece& p = pieces.emplace_back();
                    p.seed   = raised;
                    p.places.reserve(points.size() - k), p.uv.reserve(points.size() - k);
                }
                home = pieces.end() - 1;
            }
            const auto corner = [&](int k) { return unwrap.meshes[point.mesh].uv[unwrap.meshes[point.mesh].index[point.triangle * 3 + k]]; };
            home->places.push_back(at);
            home->uv.push_back(corner(0) + point.u * (corner(1) - corner(0)) + point.v * (corner(2) - corner(0)));
        }
        for (Piece& p : pieces) {
            dvec3 middle(0.0);
            for (const Place& place : p.places) middle += dvec3(place.at) / double(p.places.size());
            p.anchor = *std::min_element(p.places.begin(), p.places.end(), [&](const Place& a, const Place& b) { return glm::distance(dvec3(a.at), middle) < glm::distance(dvec3(b.at), middle); });
            p.raised = Raised(bvh, p.anchor, unwrap.Density(entries[first[i]].mesh));
            p.open   = OpenAt(bvh, dvec3(p.anchor.at), dvec3(p.anchor.face));
        }
    };
    out.texels.width  = unwrap.width;
    out.texels.height = unwrap.height;
    // There are gigabytes of points: never here twice, nor moved to make room.
    out.texels.places.reserve(out.touched * samples), out.uv.reserve(out.touched * samples);
    Aside::Work(0, out.touched);
    for (size_t from = 0; from < out.touched; from += kTogether) {
        const size_t many = std::min(kTogether, out.touched - from);
        Parallel(many, [&](size_t k) { together[k].clear(), place(from + k, together[k]); });
        for (size_t k = 0; k < many; ++k) {
            const Entry& e = entries[first[from + k]];
            out.buried += together[k].empty();
            for (const Piece& p : together[k]) {
                out.texels.x.push_back(static_cast<int>(e.texel) % unwrap.width);
                out.texels.y.push_back(static_cast<int>(e.texel) / unwrap.width);
                out.texels.ranges.push_back({static_cast<uint32_t>(out.texels.places.size()), static_cast<uint32_t>(p.places.size())});
                out.texels.places.insert(out.texels.places.end(), p.places.begin(), p.places.end());
                out.uv.insert(out.uv.end(), p.uv.begin(), p.uv.end());
                out.anchor.push_back(p.anchor);
                out.raised.push_back(p.raised);
                out.open.push_back(p.open);
                out.chart.push_back(charts[e.mesh][e.triangle]);
            }
        }
        Aside::Work(from + many, out.touched);
    }
    out.points = out.texels.places.size();
    return out;
}

}  // namespace se::bake
