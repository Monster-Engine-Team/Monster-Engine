#include "engine/lightbake/Layout.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <numbers>
#include <numeric>
#include <stdexcept>
#include <tuple>

#include "engine/lightbake/Parallel.h"

#include "xatlas/xatlas.h"

namespace se::bake {

using glm::dvec3;

namespace {

// Keeps a chart's edges off the exact middle of a texel, where rounding would decide whether the
// next texel is read. Twice what the 8-bit weights of a graphics card can be off by.
constexpr float kMargin = 1.0f / 128.0f;
// A side may lose this much of a texel before the chart is given one more.
constexpr float kGive = 0.05f;

using Bits = std::vector<std::vector<uint64_t>>;  // rows of bits

struct Chart {
    int                   mesh = 0;
    std::vector<uint32_t> vertices, triangles;  // of its mesh
    vec2                  size{0.0f};           // texels
    glm::ivec2            phase{0};             // where in its first block it starts
    int                   columns = 0, rows = 0;  // blocks
    Bits                  bits[2];                // the blocks as it lies; with x and y swapped
    glm::ivec2            block{0};
    bool                  swapped = false;
};

// Turns what xatlas laid out back into the surface's own size: xatlas stretches each chart to whole
// texels. The scale of an axis comes from the root mean square of its gradient along the surface.
void Rescale(const Mesh& mesh, UnwrappedMesh& out, Chart& chart, float texelsPerMetre) {
    double gradient[2] = {}, area = 0.0;
    for (uint32_t t : chart.triangles) {
        const uint32_t* i     = &out.index[t * 3];
        const dvec3     a     = mesh.position[out.source[i[0]]];
        const dvec3     e1    = dvec3(mesh.position[out.source[i[1]]]) - a, e2 = dvec3(mesh.position[out.source[i[2]]]) - a;
        const dvec3     n     = glm::cross(e1, e2);
        const double    twice = glm::length(n);
        if (!(twice > 0.0)) continue;
        const dvec3 g1 = glm::cross(e2, n) / (twice * twice), g2 = glm::cross(n, e1) / (twice * twice);
        for (int k = 0; k < 2; ++k) {
            const dvec3 g = double(out.uv[i[1]][k] - out.uv[i[0]][k]) * g1 + double(out.uv[i[2]][k] - out.uv[i[0]][k]) * g2;
            gradient[k] += twice * glm::dot(g, g);
        }
        area += twice;
    }
    vec2 low(1e30f), high(-1e30f), scale(1.0f);
    for (uint32_t v : chart.vertices) low = glm::min(low, out.uv[v]), high = glm::max(high, out.uv[v]);
    for (int k = 0; k < 2; ++k) {
        if (area > 0.0 && gradient[k] > 0.0) scale[k] = static_cast<float>(texelsPerMetre / std::sqrt(gradient[k] / area));
        const float side = (high[k] - low[k]) * scale[k];
        chart.size[k]    = std::max(1.0f, std::ceil(side - kGive)) - 2.0f * kMargin;
        if (side > 0.0f) scale[k] *= chart.size[k] / side;
    }
    for (uint32_t v : chart.vertices) out.uv[v] = glm::clamp((out.uv[v] - low) * scale, vec2(0.0f), chart.size);
}

// The texels a filter reads from the chart.
struct Footprint {
    int               width = 0, height = 0;
    std::vector<bool> at;
    size_t            count = 0;
};

// The chart's corner lies in the middle of texel (before, before).
int Before(Filter filter) {
    return static_cast<int>(Reach(filter)) - 1;
}
vec2 Corner(Filter filter) {
    return vec2(static_cast<float>(Before(filter)) + 0.5f + kMargin);
}

Footprint FootprintOf(const UnwrappedMesh& mesh, const Chart& chart, Filter filter) {
    const float reach = Reach(filter);
    Footprint   f;
    f.width  = static_cast<int>(std::lround(chart.size.x + 2.0f * kMargin)) + 1 + 2 * Before(filter);
    f.height = static_cast<int>(std::lround(chart.size.y + 2.0f * kMargin)) + 1 + 2 * Before(filter);
    f.at.assign(static_cast<size_t>(f.width) * f.height, false);
    for (uint32_t t : chart.triangles) {
        vec2 p[3];
        for (int k = 0; k < 3; ++k) p[k] = mesh.uv[mesh.index[t * 3 + k]] + Corner(filter);
        const glm::ivec2 low  = glm::max(glm::ivec2(glm::min(p[0], glm::min(p[1], p[2])) - reach - 0.5f), glm::ivec2(0));
        const glm::ivec2 high = glm::min(glm::ivec2(glm::max(p[0], glm::max(p[1], p[2])) + reach), glm::ivec2(f.width - 1, f.height - 1));
        for (int y = low.y; y <= high.y; ++y)
            for (int x = low.x; x <= high.x; ++x) {
                const size_t at = static_cast<size_t>(y) * f.width + x;
                if (f.at[at] || !Meets({x + 0.5f, y + 0.5f}, reach, p[0], p[1], p[2])) continue;
                f.at[at] = true;
                ++f.count;
            }
    }
    return f;
}

// Starts the chart where in a block it touches the fewest of them. Returns how many.
size_t TakeBlocks(const Footprint& f, int block, Chart& chart) {
    size_t best = SIZE_MAX;
    for (int py = 0; py < block; ++py)
        for (int px = 0; px < block; ++px) {
            const int         columns = (f.width + px + block - 1) / block, rows = (f.height + py + block - 1) / block;
            std::vector<bool> taken(static_cast<size_t>(columns) * rows, false);
            for (int y = 0; y < f.height; ++y)
                for (int x = 0; x < f.width; ++x)
                    if (f.at[static_cast<size_t>(y) * f.width + x]) taken[static_cast<size_t>((y + py) / block) * columns + (x + px) / block] = true;
            const size_t count = static_cast<size_t>(std::count(taken.begin(), taken.end(), true));
            if (count > best || (count == best && columns * rows >= chart.columns * chart.rows)) continue;
            best          = count;
            chart.phase   = {px, py};
            chart.columns = columns;
            chart.rows    = rows;
            chart.bits[0].assign(rows, std::vector<uint64_t>((columns + 63) / 64, 0));
            chart.bits[1].assign(columns, std::vector<uint64_t>((rows + 63) / 64, 0));
            for (int y = 0; y < rows; ++y)
                for (int x = 0; x < columns; ++x)
                    if (taken[static_cast<size_t>(y) * columns + x]) {
                        chart.bits[0][y][x / 64] |= 1ull << (x % 64);
                        chart.bits[1][x][y / 64] |= 1ull << (y % 64);
                    }
        }
    return best;
}

// The map's blocks, as many rows as it takes.
struct Board {
    int  columns = 0;
    Bits rows;

    bool Free(const Bits& piece, int x, int y) const {
        const int word = x / 64, shift = x % 64;
        for (size_t r = 0; r < piece.size() && y + r < rows.size(); ++r) {
            const auto& line = rows[y + r];
            for (size_t w = 0; w < piece[r].size(); ++w) {
                if (word + w < line.size() && (line[word + w] & (piece[r][w] << shift))) return false;
                if (shift && word + w + 1 < line.size() && (line[word + w + 1] & (piece[r][w] >> (64 - shift)))) return false;
            }
        }
        return true;
    }
    void Put(const Bits& piece, int x, int y) {
        const int word = x / 64, shift = x % 64;
        if (rows.size() < y + piece.size()) rows.resize(y + piece.size(), std::vector<uint64_t>((columns + 63) / 64, 0));
        for (size_t r = 0; r < piece.size(); ++r)
            for (size_t w = 0; w < piece[r].size(); ++w) {
                auto& line = rows[y + r];
                if (word + w < line.size()) line[word + w] |= piece[r][w] << shift;
                if (shift && word + w + 1 < line.size()) line[word + w + 1] |= piece[r][w] >> (64 - shift);
            }
    }
};

// The longest run of set bits, or of clear ones, among the first `columns` of a row.
int LongestRun(const std::vector<uint64_t>& row, int columns, bool set) {
    int best = 0, run = 0;
    for (int x = 0; x < columns; ++x) {
        run  = ((row[x / 64] >> (x % 64)) & 1) == static_cast<uint64_t>(set) ? run + 1 : 0;
        best = std::max(best, run);
    }
    return best;
}

// Puts the charts in `order`, each in the lowest free place. Returns the rows it took.
int Pack(std::vector<Chart>& charts, const std::vector<int>& order, int columns) {
    Board            board{.columns = columns, .rows = {}};
    std::vector<int> gap;  // of each row, its longest run of free blocks: most rows are ruled out by it
    std::map<std::pair<int, int>, int> from;  // a shape no smaller than one before it starts looking where that one was put
    std::vector<int>                   needs[2];
    const Bits*                        last = nullptr;
    for (int which : order) {
        Chart& chart = charts[which];
        if (!last || *last != chart.bits[0])
            for (int swap = 0; swap < 2; ++swap) {
                needs[swap].clear();
                for (const auto& row : chart.bits[swap]) needs[swap].push_back(LongestRun(row, swap ? chart.rows : chart.columns, true));
            }
        last         = &chart.bits[0];
        const bool full = std::all_of(needs[0].begin(), needs[0].end(), [&](int n) { return n == chart.columns; });
        const auto key  = std::pair(std::min(chart.columns, chart.rows), std::max(chart.columns, chart.rows));
        int        start = 0;
        if (full)
            if (const auto found = from.find(key); found != from.end()) start = found->second;
        bool placed = false;
        for (int y = start; !placed; ++y)
            for (int swap = 0; swap < 2 && !placed; ++swap) {
                bool fits = true;
                for (size_t r = 0; r < needs[swap].size() && y + r < gap.size() && fits; ++r) fits = gap[y + r] >= needs[swap][r];
                if (!fits) continue;
                for (int x = 0; x + (swap ? chart.rows : chart.columns) <= columns; ++x) {
                    if (!board.Free(chart.bits[swap], x, y)) continue;
                    board.Put(chart.bits[swap], x, y);
                    chart.block   = {x, y};
                    chart.swapped = swap != 0;
                    placed        = true;
                    gap.resize(board.rows.size(), columns);
                    for (size_t r = 0; r < chart.bits[swap].size(); ++r) gap[y + r] = LongestRun(board.rows[y + r], columns, false);
                    if (full) from[key] = y;
                    break;
                }
            }
    }
    return static_cast<int>(board.rows.size());
}

// The flat parts of a mesh whose light has no reason to bend: their own plane is their map. What is
// left, curved or in doubt, stays -1. Regions grow over edges of exactly two triangles.
std::vector<int> FlatParts(const Mesh& mesh, int& count) {
    const size_t       triangles = mesh.index.size() / 3;
    std::vector<int>   part(triangles, -1);
    std::vector<dvec3> face(triangles, dvec3(0.0));
    std::vector<uint8_t> flat(triangles, 0);
    struct Side {
        uint32_t a, b, triangle;
        bool     operator<(const Side& o) const { return std::tie(a, b, triangle) < std::tie(o.a, o.b, o.triangle); }
    };
    std::vector<Side> sides;
    sides.reserve(triangles * 3);
    for (uint32_t t = 0; t < triangles; ++t) {
        const uint32_t* v = &mesh.index[t * 3];
        const dvec3     n = glm::cross(dvec3(mesh.position[v[1]]) - dvec3(mesh.position[v[0]]), dvec3(mesh.position[v[2]]) - dvec3(mesh.position[v[0]]));
        const double    l = glm::length(n);
        if (l > 1e-12) {
            face[t] = n / l;
            flat[t] = 1;
            for (int k = 0; k < 3; ++k) flat[t] &= glm::dot(dvec3(mesh.normal[v[k]]), face[t]) > 0.9998;
        }
        for (int k = 0; k < 3; ++k) sides.push_back({std::min(v[k], v[(k + 1) % 3]), std::max(v[k], v[(k + 1) % 3]), t});
    }
    std::sort(sides.begin(), sides.end());
    std::vector<std::array<int, 3>> beside(triangles, {-1, -1, -1});
    for (size_t i = 0; i < sides.size();) {
        size_t end = i;
        while (end < sides.size() && sides[end].a == sides[i].a && sides[end].b == sides[i].b) ++end;
        if (end - i == 2)
            for (int k = 0; k < 2; ++k) *std::find(beside[sides[i + k].triangle].begin(), beside[sides[i + k].triangle].end(), -1) = static_cast<int>(sides[i + 1 - k].triangle);
        i = end;
    }
    std::vector<uint32_t> open;
    for (uint32_t seed = 0; seed < triangles; ++seed) {
        if (!flat[seed] || part[seed] >= 0) continue;
        const dvec3 n = face[seed], at = mesh.position[mesh.index[seed * 3]];
        open.assign(1, seed);
        part[seed] = count;
        while (!open.empty()) {
            const uint32_t t = open.back();
            open.pop_back();
            for (int next : beside[t]) {
                if (next < 0 || !flat[next] || part[next] >= 0 || glm::dot(face[next], n) < 0.99999) continue;
                bool on = true;
                for (int k = 0; k < 3; ++k) on &= std::abs(glm::dot(dvec3(mesh.position[mesh.index[next * 3 + k]]) - at, n)) < 1e-4;
                if (!on) continue;
                part[next] = count;
                open.push_back(static_cast<uint32_t>(next));
            }
        }
        ++count;
    }
    return part;
}

// Lays the flat parts out in their own planes, turned so that most of their outline runs along x or y.
void LayFlat(const Mesh& mesh, const std::vector<int>& part, int parts, UnwrappedMesh& to) {
    std::vector<std::vector<uint32_t>> of(parts);
    for (uint32_t t = 0; t < part.size(); ++t)
        if (part[t] >= 0) of[part[t]].push_back(t);
    std::vector<uint32_t> number(mesh.position.size(), UINT32_MAX);
    for (const auto& triangles : of) {
        dvec3 n(0.0);
        // An edge between two triangles of the part is no outline: a rectangle's diagonal is its longest edge.
        std::map<std::pair<uint32_t, uint32_t>, int> times;
        for (uint32_t t : triangles) {
            const uint32_t* v = &mesh.index[t * 3];
            n += glm::cross(dvec3(mesh.position[v[1]]) - dvec3(mesh.position[v[0]]), dvec3(mesh.position[v[2]]) - dvec3(mesh.position[v[0]]));
            for (int k = 0; k < 3; ++k) ++times[std::minmax(v[k], v[(k + 1) % 3])];
        }
        n = glm::normalize(n);
        dvec3 x, y;
        {
            const dvec3 other = std::abs(n.x) < 0.5 ? dvec3(1, 0, 0) : dvec3(0, 1, 0);
            x                 = glm::normalize(glm::cross(other, n)), y = glm::cross(n, x);
        }
        // How much outline there is in each direction, a quarter turn counting as none.
        constexpr int                                      kTurns = 360;
        std::array<std::pair<double, double>, kTurns + 1> turns{};  // length; the angle of its longest edge
        std::array<double, kTurns + 1>                    longest{};
        for (const auto& [edge, count] : times) {
            if (count != 1) continue;
            const dvec3  side = dvec3(mesh.position[edge.second]) - dvec3(mesh.position[edge.first]);
            const double far = glm::length(side), quarter = std::numbers::pi / 2.0;
            double       angle = std::atan2(glm::dot(side, y), glm::dot(side, x));
            angle -= quarter * std::floor(angle / quarter);
            const int bin = static_cast<int>(std::lround(angle / quarter * kTurns)) % kTurns;
            turns[bin].first += far;
            if (far > longest[bin]) longest[bin] = far, turns[bin].second = angle;
        }
        const double turn = std::max_element(turns.begin(), turns.end(), [](const auto& a, const auto& b) { return a.first < b.first; })->second;
        const dvec3  flat = x;
        x = std::cos(turn) * flat + std::sin(turn) * y, y = glm::cross(n, x);
        const dvec3 at = mesh.position[mesh.index[triangles[0] * 3]];
        for (uint32_t t : triangles)
            for (int k = 0; k < 3; ++k) {
                const uint32_t v = mesh.index[t * 3 + k];
                if (number[v] == UINT32_MAX) {
                    number[v] = static_cast<uint32_t>(to.uv.size());
                    to.source.push_back(v);
                    const dvec3 off = dvec3(mesh.position[v]) - at;
                    to.uv.push_back({glm::dot(off, x), glm::dot(off, y)});
                }
                to.index[t * 3 + k] = number[v];
            }
        for (uint32_t t : triangles)
            for (int k = 0; k < 3; ++k) number[mesh.index[t * 3 + k]] = UINT32_MAX;
    }
}

// The scene's meshes in charts, coordinates at any scale: flat parts by their planes, the rest by xatlas.
void Cut(const Scene& scene, Unwrap& unwrap) {
    struct Destroy {
        void operator()(xatlas::Atlas* a) const {
            xatlas::Destroy(a);
        }
    };
    const std::unique_ptr<xatlas::Atlas, Destroy> atlas(xatlas::Create());
    xatlas::SetPrint([](const char*, ...) { return 0; }, false);
    std::vector<size_t>                inMap, curved;
    for (size_t m = 0; m < scene.meshes.size(); ++m)
        if (!unwrap.meshes[m].byVertex) inMap.push_back(m);
    std::vector<std::vector<uint32_t>> left(scene.meshes.size());  // triangles for xatlas
    Parallel(inMap.size(), [&](size_t i) {
        const size_t           m     = inMap[i];
        int                    parts = 0;
        const std::vector<int> part  = FlatParts(scene.meshes[m], parts);
        unwrap.meshes[m].index.assign(scene.meshes[m].index.size(), UINT32_MAX);
        LayFlat(scene.meshes[m], part, parts, unwrap.meshes[m]);
        for (uint32_t t = 0; t < part.size(); ++t)
            if (part[t] < 0) left[m].push_back(t);
    }, 1);
    std::vector<std::vector<uint32_t>> index(scene.meshes.size());
    for (size_t m : inMap) {
        if (left[m].empty()) continue;
        curved.push_back(m);
        const Mesh& mesh = scene.meshes[m];
        for (uint32_t t : left[m]) index[m].insert(index[m].end(), {mesh.index[t * 3], mesh.index[t * 3 + 1], mesh.index[t * 3 + 2]});
        xatlas::MeshDecl decl;
        decl.vertexPositionData   = mesh.position.data();
        decl.vertexPositionStride = sizeof(vec3);
        decl.vertexNormalData     = mesh.normal.data();
        decl.vertexNormalStride   = sizeof(vec3);
        decl.vertexCount          = static_cast<uint32_t>(mesh.position.size());
        decl.indexData            = index[m].data();
        decl.indexCount           = static_cast<uint32_t>(index[m].size());
        decl.indexFormat          = xatlas::IndexFormat::UInt32;
        const auto error          = xatlas::AddMesh(atlas.get(), decl);
        if (error != xatlas::AddMeshError::Success) throw std::runtime_error(std::string("xatlas: ") + xatlas::StringForEnum(error) + " in " + mesh.name);
    }
    if (curved.empty()) return;
    // Light jumps where the normals do, so no chart goes across a hard edge.
    xatlas::ChartOptions charting;
    charting.normalSeamWeight = 1e4f;
    charting.maxIterations    = 1;
    xatlas::ComputeCharts(atlas.get(), charting);
    // Only its shapes are used: the packing here keeps the density even and knows the filter.
    xatlas::PackOptions packing;
    packing.texelsPerUnit = unwrap.texelsPerMetre;
    packing.bilinear      = false;
    xatlas::PackCharts(atlas.get(), packing);

    for (size_t n = 0; n < curved.size(); ++n) {
        const size_t        m      = curved[n];
        const xatlas::Mesh& from   = atlas->meshes[n];
        const Mesh&         source = scene.meshes[m];
        UnwrappedMesh&      to     = unwrap.meshes[m];
        // Vertices without a chart belong to triangles that xatlas finds too small: those get a chart each below.
        std::vector<uint32_t> number(from.vertexCount, UINT32_MAX);
        for (uint32_t v = 0; v < from.vertexCount; ++v) {
            if (from.vertexArray[v].chartIndex < 0) continue;
            number[v] = static_cast<uint32_t>(to.uv.size());
            to.source.push_back(from.vertexArray[v].xref);
            to.uv.push_back({from.vertexArray[v].uv[0], from.vertexArray[v].uv[1]});
        }
        for (size_t j = 0; j < left[m].size(); ++j) {
            const size_t i = left[m][j] * size_t{3};
            for (int k = 0; k < 3; ++k) to.index[i + k] = number[from.indexArray[j * 3 + k]];
            if (to.index[i] != UINT32_MAX) continue;
            const dvec3  a = source.position[source.index[i]], side = dvec3(source.position[source.index[i + 1]]) - a;
            const dvec3  rest = dvec3(source.position[source.index[i + 2]]) - a;
            const double wide = glm::length(side);
            const dvec3  x    = wide > 0.0 ? side / wide : dvec3(0.0);
            const double along = glm::dot(rest, x);
            const vec2   uv[3] = {{0.0f, 0.0f}, {wide, 0.0f}, {along, glm::length(rest - along * x)}};
            for (int k = 0; k < 3; ++k) {
                to.index[i + k] = static_cast<uint32_t>(to.uv.size());
                to.source.push_back(source.index[i + k]);
                to.uv.push_back(uv[k]);
            }
        }
    }
}

}  // namespace

bool Meets(const vec2& middle, float half, const vec2& a, const vec2& b, const vec2& c) {
    const vec2 p[3] = {a - middle, b - middle, c - middle};
    for (int k = 0; k < 2; ++k)
        if (std::min({p[0][k], p[1][k], p[2][k]}) >= half || std::max({p[0][k], p[1][k], p[2][k]}) <= -half) return false;
    for (int i = 0; i < 3; ++i) {
        const vec2  edge = p[(i + 1) % 3] - p[i], n(edge.y, -edge.x);
        const float d[3] = {glm::dot(n, p[0]), glm::dot(n, p[1]), glm::dot(n, p[2])}, r = half * (std::abs(n.x) + std::abs(n.y));
        if (std::min({d[0], d[1], d[2]}) >= r || std::max({d[0], d[1], d[2]}) <= -r) return false;
    }
    return true;
}

std::vector<std::vector<int>> ChartsOf(const Unwrap& unwrap, int* count) {
    std::vector<std::vector<int>> all;
    int                           next = 0;
    for (const UnwrappedMesh& mesh : unwrap.meshes) {
        std::vector<uint32_t> root(mesh.uv.size());
        std::iota(root.begin(), root.end(), 0u);
        const auto find = [&](uint32_t v) {
            while (root[v] != v) v = root[v] = root[root[v]];
            return v;
        };
        for (size_t i = 0; i + 2 < mesh.index.size() && !mesh.byVertex; i += 3)
            for (int k = 1; k < 3; ++k) root[find(mesh.index[i + k])] = find(mesh.index[i]);
        std::vector<int> number(mesh.uv.size(), -1);
        auto&            charts = all.emplace_back();
        if (mesh.byVertex) {
            charts.assign(mesh.index.size() / 3, -1);
            continue;
        }
        for (size_t i = 0; i + 2 < mesh.index.size(); i += 3) {
            int& n = number[find(mesh.index[i])];
            if (n < 0) n = next++;
            charts.push_back(n);
        }
    }
    if (count) *count = next;
    return all;
}

Unwrap MakeUnwrap(const Scene& scene, const LayoutAsk& ask, LayoutCost* cost) {
    Unwrap unwrap;
    unwrap.texelsPerMetre = ask.texelsPerMetre;
    unwrap.meshes.resize(scene.meshes.size());
    for (size_t m = 0; m < std::min(scene.meshes.size(), ask.byVertex.size()); ++m) {
        if (!ask.byVertex[m]) continue;
        UnwrappedMesh& mesh = unwrap.meshes[m];
        mesh.byVertex       = true;
        mesh.index          = scene.meshes[m].index;
        mesh.source.resize(scene.meshes[m].position.size());
        std::iota(mesh.source.begin(), mesh.source.end(), 0u);
    }
    for (size_t m = 0; m < std::min(scene.meshes.size(), ask.density.size()); ++m) unwrap.meshes[m].texelsPerMetre = ask.density[m];
    Cut(scene, unwrap);

    LayoutCost         sum;
    const auto         chartOf = ChartsOf(unwrap, &sum.charts);
    std::vector<Chart> charts(sum.charts);
    for (size_t m = 0; m < chartOf.size(); ++m) {
        if (unwrap.meshes[m].byVertex) continue;
        const Mesh&       mesh = scene.meshes[m];
        std::vector<bool> seen(unwrap.meshes[m].uv.size(), false);
        for (size_t t = 0; t < chartOf[m].size(); ++t) {
            Chart& chart = charts[chartOf[m][t]];
            chart.mesh   = static_cast<int>(m);
            chart.triangles.push_back(static_cast<uint32_t>(t));
            for (int k = 0; k < 3; ++k)
                if (const uint32_t v = unwrap.meshes[m].index[t * 3 + k]; !seen[v]) {
                    seen[v] = true;
                    chart.vertices.push_back(v);
                }
            const dvec3 a = mesh.position[mesh.index[t * 3]];
            sum.surface += 0.5 * glm::length(glm::cross(dvec3(mesh.position[mesh.index[t * 3 + 1]]) - a, dvec3(mesh.position[mesh.index[t * 3 + 2]]) - a)) * double(unwrap.Density(m)) * unwrap.Density(m);
        }
    }

    std::vector<std::pair<size_t, size_t>> takes(charts.size());  // texels a filter reads, blocks
    Parallel(charts.size(), [&](size_t i) {
        Chart& chart = charts[i];
        Rescale(scene.meshes[chart.mesh], unwrap.meshes[chart.mesh], chart, unwrap.Density(chart.mesh));
        const Footprint f = FootprintOf(unwrap.meshes[chart.mesh], chart, ask.filter);
        takes[i]          = {f.count, TakeBlocks(f, ask.block, chart)};
    }, 1);
    size_t blocks  = 0;
    int    longest = 1;
    for (size_t i = 0; i < charts.size(); ++i) sum.read += takes[i].first, blocks += takes[i].second, longest = std::max({longest, charts[i].columns, charts[i].rows});
    std::vector<int> order(charts.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        const auto key = [&](int i) { return std::pair(std::max(charts[i].columns, charts[i].rows), charts[i].columns * charts[i].rows); };
        return key(a) > key(b);
    });
    // From a square's width to one and a half times it: the smallest map wins.
    const int square  = std::max(longest, static_cast<int>(std::ceil(std::sqrt(static_cast<double>(blocks)))));
    const int step    = std::max(1, square / (charts.size() > 2000 ? 2 : 32));
    int       columns = 0, rows = 0;
    struct Try {
        std::vector<Chart> charts;
        int                rows = 0;
    };
    std::vector<Try> tries(static_cast<size_t>((square / 2 + 1) / step + 1));
    Parallel(tries.size(), [&](size_t i) { tries[i].charts = charts, tries[i].rows = Pack(tries[i].charts, order, square + static_cast<int>(i) * step); }, 1);
    std::vector<Chart> best;
    for (size_t i = 0; i < tries.size(); ++i) {
        const int wide = square + static_cast<int>(i) * step;
        if (best.empty() || static_cast<int64_t>(wide) * tries[i].rows < static_cast<int64_t>(columns) * rows) best = std::move(tries[i].charts), columns = wide, rows = tries[i].rows;
    }
    unwrap.width  = (columns * ask.block + 3) / 4 * 4;  // compressed maps come in blocks of 4 whatever `block` is
    unwrap.height = (rows * ask.block + 3) / 4 * 4;
    for (const Chart& chart : best) {
        UnwrappedMesh& mesh = unwrap.meshes[chart.mesh];
        for (uint32_t v : chart.vertices) {
            vec2 at = mesh.uv[v] + Corner(ask.filter) + vec2(chart.phase);
            if (chart.swapped) at = {at.y, at.x};
            mesh.uv[v] = (at + vec2(chart.block * ask.block)) / vec2(unwrap.width, unwrap.height);
        }
    }
    sum.owned = blocks * ask.block * ask.block;
    sum.map   = static_cast<size_t>(unwrap.width) * unwrap.height;
    if (cost) *cost = sum;
    return unwrap;
}

}  // namespace se::bake
