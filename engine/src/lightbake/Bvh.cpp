#include "engine/lightbake/Bvh.h"

#include <immintrin.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

// The two products of an edge function have to be rounded apart: that is what makes the function of
// a shared edge the exact opposite in the two triangles.
#pragma fp_contract(off)

namespace se::bake {
namespace {

constexpr int   kWide = 4, kLeaf = 4, kBins = 32, kDeep = 64, kStack = 512;
constexpr float kFar = std::numeric_limits<float>::max();

struct Box {
    vec3 low{kFar}, high{-kFar};

    void Add(const vec3& p) {
        low  = glm::min(low, p);
        high = glm::max(high, p);
    }
    void Add(const Box& b) {
        low  = glm::min(low, b.low);
        high = glm::max(high, b.high);
    }
    double Area() const {
        const glm::dvec3 d = glm::dvec3(high) - glm::dvec3(low);
        return d.x < 0.0 ? 0.0 : d.x * d.y + d.y * d.z + d.z * d.x;
    }
};

struct Triangle {
    vec3     corner[3];
    uint32_t mesh, number;
    bool     sheet;  // Material::sheet: it has no back
};

// Four children side by side. planes[axis] and planes[axis + 3] are the low and the high sides.
struct alignas(64) Node {
    float    planes[6][kWide];
    uint32_t child[kWide];  // a node, or the first triangle of a leaf
    uint32_t count[kWide];  // triangles in the leaf; 0: a node
    uint32_t four[kWide];   // a leaf's corners, in `fours`
};

// The corners of the (up to four) triangles from a leaf's first on, side by side: corner[k][axis].
struct alignas(64) Four {
    float corner[3][3][kLeaf] = {};
};

// The ray as Woop, Benthin and Wald (2013) turn it: along z, where the triangle test is done in 2D.
struct Ray {
    glm::dvec3 from;
    double     inverse[3];
    int        x, y, z;
    double     sx, sy, sz;

    Ray(const glm::dvec3& origin, const glm::dvec3& d) : from(origin) {
        const glm::dvec3 a = glm::abs(d);
        z                  = a.x > a.y ? (a.x > a.z ? 0 : 2) : (a.y > a.z ? 1 : 2);
        x                  = (z + 1) % 3;
        y                  = (z + 2) % 3;
        if (d[z] < 0.0) std::swap(x, y);  // keeps the winding
        sx = d[x] / d[z];
        sy = d[y] / d[z];
        sz = 1.0 / d[z];
        for (int i = 0; i < 3; ++i) inverse[i] = 1.0 / d[i];
    }

    // Which of four triangles Meets may say yes to, by its own sums, which round the same here: all but those
    // whose edges it finds the ray outside of.
    int Near(const Four& f) const {
        const __m256d shearX = _mm256_set1_pd(sx), shearY = _mm256_set1_pd(sy), none = _mm256_setzero_pd();
        __m256d       px[3], py[3];
        for (int i = 0; i < 3; ++i) {
            const auto    along = [&](int axis) { return _mm256_sub_pd(_mm256_cvtps_pd(_mm_load_ps(f.corner[i][axis])), _mm256_set1_pd(from[axis])); };
            const __m256d pz    = along(z);
            px[i]               = _mm256_sub_pd(along(x), _mm256_mul_pd(shearX, pz));
            py[i]               = _mm256_sub_pd(along(y), _mm256_mul_pd(shearY, pz));
        }
        __m256d under = none, over = none;
        for (const auto& [i, k] : {std::pair(2, 1), std::pair(0, 2), std::pair(1, 0)}) {
            const __m256d edge = _mm256_sub_pd(_mm256_mul_pd(px[i], py[k]), _mm256_mul_pd(py[i], px[k]));
            under              = _mm256_or_pd(under, _mm256_cmp_pd(edge, none, _CMP_LT_OQ));
            over               = _mm256_or_pd(over, _mm256_cmp_pd(edge, none, _CMP_GT_OQ));
        }
        return ~_mm256_movemask_pd(_mm256_and_pd(under, over)) & 15;
    }

    // Edges count as inside for both triangles that share them.
    bool Meets(const Triangle& t, double nearest, double farthest, double& distance, double& v, double& w, bool& back) const {
        double px[3], py[3], pz[3];
        for (int i = 0; i < 3; ++i) {
            const glm::dvec3 p = glm::dvec3(t.corner[i]) - from;
            px[i]              = p[x] - sx * p[z];
            py[i]              = p[y] - sy * p[z];
            pz[i]              = sz * p[z];
        }
        const double a = px[2] * py[1] - py[2] * px[1];
        const double b = px[0] * py[2] - py[0] * px[2];
        const double c = px[1] * py[0] - py[1] * px[0];
        if ((a < 0.0 || b < 0.0 || c < 0.0) && (a > 0.0 || b > 0.0 || c > 0.0)) return false;
        const double sum = a + b + c;
        if (sum == 0.0) return false;  // seen on its edge: its neighbours have it
        distance = (a * pz[0] + b * pz[1] + c * pz[2]) / sum;
        if (!(distance > nearest && distance < farthest)) return false;
        v    = b / sum;
        w    = c / sum;
        back = sum < 0.0;
        return true;
    }
};

}  // namespace

struct Bvh::Data {
    const Scene&          scene;
    std::vector<Node>     nodes;
    std::vector<Triangle> triangles;
    std::vector<Four>     fours;  // by leaf

    // While building.
    std::vector<Box>      boxes;
    std::vector<vec3>     middles;
    std::vector<uint32_t> order;
    float                 margin = 0.0f;

    Data(const Scene& s, bool crossed) : scene(s) {
        std::vector<Triangle> all;
        float                 reach = 0.0f;
        for (uint32_t m = 0; m < s.meshes.size(); ++m) {
            const Mesh& mesh = s.meshes[m];
            if (!crossed && s.materials[mesh.material].through > 0.0f) continue;
            for (uint32_t i = 0; i + 2 < mesh.index.size(); i += 3) {
                Triangle t{.mesh = m, .number = i / 3, .sheet = s.materials[mesh.material].sheet};
                Box      box;
                for (int k = 0; k < 3; ++k) {
                    t.corner[k] = mesh.position[mesh.index[i + k]];
                    box.Add(t.corner[k]);
                    for (int axis = 0; axis < 3; ++axis) reach = std::max(reach, std::abs(t.corner[k][axis]));
                }
                all.push_back(t);
                boxes.push_back(box);
                middles.push_back(0.5f * (box.low + box.high));
                order.push_back(static_cast<uint32_t>(order.size()));
            }
        }
        // Far wider than what doubles round away, so a box never loses what the triangle test would keep.
        margin = 1e-6f * std::max(reach, 1e-3f);
        if (!all.empty()) {
            Build(0, static_cast<uint32_t>(all.size()), 0);
            triangles.reserve(all.size());
            for (uint32_t i : order) triangles.push_back(all[i]);
            for (Node& node : nodes)
                for (int i = 0; i < kWide; ++i) {
                    if (!node.count[i]) continue;
                    Four& four = fours.emplace_back();
                    for (uint32_t t = 0; t < node.count[i]; ++t)
                        for (int k = 0; k < 3; ++k)
                            for (int axis = 0; axis < 3; ++axis) four.corner[k][axis][t] = triangles[node.child[i] + t].corner[k][axis];
                    node.four[i] = static_cast<uint32_t>(fours.size()) - 1;
                }
        }
        boxes   = {};
        middles = {};
        order   = {};
    }

    struct Part {
        uint32_t first, last;
        Box      box;
    };

    Part Bound(uint32_t first, uint32_t last) const {
        Part part{first, last, {}};
        for (uint32_t i = first; i < last; ++i) part.box.Add(boxes[order[i]]);
        return part;
    }

    // Cuts where the areas times the counts are least, over the three axes.
    uint32_t Cut(const Part& part, int depth) {
        Box middle;
        for (uint32_t i = part.first; i < part.last; ++i) middle.Add(middles[order[i]]);
        const vec3 size = middle.high - middle.low;
        double     best = std::numeric_limits<double>::max();
        int        axis = -1, at = 0;
        const auto bin = [&](uint32_t i, int a) {
            return std::min(kBins - 1, static_cast<int>((middles[i][a] - middle.low[a]) / size[a] * static_cast<float>(kBins)));
        };
        for (int a = 0; a < 3 && depth < kDeep; ++a) {
            if (!(size[a] > 0.0f)) continue;
            Box      box[kBins];
            uint32_t count[kBins] = {};
            for (uint32_t i = part.first; i < part.last; ++i) {
                const int b = bin(order[i], a);
                box[b].Add(boxes[order[i]]);
                ++count[b];
            }
            double   right[kBins] = {};
            Box      sum;
            uint32_t many = 0;
            for (int b = kBins - 1; b > 0; --b) {
                sum.Add(box[b]);
                many += count[b];
                right[b] = sum.Area() * many;
            }
            sum  = {};
            many = 0;
            for (int b = 1; b < kBins; ++b) {
                sum.Add(box[b - 1]);
                many += count[b - 1];
                const double cost = sum.Area() * many + right[b];
                if (many > 0 && many < part.last - part.first && cost < best) {
                    best = cost;
                    axis = a;
                    at   = b;
                }
            }
        }
        const auto begin = order.begin() + part.first, end = order.begin() + part.last;
        if (axis >= 0) return static_cast<uint32_t>(std::partition(begin, end, [&](uint32_t i) { return bin(i, axis) < at; }) - order.begin());
        const int  longest = size.x > size.y ? (size.x > size.z ? 0 : 2) : (size.y > size.z ? 1 : 2);
        const auto half    = begin + (end - begin) / 2;
        std::nth_element(begin, half, end, [&](uint32_t i, uint32_t j) { return middles[i][longest] < middles[j][longest]; });
        return static_cast<uint32_t>(half - order.begin());
    }

    uint32_t Build(uint32_t first, uint32_t last, int depth) {
        std::vector<Part> parts{Bound(first, last)};
        while (parts.size() < kWide) {
            int widest = -1;
            for (int i = 0; i < static_cast<int>(parts.size()); ++i)
                if (parts[i].last - parts[i].first > kLeaf && (widest < 0 || parts[i].box.Area() > parts[widest].box.Area())) widest = i;
            if (widest < 0) break;
            const Part     whole = parts[widest];
            const uint32_t cut   = Cut(whole, depth);
            parts[widest]        = Bound(whole.first, cut);
            parts.push_back(Bound(cut, whole.last));
        }
        const uint32_t me = static_cast<uint32_t>(nodes.size());
        nodes.emplace_back();
        Node node{};
        for (int i = 0; i < kWide; ++i) {
            const bool there = i < static_cast<int>(parts.size());
            for (int a = 0; a < 3; ++a) {
                node.planes[a][i]     = there ? parts[i].box.low[a] - margin : kFar;  // an empty child is never met
                node.planes[a + 3][i] = there ? parts[i].box.high[a] + margin : -kFar;
            }
            if (!there) continue;
            const uint32_t count = parts[i].last - parts[i].first;
            node.count[i]        = count <= kLeaf ? count : 0;
            node.child[i]        = count <= kLeaf ? parts[i].first : Build(parts[i].first, parts[i].last, depth + 1);
        }
        nodes[me] = node;
        return me;
    }

    bool Empty(const Triangle& t, double v, double w) const {
        const Mesh&     mesh     = scene.meshes[t.mesh];
        const Material& material = scene.materials[mesh.material];
        if (!material.cutout || material.texture < 0) return false;
        const uint32_t* corner = &mesh.index[t.number * size_t{3}];
        const vec2      uv     = static_cast<float>(1.0 - v - w) * mesh.uv[corner[0]] + static_cast<float>(v) * mesh.uv[corner[1]] +
                        static_cast<float>(w) * mesh.uv[corner[2]];
        return scene.textures[material.texture].At(uv).w < 0.5f;
    }

    template <bool any>
    bool Trace(const glm::dvec3& from, const glm::dvec3& direction, double nearest, double farthest, Hit* hit, int* depth = nullptr) const {
        // A ray that is not a number would be let into every box, the empty ones too.
        if (triangles.empty() || !std::isfinite(glm::dot(direction, direction) + from.x + from.y + from.z)) return false;
        const Ray     ray(from, direction);
        const __m256d origin[3]  = {_mm256_set1_pd(from.x), _mm256_set1_pd(from.y), _mm256_set1_pd(from.z)};
        const __m256d inverse[3] = {_mm256_set1_pd(ray.inverse[0]), _mm256_set1_pd(ray.inverse[1]), _mm256_set1_pd(ray.inverse[2])};
        int           enter[3], leave[3];
        for (int a = 0; a < 3; ++a) {
            enter[a] = std::signbit(ray.inverse[a]) ? a + 3 : a;
            leave[a] = std::signbit(ray.inverse[a]) ? a : a + 3;
        }
        struct Entry {
            uint32_t child, count, four;
            double   distance;
        };
        std::array<Entry, kStack> stack;
        int                       top = 0;
        stack[top++]                  = {0, 0, 0, nearest};
        bool found                    = false;
        while (top) {
            const Entry entry = stack[--top];
            if (entry.distance > farthest) continue;
            if (entry.count) {
                const int near = ray.Near(fours[entry.four]);
                for (uint32_t i = entry.child; i < entry.child + entry.count; ++i) {
                    if (!(near >> (i - entry.child) & 1)) continue;
                    double distance, v, w;
                    bool   back;
                    if (!ray.Meets(triangles[i], nearest, farthest, distance, v, w, back) || Empty(triangles[i], v, w)) continue;
                    if constexpr (any) return true;
                    if (depth) {
                        if (!triangles[i].sheet) *depth += back ? 1 : -1;
                        continue;
                    }
                    farthest = distance;
                    found    = true;
                    if (hit) *hit = {distance, triangles[i].mesh, triangles[i].number, static_cast<float>(v), static_cast<float>(w), back && !triangles[i].sheet};
                }
                continue;
            }
            const Node& node = nodes[entry.child];
            // A side the ray runs along gives 0 times infinity. These min and max then keep their second value.
            __m256d in = _mm256_set1_pd(nearest), out = _mm256_set1_pd(farthest);
            for (int a = 0; a < 3; ++a) {
                in  = _mm256_max_pd(_mm256_mul_pd(_mm256_sub_pd(_mm256_cvtps_pd(_mm_load_ps(node.planes[enter[a]])), origin[a]), inverse[a]), in);
                out = _mm256_min_pd(_mm256_mul_pd(_mm256_sub_pd(_mm256_cvtps_pd(_mm_load_ps(node.planes[leave[a]])), origin[a]), inverse[a]), out);
            }
            const int met = _mm256_movemask_pd(_mm256_cmp_pd(in, out, _CMP_LE_OQ));
            alignas(32) double distance[kWide];
            _mm256_store_pd(distance, in);
            const int bottom = top;
            for (int i = 0; i < kWide; ++i) {
                if (!(met >> i & 1)) continue;
                int at = top++;
                for (; at > bottom && stack[at - 1].distance < distance[i]; --at) stack[at] = stack[at - 1];
                stack[at] = {node.child[i], node.count[i], node.four[i], distance[i]};
            }
        }
        return found;
    }

    bool Any(const glm::dvec3& low, const glm::dvec3& high, const std::function<bool(const vec3*)>& is) const {
        if (triangles.empty()) return false;
        const auto apart = [&](const glm::dvec3& a, const glm::dvec3& b) { return glm::any(glm::greaterThan(a, high)) || glm::any(glm::lessThan(b, low)); };
        std::array<uint32_t, kStack> stack;
        int                          top = 0;
        stack[top++]                     = 0;
        while (top) {
            const Node& node = nodes[stack[--top]];
            for (int i = 0; i < kWide; ++i) {
                if (apart({node.planes[0][i], node.planes[1][i], node.planes[2][i]}, {node.planes[3][i], node.planes[4][i], node.planes[5][i]})) continue;
                if (!node.count[i]) stack[top++] = node.child[i];
                for (uint32_t t = node.child[i]; t < node.child[i] + node.count[i]; ++t) {
                    const vec3* c = triangles[t].corner;
                    if (!apart(glm::min(c[0], glm::min(c[1], c[2])), glm::max(c[0], glm::max(c[1], c[2]))) && is(c)) return true;
                }
            }
        }
        return false;
    }
};

Bvh::Bvh(const Scene& scene, bool crossed) : data_(std::make_unique<Data>(scene, crossed)) {}
Bvh::~Bvh() = default;

bool Bvh::Closest(const glm::dvec3& from, const glm::dvec3& direction, double nearest, double farthest, Hit& hit) const {
    return data_->Trace<false>(from, direction, nearest, farthest, &hit);
}

bool Bvh::Blocked(const glm::dvec3& from, const glm::dvec3& direction, double nearest, double farthest) const {
    return data_->Trace<true>(from, direction, nearest, farthest, nullptr);
}

int Bvh::Depth(const glm::dvec3& from, const glm::dvec3& direction) const {
    int depth = 0;
    data_->Trace<false>(from, direction, 0.0, std::numeric_limits<double>::max(), nullptr, &depth);
    return depth;
}

bool Bvh::Any(const glm::dvec3& low, const glm::dvec3& high, const std::function<bool(const vec3*)>& is) const {
    return data_->Any(low, high, is);
}

}  // namespace se::bake
