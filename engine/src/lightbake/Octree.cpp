#include "engine/lightbake/Octree.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <mutex>
#include <tuple>

#include "engine/lightbake/Parallel.h"

namespace se::bake {

using glm::dvec3;
using glm::ivec3;

namespace {

// No wall stands at such a place: a surface that lies in a cell's side would be cut to dust.
constexpr dvec3 kOrigin(0.01371, 0.01613, 0.01847);
// Numbers of cells start here and not at 0: every two places have a cell in common if it is large enough.
constexpr int    kMiddle = 349525;
constexpr double kClose  = 1e-4;  // a corner nearer than this to a cell's side is on it

uint64_t KeyOf(int side, const ivec3& cell) {
    return static_cast<uint64_t>(side) << 61 | static_cast<uint64_t>(cell.x) << 40 | static_cast<uint64_t>(cell.y) << 20 | static_cast<uint64_t>(cell.z);
}

// The side of a cell: an axis, and a number of finest cells.
struct Wall {
    int  axis = 0, number = 0;
    auto operator<=>(const Wall&) const = default;
};

// Who a corner is, the same for every piece and every triangle that has it: a vertex of the mesh; an
// edge of the mesh where a wall crosses it; a triangle where two walls cross; the middle of a piece.
using Name = std::array<int, 6>;

struct Corner {
    dvec3 at;
    vec3  normal;
    vec2  uv;
    Name  name;
    // What the edge from here to the next corner lies on: an edge of the triangle, or a wall.
    int  edge = 0;  // -1: a wall
    Wall wall;
};
using Polygon = std::vector<Corner>;

struct Piece {
    Polygon polygon;
    int     level = 0;
};

using EdgeName = std::array<float, 6>;  // its two ends: the same edge may have other vertices in another mesh

struct Cutter {
    const Mesh&   mesh;
    const Octree& tree;
    uint32_t      triangle;
    int           side = 0;
    uint32_t      v[3];
    dvec3         p[3], n;

    Cutter(const Mesh& m, const Octree& t, uint32_t which) : mesh(m), tree(t), triangle(which) {
        for (int k = 0; k < 3; ++k) v[k] = m.index[which * 3 + k], p[k] = m.position[v[k]];
        n    = glm::cross(p[1] - p[0], p[2] - p[0]);
        side = SideOf(n);
    }

    // The ends of an edge, in an order that does not depend on the triangle.
    std::pair<int, int> Ends(int edge) const {
        const int  a = edge, b = (edge + 1) % 3;
        const vec3 x = mesh.position[v[a]], y = mesh.position[v[b]];
        return std::tie(x.x, x.y, x.z, v[a]) < std::tie(y.x, y.y, y.z, v[b]) ? std::pair(a, b) : std::pair(b, a);
    }
    EdgeName NameOf(int edge) const {
        const auto [a, b] = Ends(edge);
        const vec3 x = mesh.position[v[a]], y = mesh.position[v[b]];
        return {x.x, x.y, x.z, y.x, y.y, y.z};
    }

    Polygon Whole() const {
        Polygon all;
        for (int k = 0; k < 3; ++k) all.push_back({p[k], mesh.normal[v[k]], mesh.uv[v[k]], {0, static_cast<int>(v[k])}, k, {}});
        return all;
    }

    Corner OnEdge(int edge, const Wall& wall) const {
        const auto [a, b]    = Ends(edge);
        const double at      = tree.Plane(wall.axis, wall.number), t = (at - p[a][wall.axis]) / (p[b][wall.axis] - p[a][wall.axis]);
        Corner       c       = Mixed(glm::mix(p[a], p[b], t), a == 0 ? 1.0 - t : b == 0 ? t : 0.0, a == 1 ? 1.0 - t : b == 1 ? t : 0.0, a == 2 ? 1.0 - t : b == 2 ? t : 0.0);
        c.at[wall.axis]      = at;
        c.name               = {1, static_cast<int>(v[a]), static_cast<int>(v[b]), wall.axis, wall.number};
        return c;
    }
    Corner OnWalls(Wall one, Wall other) const {
        if (other < one) std::swap(one, other);
        const int third = 3 - one.axis - other.axis;
        dvec3     at;
        at[one.axis] = tree.Plane(one.axis, one.number), at[other.axis] = tree.Plane(other.axis, other.number);
        at[third]    = p[0][third] - (n[one.axis] * (at[one.axis] - p[0][one.axis]) + n[other.axis] * (at[other.axis] - p[0][other.axis])) / n[third];
        const double whole = glm::dot(n, n), w1 = glm::dot(n, glm::cross(at - p[0], p[2] - p[0])) / whole, w2 = glm::dot(n, glm::cross(p[1] - p[0], at - p[0])) / whole;
        Corner       c = Mixed(at, 1.0 - w1 - w2, w1, w2);
        c.name         = {2, static_cast<int>(triangle), one.axis, one.number, other.axis, other.number};
        return c;
    }
    Corner Mixed(const dvec3& at, double w0, double w1, double w2) const {
        Corner     c{.at = at, .normal = {}, .uv = {}, .name = {}};
        const auto mix = [&](const auto& list) { return list[v[0]] * static_cast<float>(w0) + list[v[1]] * static_cast<float>(w1) + list[v[2]] * static_cast<float>(w2); };
        c.normal = mix(mesh.normal), c.uv = mix(mesh.uv);
        if (glm::length(c.normal) > 0.0f) c.normal = glm::normalize(c.normal);
        return c;
    }
    Corner On(const Corner& from, const Wall& wall) const {
        return from.edge >= 0 ? OnEdge(from.edge, wall) : OnWalls(from.wall, wall);
    }

    void Halve(const Polygon& whole, const Wall& wall, Polygon& below, Polygon& above) const {
        const double     at = tree.Plane(wall.axis, wall.number);
        std::vector<int> is;
        bool             low = false, high = false;
        for (const Corner& c : whole) {
            const double off = c.at[wall.axis] - at;
            is.push_back(std::abs(off) < kClose ? 0 : off < 0.0 ? -1 : 1);
            low |= is.back() < 0, high |= is.back() > 0;
        }
        if (!high) return void(below = whole);
        if (!low) return void(above = whole);
        for (size_t i = 0; i < whole.size(); ++i) {
            const int  now = is[i], next = is[(i + 1) % whole.size()];
            const auto put = [&](Polygon& to, Corner c, bool along) {
                if (along) c.edge = -1, c.wall = wall;
                to.push_back(c);
            };
            if (now <= 0) put(below, whole[i], now == 0 && next > 0);
            if (now >= 0) put(above, whole[i], now == 0 && next < 0);
            if (now * next >= 0) continue;
            Corner cross = On(whole[i], wall);
            cross.edge = whole[i].edge, cross.wall = whole[i].wall;
            put(below, cross, now < 0), put(above, cross, now > 0);
        }
    }

    // A cell and what of the triangle is in it. Where all of it gets the same level it stays in one piece.
    std::vector<Piece> Divide(const Polygon& polygon, int level, const ivec3& cell) const {
        if (level >= 0 && !tree.Halved(side, level, cell)) return {{polygon, level}};
        const int                              deep = tree.Finest() - level;  // the cell is 2^deep finest ones wide
        std::vector<std::pair<Polygon, ivec3>> parts{{polygon, cell * 2}};
        for (int axis = 0; axis < 3; ++axis) {
            const Wall middle{axis, (2 * cell[axis] + 1) << (deep - 1)};
            for (size_t i = 0, many = parts.size(); i < many; ++i) {
                Polygon below, above;
                Halve(parts[i].first, middle, below, above);
                ivec3 beside = parts[i].second;
                ++beside[axis];
                if (below.size() < 3) {
                    if (above.size() >= 3) parts[i] = {std::move(above), beside};
                    continue;
                }
                parts[i].first = std::move(below);
                if (above.size() >= 3) parts.emplace_back(std::move(above), beside);
            }
        }
        std::vector<Piece> all;
        for (const auto& [part, in] : parts)
            for (Piece& piece : Divide(part, level + 1, in)) all.push_back(std::move(piece));
        if (std::all_of(all.begin(), all.end(), [&](const Piece& piece) { return piece.level == all[0].level; })) return {{polygon, all[0].level}};
        return all;
    }

    std::vector<Piece> Pieces() const {
        if (!(glm::length(n) > 0.0)) return {{Whole(), 0}};
        const dvec3  middle  = (p[0] + p[1] + p[2]) / 3.0;
        const int    here    = tree.LevelAt(middle, side);
        const double longest = std::max({glm::length(p[1] - p[0]), glm::length(p[2] - p[1]), glm::length(p[0] - p[2])});
        if (longest <= 0.5 * (tree.Plane(0, 1 << (tree.Finest() - here)) - tree.Plane(0, 0))) return {{Whole(), here}};
        const ivec3 low = tree.Number(glm::min(p[0], glm::min(p[1], p[2]))), high = tree.Number(glm::max(p[0], glm::max(p[1], p[2])));
        int         level = 0;
        while ((low >> (tree.Finest() - level)) != (high >> (tree.Finest() - level))) --level;
        return Divide(Whole(), level, low >> (tree.Finest() - level));
    }
};

}  // namespace

Octree::Octree(double cell, int finest) : unit_(cell / (1 << finest)), finest_(finest), halved_(static_cast<size_t>(finest)) {}

ivec3 Octree::Number(const dvec3& at) const {
    return ivec3(glm::floor((at - kOrigin) / unit_)) + kMiddle;
}

double Octree::Plane(int axis, int number) const {
    return kOrigin[axis] + (number - kMiddle) * unit_;
}

void Octree::Ask(const dvec3& at, int side, int level) {
    const ivec3 number = Number(at);
    for (int l = 0; l < level; ++l) halved_[l].insert(KeyOf(side, number >> (finest_ - l)));
}

void Octree::Balance() {
    for (int l = finest_ - 1; l > 0; --l)
        for (const uint64_t key : halved_[l]) {
            const ivec3 cell(static_cast<int>(key >> 40 & 0x1fffff), static_cast<int>(key >> 20 & 0xfffff), static_cast<int>(key & 0xfffff));
            for (int i = 0; i < 27; ++i) halved_[l - 1].insert(KeyOf(static_cast<int>(key >> 61), (cell + ivec3(i % 3, i / 3 % 3, i / 9) - 1) >> 1));
        }
}

bool Octree::Halved(int side, int level, const ivec3& cell) const {
    return level < finest_ && halved_[level].contains(KeyOf(side, cell));
}

int Octree::LevelAt(const dvec3& at, int side) const {
    const ivec3 number = Number(at);
    int         level  = 0;
    while (Halved(side, level, number >> (finest_ - level))) ++level;
    return level;
}

size_t Octree::Cells() const {
    size_t all = 0;
    for (const auto& level : halved_) all += 8 * level.size();
    return all;
}

int SideOf(const dvec3& face) {
    const dvec3 a    = glm::abs(face);
    const int   axis = a.x >= a.y && a.x >= a.z ? 0 : a.y >= a.z ? 1 : 2;
    return 2 * axis + (face[axis] < 0.0);
}

Scene CutByLevels(const Scene& scene, const AskNear& near, const AskGlimpse& glimpse, float texelsPerMetre, const LevelAsk& ask, const std::vector<uint8_t>& byVertex, std::vector<float>& density, LevelCount* count) {
    LevelCount sum;
    sum.area.assign(static_cast<size_t>(ask.finest) + 1, 0.0);
    density.assign(scene.meshes.size(), texelsPerMetre);
    const auto inMap = [&](size_t m) { return m >= byVertex.size() || !byVertex[m]; };

    // Points all over the surfaces, a few across the smallest cell.
    const double       texel = 1.0 / texelsPerMetre;
    Octree             tree(ask.leaf * texel, ask.finest);
    const double       apart = ask.leaf * texel / (1 << ask.finest) / 4.0;
    std::vector<Place> places;
    for (size_t m = 0; m < scene.meshes.size(); ++m) {
        const Mesh& mesh = scene.meshes[m];
        for (size_t i = 0; i + 2 < mesh.index.size() && inMap(m); i += 3) {
            const dvec3  a = mesh.position[mesh.index[i]], ab = dvec3(mesh.position[mesh.index[i + 1]]) - a, ac = dvec3(mesh.position[mesh.index[i + 2]]) - a, n = glm::cross(ab, ac);
            const double twice = glm::length(n);
            if (!(twice > 0.0)) continue;
            const int many = static_cast<int>(std::ceil(0.5 * twice / (apart * apart)));
            for (int k = 0; k < many; ++k) {
                double u = std::fmod(1.0 / 3.0 + k * 0.7548776662466927, 1.0), v = std::fmod(1.0 / 3.0 + k * 0.5698402909980532, 1.0);
                if (u + v > 1.0) u = 1.0 - u, v = 1.0 - v;
                places.push_back({vec3(a + u * ab + v * ac), vec3(n / twice), vec3(n / twice)});
            }
        }
    }
    const std::vector<Nearness> found = near(places);
    for (size_t i = 0; i < places.size(); ++i) {
        const Nearness& is = found[i];
        if (is.open < ask.gap || is.inside > 0.98f) continue;
        const double finer = std::log2(std::max(texel * ask.part * is.perMetre, 1e-9));
        tree.Ask(places[i].at, SideOf(places[i].face), std::clamp(static_cast<int>(std::ceil(finer)), 0, ask.finest));
    }
    if (glimpse) {
        // In each of the smallest cells the plane that fits the light best: its slope, less what the
        // light's noise alone would give it.
        const std::vector<float>                        light = glimpse(places);
        std::vector<std::pair<uint64_t, uint32_t>>      order(places.size());
        double                                          room = 0.0;
        for (uint32_t i = 0; i < places.size(); ++i) order[i] = {KeyOf(SideOf(places[i].face), tree.Number(places[i].at)), i}, room += light[i] / double(places.size());
        std::sort(order.begin(), order.end());
        for (size_t first = 0, last; first < order.size(); first = last) {
            for (last = first; last < order.size() && order[last].first == order[first].first;) ++last;
            const int    many = static_cast<int>(last - first), side = SideOf(places[order[first].second].face), axis = side / 2, one = (axis + 1) % 3, other = (axis + 2) % 3;
            if (many < 6) continue;
            double l = 0.0, x = 0.0, y = 0.0, xx = 0.0, yy = 0.0, xy = 0.0, lx = 0.0, ly = 0.0, ll = 0.0;
            for (size_t i = first; i < last; ++i) {
                const Place& p = places[order[i].second];
                l += light[order[i].second] / many, x += p.at[one] / double(many), y += p.at[other] / double(many);
            }
            for (size_t i = first; i < last; ++i) {
                const Place& p = places[order[i].second];
                const double dl = light[order[i].second] - l, dx = p.at[one] - x, dy = p.at[other] - y;
                xx += dx * dx, yy += dy * dy, xy += dx * dy, lx += dl * dx, ly += dl * dy, ll += dl * dl;
            }
            const double whole = xx * yy - xy * xy;
            if (!(whole > 1e-6 * (xx + yy) * (xx + yy))) continue;  // all in a line
            const double sx = (lx * yy - ly * xy) / whole, sy = (ly * xx - lx * xy) / whole;
            const double noise = std::max(0.0, ll - sx * lx - sy * ly) / (many - 3) * (xx + yy) / whole;  // variance of the slope
            const double slope = std::sqrt(sx * sx + sy * sy);
            if (slope * slope < 9.0 * noise) continue;
            const double most  = ask.change * std::max(l, 0.01 * room);
            const int    level = std::clamp(static_cast<int>(std::ceil(std::log2(std::max(0.25 * slope * texel / most, 1e-9)))), 0, ask.finest);
            if (level > tree.LevelAt(places[order[first].second].at, side)) ++sum.sloped, tree.Ask(places[order[first].second].at, side, level);
        }
    }
    tree.Balance();
    sum.samples = places.size(), sum.cells = tree.Cells();

    std::vector<std::vector<std::vector<Piece>>> pieces(scene.meshes.size());
    // The corners on each line, for the pieces on its other side: without them a gap could open there.
    std::map<EdgeName, std::vector<Wall>>                          onEdges;
    std::map<std::tuple<size_t, uint32_t, Wall>, std::vector<Corner>> onWalls;
    std::mutex                                                     lock;
    for (size_t m = 0; m < scene.meshes.size(); ++m) {
        const Mesh& mesh = scene.meshes[m];
        if (!inMap(m)) continue;
        pieces[m].resize(mesh.index.size() / 3);
        Parallel(pieces[m].size(), [&](size_t t) {
            const Cutter cutter(mesh, tree, static_cast<uint32_t>(t));
            pieces[m][t] = cutter.Pieces();
            if (pieces[m][t].size() < 2) return;
            const std::scoped_lock hold(lock);
            for (const Piece& piece : pieces[m][t])
                for (size_t i = 0; i < piece.polygon.size(); ++i) {
                    const Corner& c = piece.polygon[i];
                    const Corner& before = piece.polygon[(i + piece.polygon.size() - 1) % piece.polygon.size()];
                    for (const Corner* on : {&c, &before}) {
                        if (on->edge < 0)
                            onWalls[{m, static_cast<uint32_t>(t), on->wall}].push_back(c);
                        else if (c.name[0] == 1)
                            onEdges[cutter.NameOf(on->edge)].push_back({c.name[3], c.name[4]});
                    }
                }
        });
    }
    Parallel(1, [&](size_t) {
        for (auto& [name, walls] : onEdges) std::sort(walls.begin(), walls.end()), walls.erase(std::unique(walls.begin(), walls.end()), walls.end());
    });

    Scene out = scene;
    for (size_t m = 0; m < scene.meshes.size(); ++m) {
        const Mesh& mesh = scene.meshes[m];
        sum.before += static_cast<int>(mesh.index.size() / 3);
        if (!inMap(m)) continue;
        // First the pieces with every corner on their edges.
        std::vector<std::vector<Piece>>& mine = pieces[m];
        std::vector<int>                 used(static_cast<size_t>(ask.finest) + 1, 0);
        Parallel(mine.size(), [&](size_t t) {
            const Cutter cutter(mesh, tree, static_cast<uint32_t>(t));
            for (Piece& piece : mine[t]) {
                Polygon full;
                for (size_t i = 0; i < piece.polygon.size(); ++i) {
                    const Corner &a = piece.polygon[i], &b = piece.polygon[(i + 1) % piece.polygon.size()];
                    full.push_back(a);
                    const dvec3         along = b.at - a.at;
                    const double        whole = glm::dot(along, along);
                    std::vector<Corner> between;
                    const auto          add = [&](const Corner& c) {
                        const double where = glm::dot(c.at - a.at, along);
                        if (c.name != a.name && c.name != b.name && where > 0.0 && where < whole) between.push_back(c);
                    };
                    if (a.edge >= 0) {
                        if (const auto line = onEdges.find(cutter.NameOf(a.edge)); line != onEdges.end())
                            for (const Wall& wall : line->second) add(cutter.OnEdge(a.edge, wall));
                    } else if (const auto line = onWalls.find({m, static_cast<uint32_t>(t), a.wall}); line != onWalls.end()) {
                        for (const Corner& c : line->second) add(c);
                    }
                    std::sort(between.begin(), between.end(), [&](const Corner& x, const Corner& y) { return std::pair(glm::dot(x.at - a.at, along), x.name) < std::pair(glm::dot(y.at - a.at, along), y.name); });
                    between.erase(std::unique(between.begin(), between.end(), [](const Corner& x, const Corner& y) { return x.name == y.name; }), between.end());
                    full.insert(full.end(), between.begin(), between.end());
                }
                piece.polygon = std::move(full);
            }
        });
        bool same = true;
        for (const auto& triangle : mine)
            for (const Piece& piece : triangle) ++used[piece.level], same &= triangle.size() == 1 && piece.polygon.size() == 3;
        const int first = static_cast<int>(std::find_if(used.begin(), used.end(), [](int n) { return n > 0; }) - used.begin());
        if (first > ask.finest) continue;
        const auto areaOf = [&](size_t i) {
            const dvec3 a = mesh.position[mesh.index[i]];
            return 0.5 * glm::length(glm::cross(dvec3(mesh.position[mesh.index[i + 1]]) - a, dvec3(mesh.position[mesh.index[i + 2]]) - a));
        };
        if (same && std::count_if(used.begin(), used.end(), [](int n) { return n > 0; }) == 1) {
            density[m] = texelsPerMetre * static_cast<float>(1 << first);
            for (size_t i = 0; i + 2 < mesh.index.size(); i += 3) sum.area[first] += areaOf(i);
            continue;
        }
        for (int level = first; level <= ask.finest; ++level) {
            if (!used[level]) continue;
            Mesh to{.name = level == first ? mesh.name : mesh.name + " level " + std::to_string(level), .material = mesh.material, .smooth = mesh.smooth, .source = mesh.source};
            std::map<Name, uint32_t> numbers;
            const auto               number = [&](const Corner& c) {
                const auto [at, fresh] = numbers.try_emplace(c.name, static_cast<uint32_t>(to.position.size()));
                if (fresh) to.position.push_back(vec3(c.at)), to.normal.push_back(c.normal), to.uv.push_back(c.uv);
                return at->second;
            };
            const auto put = [&](const Corner& a, const Corner& b, const Corner& c) {
                for (const Corner* one : {&a, &b, &c}) to.index.push_back(number(*one));
                sum.area[level] += 0.5 * glm::length(glm::cross(b.at - a.at, c.at - a.at));
            };
            int middles = 0;
            for (uint32_t t = 0; t < mine.size(); ++t)
                for (const Piece& piece : mine[t]) {
                    if (piece.level != level) continue;
                    const Polygon& at = piece.polygon;
                    if (at.size() == 3) {
                        put(at[0], at[1], at[2]);
                        continue;
                    }
                    // A fan from the corner whose thinnest triangle is the thickest; from the middle
                    // where every corner has others in a line with it.
                    const auto thin = [&](size_t from) {
                        double least = 1e30;
                        for (size_t i = 1; i + 1 < at.size(); ++i) {
                            const dvec3  a = at[from].at, b = at[(from + i) % at.size()].at, c = at[(from + i + 1) % at.size()].at;
                            const double longest = std::max({glm::dot(b - a, b - a), glm::dot(c - b, c - b), glm::dot(a - c, a - c)});
                            least = std::min(least, longest > 0.0 ? glm::length(glm::cross(b - a, c - a)) / longest : 0.0);
                        }
                        return least;
                    };
                    size_t best = 0;
                    double much = -1.0;
                    for (size_t from = 0; from < at.size(); ++from)
                        if (const double least = thin(from); least > much) much = least, best = from;
                    if (much > 0.01) {
                        for (size_t i = 1; i + 1 < at.size(); ++i) put(at[best], at[(best + i) % at.size()], at[(best + i + 1) % at.size()]);
                        continue;
                    }
                    dvec3 middle(0.0);
                    for (const Corner& c : at) middle += c.at / double(at.size());
                    // Its normal as the mean of theirs: the triangle may have no area to weigh them by.
                    Corner c{.at = middle, .normal = {}, .uv = {}, .name = {3, middles++}};
                    for (const Corner& one : at) c.normal += one.normal, c.uv += one.uv / static_cast<float>(at.size());
                    c.normal = glm::length(c.normal) > 0.0f ? glm::normalize(c.normal) : at[0].normal;
                    for (size_t i = 0; i < at.size(); ++i) put(c, at[i], at[(i + 1) % at.size()]);
                }
            if (level == first)
                out.meshes[m] = std::move(to), density[m] = texelsPerMetre * static_cast<float>(1 << level);
            else
                out.meshes.push_back(std::move(to)), density.push_back(texelsPerMetre * static_cast<float>(1 << level));
        }
    }
    for (const Mesh& mesh : out.meshes) sum.after += static_cast<int>(mesh.index.size() / 3);
    if (count) *count = sum;
    return out;
}

}  // namespace se::bake
