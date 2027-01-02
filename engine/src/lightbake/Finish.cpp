#include "engine/lightbake/Finish.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <unordered_map>

#include "engine/lightbake/Parallel.h"

namespace se::bake {

using glm::dvec2;
using glm::dvec3;

namespace {

// Every number of an Arriving that adds up: the light and the harmonics.
constexpr int kNumbers = 30;
float&       Number(Arriving& a, int i) {
    return i < 3 ? a.light[i] : a.radiance[(i - 3) / 3][(i - 3) % 3];
}
float Number(const Arriving& a, int i) {
    return i < 3 ? a.light[i] : a.radiance[(i - 3) / 3][(i - 3) % 3];
}

void Add(Arriving& to, const Arriving& from, float weight) {
    for (int i = 0; i < kNumbers; ++i) Number(to, i) += weight * Number(from, i);
    to.inside += weight * from.inside;
}

// Colour by colour, the darker of the two, with the harmonics that go with it: where it is under
// `share` of the other.
void Darker(Arriving& to, const Arriving& other, float share) {
    for (int c = 0; c < 3; ++c) {
        if (other.light[c] >= share * to.light[c]) continue;
        to.light[c] = other.light[c];
        for (size_t i = 0; i < to.radiance.size(); ++i) to.radiance[i][c] = other.radiance[i][c];
    }
}

struct Near {
    uint32_t piece;
    int      dx, dy;  // from the texel to the piece's
};

}  // namespace

Lightmap Gather(const Unwrap& unwrap, const Placement& placement, std::span<const Arriving> answers, const Bvh& bvh, Filter filter, const GatherAsk& ask, std::vector<vec3>* normal,
                std::vector<uint8_t>* locked, GatherCount* count) {
    const int    width = unwrap.width, height = unwrap.height, reach = static_cast<int>(Reach(filter));
    const size_t size = static_cast<size_t>(width) * height, pieces = placement.texels.ranges.size();
    Lightmap     map{width, height, std::vector<Arriving>(size), std::vector<uint8_t>(size, 0)};
    GatherCount  sum;
    std::vector<vec3> normals(size, vec3(0.0f));

    // The good pieces of each texel: they are side by side in the list.
    struct Own {
        uint32_t first = 0, count = 0;
    };
    std::vector<Own>     own(size);
    std::vector<uint8_t> good(pieces, 0);
    for (uint32_t i = 0; i < pieces; ++i) {
        const size_t at = static_cast<size_t>(placement.texels.y[i]) * width + placement.texels.x[i];
        if (!own[at].count++) own[at].first = i;
        good[i] = !ask.dropInside || answers[i].inside <= 0.5f;
        sum.thrown += !good[i];
    }
    std::vector<uint8_t> dark(size, 0), given(size, 0);
    Parallel(size, [&](size_t at) {
        if (placement.owner[at] < 0) return;
        // The pieces the texel's readers may be beside, those in the texel first and then the nearest.
        thread_local std::vector<Near> near, side;
        const int                      x = static_cast<int>(at % width), y = static_cast<int>(at / width);
        near.clear();
        for (int dy = -reach; dy <= reach; ++dy)
            for (int dx = -reach; dx <= reach; ++dx) {
                if (x + dx < 0 || y + dy < 0 || x + dx >= width || y + dy >= height) continue;
                const Own& o = own[static_cast<size_t>(y + dy) * width + x + dx];
                for (uint32_t i = o.first; i < o.first + o.count; ++i)
                    if (good[i] && placement.chart[i] == placement.owner[at]) near.push_back({i, dx, dy});
            }
        if (near.empty()) return;
        std::stable_sort(near.begin(), near.end(), [](const Near& a, const Near& b) { return a.dx * a.dx + a.dy * a.dy < b.dx * b.dx + b.dy * b.dy; });
        // Apart by what stands between them.
        struct Side {
            Arriving value;
            vec3     normal{0.0f};
            float    weight = 0.0f, open = 0.0f;
            bool     here = false;  // the value was traced in this texel
        };
        std::vector<Side> sides;
        while (!near.empty()) {
            const Near seed = near[0];
            Side       s;
            side.clear();
            std::erase_if(near, [&](const Near& n) {
                if (ask.darker && n.piece != seed.piece && Apart(bvh, placement.raised[seed.piece], placement.raised[n.piece])) return false;
                side.push_back(n);
                return true;
            });
            s.here = !seed.dx && !seed.dy;
            if (s.here) std::erase_if(side, [](const Near& n) { return n.dx || n.dy; });
            float sum = 0.0f;
            for (const Near& n : side) {
                const float d = static_cast<float>(n.dx * n.dx + n.dy * n.dy), w = s.here ? static_cast<float>(placement.texels.ranges[n.piece].count) : 1.0f / (d * d);
                Add(s.value, answers[n.piece], w), s.open += w * placement.open[n.piece], sum += w;
                if (s.here)
                    for (uint32_t p = placement.texels.ranges[n.piece].first; p < placement.texels.ranges[n.piece].first + placement.texels.ranges[n.piece].count; ++p) s.normal += placement.texels.places[p].normal;
                else
                    s.normal += placement.anchor[n.piece].normal;
            }
            Arriving value;
            Add(value, s.value, 1.0f / sum);
            s.value = value, s.open /= sum;
            s.weight = s.here ? 0.0f : 1.0f / static_cast<float>(seed.dx * seed.dx + seed.dy * seed.dy);
            sides.push_back(s);
        }
        const float most = ask.seen * std::max_element(sides.begin(), sides.end(), [](const Side& a, const Side& b) { return a.open < b.open; })->open;
        const bool  had  = sides[0].here;
        if (ask.darker) std::erase_if(sides, [&](const Side& s) { return s.open < most; });
        // The texel's own answer, or the mean of what is beside it.
        Arriving& to = map.texels[at];
        if (sides[0].here) {
            to = sides[0].value, normals[at] = sides[0].normal;
        } else {
            float sum = 0.0f;
            for (const Side& s : sides) sum += s.weight;
            for (const Side& s : sides) Add(to, s.value, s.weight / sum), normals[at] += s.normal;
        }
        map.filled[at] = sides[0].here ? 1 : 2;
        given[at]      = had && !sides[0].here;
        if (!ask.darker || sides.size() < 2) return;
        const vec3 before = to.light;
        for (const Side& s : sides) Darker(to, s.value, ask.leak);
        dark[at] = to.light != before;
    });
    std::vector<uint8_t> empty(size, 0);
    for (size_t at = 0; at < size; ++at) empty[at] = placement.owner[at] >= 0 && !map.filled[at];
    // Whatever is left, with nothing traced in reach: ring after ring.
    for (bool more = true; more;) {
        more = false;
        const std::vector<uint8_t> before = map.filled;
        for (size_t at = 0; at < size; ++at) {
            if (!empty[at] || before[at]) continue;
            const int x = static_cast<int>(at % width), y = static_cast<int>(at / width);
            Arriving  mean;
            vec3      n(0.0f);
            int       found = 0;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    const size_t beside = static_cast<size_t>(y + dy) * width + x + dx;
                    if (x + dx < 0 || y + dy < 0 || x + dx >= width || y + dy >= height || !before[beside] || placement.owner[beside] != placement.owner[at]) continue;
                    Add(mean, map.texels[beside], 1.0f), n += normals[beside], ++found;
                }
            if (!found) continue;
            Add(map.texels[at], mean, 1.0f / static_cast<float>(found));
            normals[at]    = n;
            map.filled[at] = 2;
            more           = true;
        }
    }
    // A chart with no answer at all (wholly inside something) stays dark, but it is there to be read.
    for (size_t at = 0; at < size; ++at) {
        if (placement.owner[at] >= 0 && !map.filled[at]) map.filled[at] = 2;
        sum.traced += map.filled[at] == 1, sum.copied += map.filled[at] == 2;
        if (glm::length(normals[at]) > 0.0f) normals[at] = glm::normalize(normals[at]);
    }
    sum.darkened = static_cast<size_t>(std::count(dark.begin(), dark.end(), uint8_t{1}));
    sum.given    = static_cast<size_t>(std::count(given.begin(), given.end(), uint8_t{1}));
    if (locked) *locked = std::move(dark);
    if (normal) *normal = std::move(normals);
    if (count) *count = sum;
    return map;
}

namespace {

struct Edge {
    dvec3    p[2], n[2];
    vec2     uv[2];
    dvec3    inwards;  // along the triangle, off the edge
    dvec3    face;
    uint32_t mesh = 0, triangle = 0;
    int      corner = 0, chart = 0;
};

using Cell = std::array<int, 3>;
struct CellHash {
    size_t operator()(const Cell& c) const {
        return static_cast<size_t>(c[0]) * 73856093u ^ static_cast<size_t>(c[1]) * 19349663u ^ static_cast<size_t>(c[2]) * 83492791u;
    }
};

}  // namespace

std::vector<SeamPoint> FindSeams(const Scene& scene, const Unwrap& unwrap, const Bvh& bvh, const Placement& placement, Filter filter) {
    const auto        charts = ChartsOf(unwrap);
    const double      texel  = 1.0 / unwrap.texelsPerMetre;
    std::vector<Edge> edges;
    for (uint32_t m = 0; m < unwrap.meshes.size(); ++m) {
        const auto& index = unwrap.meshes[m].index;
        const Mesh& mesh  = scene.meshes[m];
        if (unwrap.meshes[m].byVertex) continue;
        // An edge of a chart belongs to one triangle of it.
        std::map<std::pair<uint32_t, uint32_t>, int> times;
        const auto                                   key = [&](size_t i, size_t k) { return std::minmax(index[i + k], index[i + (k + 1) % 3]); };
        for (size_t i = 0; i + 2 < index.size(); i += 3)
            for (size_t k = 0; k < 3; ++k) ++times[key(i, k)];
        for (size_t i = 0; i + 2 < index.size(); i += 3)
            for (size_t k = 0; k < 3; ++k) {
                if (times[key(i, k)] != 1) continue;
                Edge e{.mesh = m, .triangle = static_cast<uint32_t>(i / 3), .corner = static_cast<int>(k), .chart = charts[m][i / 3]};
                for (int end = 0; end < 2; ++end) {
                    const size_t c = i + (k + end) % 3;
                    e.p[end]       = mesh.position[mesh.index[c]];
                    e.n[end]       = mesh.normal[mesh.index[c]];
                    e.uv[end]      = unwrap.meshes[m].uv[index[c]];
                }
                const dvec3 side = e.p[1] - e.p[0], rest = dvec3(mesh.position[mesh.index[i + (k + 2) % 3]]) - e.p[0], n = glm::cross(side, rest);
                if (!(glm::length(n) > 0.0)) continue;
                e.face    = glm::normalize(n);
                e.inwards = glm::normalize(glm::cross(e.face, side));
                edges.push_back(e);
            }
    }
    const double                                        cell = std::max(0.5, 4.0 * texel);
    std::unordered_map<Cell, std::vector<int>, CellHash> grid;
    const auto                                          cellOf = [&](const dvec3& p) { return Cell{static_cast<int>(std::floor(p.x / cell)), static_cast<int>(std::floor(p.y / cell)), static_cast<int>(std::floor(p.z / cell))}; };
    for (int i = 0; i < static_cast<int>(edges.size()); ++i) {
        const Edge& e    = edges[i];
        const int   last = static_cast<int>(std::ceil(glm::distance(e.p[0], e.p[1]) / (0.5 * cell)));
        std::vector<Cell> in;
        for (int s = 0; s <= last; ++s)
            for (int corner = 0; corner < 8; ++corner) {
                const Cell c = cellOf(glm::mix(e.p[0], e.p[1], last ? double(s) / last : 0.0) + 0.3 * cell * dvec3(corner & 1 ? 1 : -1, corner & 2 ? 1 : -1, corner & 4 ? 1 : -1));
                if (std::find(in.begin(), in.end(), c) == in.end()) in.push_back(c);
            }
        for (const Cell& c : in) grid[c].push_back(i);
    }
    // What is read at a place in the map has to be mostly traced, and its own texel on the same side of
    // things as the place: under a floor the texels hold what was copied from above it.
    std::vector<int> first(static_cast<size_t>(unwrap.width) * unwrap.height, -1);
    for (int i = static_cast<int>(placement.chart.size()) - 1; i >= 0; --i) first[static_cast<size_t>(placement.texels.y[i]) * unwrap.width + placement.texels.x[i]] = i;
    const auto mostlyTraced = [&](const vec2& uv) {
        const Taps taps   = TapsAt(uv, unwrap.width, unwrap.height, filter);
        float      traced = 0.0f;
        for (int k = 0; k < taps.count; ++k)
            if (first[static_cast<size_t>(taps.y[k]) * unwrap.width + taps.x[k]] >= 0) traced += taps.weight[k];
        return traced >= 0.6f;
    };
    const auto own = [&](const vec2& uv, const dvec3& from) {
        const int x = static_cast<int>(uv.x * unwrap.width), y = static_cast<int>(uv.y * unwrap.height);
        for (int i = first[static_cast<size_t>(y) * unwrap.width + x]; i >= 0 && i < static_cast<int>(placement.chart.size()) && placement.texels.x[i] == x && placement.texels.y[i] == y; ++i)
            if (!Apart(bvh, from, placement.raised[i])) return true;
        return false;
    };
    std::vector<std::vector<SeamPoint>> of(edges.size());  // by edge, so that their order is always the same
    Parallel(edges.size(), [&](size_t which) {
        const int    i    = static_cast<int>(which);
        const Edge&  e    = edges[i];
        const double far  = glm::distance(e.p[0], e.p[1]);
        const double small = 1.0 / unwrap.Density(e.mesh);
        const int    many = std::max(1, static_cast<int>(std::ceil(far / (0.5 * small))));
        for (int s = 0; s < many; ++s) {
            const double t     = (s + 0.5) / many;
            const dvec3  at    = glm::mix(e.p[0], e.p[1], t), n = glm::normalize(glm::mix(e.n[0], e.n[1], t));
            const double close = 4.0 * OffsetsAt(vec3(at)).clear;
            const auto   found = grid.find(cellOf(at));
            if (found == grid.end()) continue;
            const vec2 uv = glm::mix(e.uv[0], e.uv[1], static_cast<float>(t));
            if (!mostlyTraced(uv)) continue;
            const auto inner = [&](const Edge& edge) {
                return Raised(bvh, Place{vec3(at + edge.inwards * (0.25 / unwrap.Density(edge.mesh)) + edge.face * OffsetsAt(vec3(at)).lift), vec3(edge.face), vec3(edge.face)}, unwrap.Density(edge.mesh));
            };
            // What is the same whoever is across: asked once, when someone is.
            bool  asked = false, open = false;
            dvec3 inMine(0.0);
            for (int j : found->second) {
                const Edge& o = edges[j];
                // Each pair once, at the steps of its smaller texels.
                const float mine = unwrap.Density(e.mesh), its = unwrap.Density(o.mesh);
                if (o.chart == e.chart || its > mine || (its == mine && j <= i)) continue;
                const dvec3  along = o.p[1] - o.p[0];
                const double where = glm::dot(at - o.p[0], along) / glm::dot(along, along);
                if (where < -1e-6 || where > 1.0 + 1e-6 || glm::distance(o.p[0] + where * along, at) > close) continue;
                if (glm::dot(glm::normalize(glm::mix(o.n[0], o.n[1], where)), n) < 0.999) continue;
                const SeamPoint seam{uv, glm::mix(o.uv[0], o.uv[1], static_cast<float>(std::clamp(where, 0.0, 1.0))), vec3(at)};
                if (glm::dot(e.inwards, o.inwards) > 0.5 || !mostlyTraced(seam.b)) continue;
                if (!asked) {
                    // Nothing may stand on the seam, nor the seam be inside something.
                    const double inside = 1e-3 * small / far;
                    SurfacePoint on{e.mesh, e.triangle};
                    const double w[3] = {(1.0 - t) * (1.0 - inside), t * (1.0 - inside), inside};
                    on.u = static_cast<float>(w[(4 - e.corner) % 3]), on.v = static_cast<float>(w[(5 - e.corner) % 3]);
                    Place place;
                    asked = true, open = PlaceAt(scene, bvh, on, {.rounded = false}, place);
                    if (open) inMine = inner(e), open = own(uv, inMine);
                }
                if (!open) break;
                const dvec3 inIts = inner(o);
                if (!Apart(bvh, inMine, inIts) && own(seam.b, inIts)) of[i].push_back(seam);
            }
        }
    }, 16);
    std::vector<SeamPoint> seams;
    for (const auto& list : of) seams.insert(seams.end(), list.begin(), list.end());
    return seams;
}

SettleReport Settle(const Placement& placement, std::span<const Arriving> answers, std::vector<SeamPoint> seams, Filter filter, Lightmap& map, const std::vector<uint8_t>& locked,
                    const SettleAsk& ask) {
    // Dark against lit is no matter of where the texels fall: something stands there after all, and
    // pulling would carry light into the dark.
    constexpr float kDarkSide = 0.02f;
    SettleReport report;
    report.dark = std::erase_if(seams, [&](const SeamPoint& s) {
        const vec3  a = ReadLight(map, s.a, filter), b = ReadLight(map, s.b, filter);
        const float one = a.x + a.y + a.z, other = b.x + b.y + b.z;
        return std::min(one, other) < kDarkSide * std::max(one, other);
    });
    report.seams = seams.size();
    // One row an equation: what the filter reads somewhere should be this much.
    struct Term {
        int   texel;
        float weight;
    };
    struct Row {
        std::vector<Term> terms;
        int               piece = -1;  // whose answer it should read; -1: a seam, whose two sides should differ by nothing
        float             pull  = 1.0f;
    };
    const auto read = [&](Row& row, const vec2& uv, float weight) {
        const Taps taps = TapsAt(uv, map.width, map.height, filter);
        for (int k = 0; k < taps.count; ++k) {
            if (taps.weight[k] <= 0.0f) continue;
            const int  at    = taps.y[k] * map.width + taps.x[k];
            const auto found = std::find_if(row.terms.begin(), row.terms.end(), [&](const Term& t) { return t.texel == at; });
            if (found == row.terms.end())
                row.terms.push_back({at, weight * taps.weight[k]});
            else
                found->weight += weight * taps.weight[k];
        }
    };
    const auto&      texels = placement.texels;
    const size_t     fits   = ask.fit ? texels.ranges.size() : 0;
    std::vector<Row> rows(fits + seams.size());
    Parallel(rows.size(), [&](size_t i) {
        Row& row = rows[i];
        if (i >= fits) {
            read(row, seams[i - fits].a, 1.0f), read(row, seams[i - fits].b, -1.0f);
            row.pull = ask.pull;
            return;
        }
        const size_t at    = static_cast<size_t>(texels.y[i]) * map.width + texels.x[i];
        const Range& range = texels.ranges[i];
        // Only where the texel holds this very answer.
        if (map.filled[at] != 1 || locked[at] || map.texels[at].light != answers[i].light) return;
        for (uint32_t p = range.first; p < range.first + range.count; ++p) read(row, placement.uv[p], 1.0f / static_cast<float>(range.count));
        row.piece = static_cast<int>(i);
    });

    double mean = 0.0;
    size_t lit  = 0;
    for (size_t i = 0; i < map.texels.size(); ++i)
        if (map.filled[i] == 1) mean += Luminance(map.texels[i].light), ++lit;
    const float floor = static_cast<float>(0.01 * mean / std::max<size_t>(lit, 1));
    const auto  apart = [&](double& average, double& worst) {
        if (seams.empty()) return;
        std::vector<double> off;
        for (const SeamPoint& s : seams) {
            const float a = Luminance(ReadLight(map, s.a, filter)), b = Luminance(ReadLight(map, s.b, filter));
            off.push_back(std::abs(a - b) / std::max({a, b, floor, 1e-30f}));
            average += off.back() / static_cast<double>(seams.size());
        }
        std::nth_element(off.begin(), off.begin() + off.size() * 95 / 100, off.end());
        worst = off[off.size() * 95 / 100];
    };
    apart(report.meanBefore, report.worstBefore);

    // What each texel may become: no brighter nor darker than its neighbours were traced. A texel off
    // the surface may go as far past them as they are apart. Across a seam the neighbours are those of
    // both sides.
    const size_t      size = map.texels.size();
    std::vector<vec3> low(size, vec3(0.0f)), high(size, vec3(1e30f));
    if (ask.limit) {
        Parallel(size, [&](size_t at) {
            if (!map.filled[at]) return;
            const int x = static_cast<int>(at % map.width), y = static_cast<int>(at / map.width);
            low[at] = high[at] = map.texels[at].light;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    if (x + dx < 0 || y + dy < 0 || x + dx >= map.width || y + dy >= map.height) continue;
                    const size_t beside = static_cast<size_t>(y + dy) * map.width + x + dx;
                    if (!map.filled[beside] || placement.owner[beside] != placement.owner[at]) continue;
                    low[at] = glm::min(low[at], map.texels[beside].light), high[at] = glm::max(high[at], map.texels[beside].light);
                }
            const vec3 more = map.filled[at] == 2 ? high[at] - low[at] : vec3(0.0f);
            low[at] = glm::max(low[at] - more, vec3(0.0f)), high[at] += more;
        });
        for (size_t i = fits; i < rows.size(); ++i) {
            vec3 least(1e30f), most(0.0f);
            for (const Term& t : rows[i].terms) least = glm::min(least, map.texels[t.texel].light), most = glm::max(most, map.texels[t.texel].light);
            // The cubic footprint can straddle an occluder even when both seam samples are lit.
            // Apply the same dark-side test to the local support before relaxing its bounds.
            for (const Term& t : rows[i].terms) {
                if (Luminance(high[t.texel]) < kDarkSide * Luminance(most)) continue;
                low[t.texel] = glm::min(low[t.texel], least);
                high[t.texel] = glm::max(high[t.texel], most);
            }
        }
    }

    LeastSquares      squares;
    std::vector<int>  number(size, -1), at;  // only the texels that are there
    for (size_t i = 0; i < size; ++i)
        if (map.filled[i]) number[i] = static_cast<int>(at.size()), at.push_back(static_cast<int>(i));
    const auto pack = [](const Arriving& a, float weight) {
        LeastSquares::Numbers n{};
        for (int c = 0; c < kNumbers; ++c) n[c] = weight * Number(a, c);
        return n;
    };
    size_t terms = 0, used = 0;
    for (const Row& row : rows) terms += row.terms.size(), used += !row.terms.empty();
    squares.terms.reserve(terms), squares.start.reserve(used + 1), squares.right.reserve(used);
    for (Row& row : rows) {
        if (row.terms.empty()) continue;
        const float weight = std::sqrt(row.pull);
        for (const Term& t : row.terms)
            if (number[t.texel] >= 0) squares.terms.push_back({static_cast<uint32_t>(number[t.texel]), weight * t.weight});
        squares.start.push_back(static_cast<uint32_t>(squares.terms.size()));
        squares.right.push_back(row.piece >= 0 ? pack(answers[row.piece], weight) : LeastSquares::Numbers{});
        Drop(row.terms);
    }
    Drop(rows);
    squares.x.resize(at.size()), squares.keep.resize(at.size()), squares.held.resize(at.size()), squares.low.resize(at.size()), squares.high.resize(at.size());
    Parallel(at.size(), [&](size_t k) {
        const size_t i  = static_cast<size_t>(at[k]);
        squares.x[k]    = pack(map.texels[i], 1.0f);
        squares.keep[k] = map.filled[i] == 1 ? (ask.fit ? ask.keep : 1.0f) : ask.copied;
        squares.held[k] = locked[i];
        squares.low[k] = low[i], squares.high[k] = high[i];
    });
    report.solve = Solve(squares, ask.passes, ask.enough, ask.rounds);
    Parallel(at.size(), [&](size_t k) {
        const size_t i = static_cast<size_t>(at[k]);
        if (locked[i]) return;
        for (int c = 0; c < kNumbers; ++c) Number(map.texels[i], c) = squares.x[k][c];
        map.texels[i].light = glm::max(map.texels[i].light, vec3(0.0f));
    });
    apart(report.meanAfter, report.worstAfter);
    return report;
}

}  // namespace se::bake
