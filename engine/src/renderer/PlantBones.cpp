#include "engine/renderer/PlantBones.h"

#include <cmath>
#include <functional>
#include <queue>

#include "MeshPieces.h"
#include "engine/core/DiskCache.h"
#include "engine/core/LoadProfile.h"
#include "engine/resources/ModelData.h"

namespace se {

namespace {

constexpr uint32_t kCacheVersion = 4;
constexpr int      kCells        = 160;    // of the grid along the plant's longest side
constexpr float    kStretches    = 14.0f;  // a bone is as long as the plant's height over this
constexpr float    kFoot         = 0.02f;  // of the height: the wood this low stands on the ground
constexpr float kLeast = 0.002f;  // of the plant's surface: a stretch that carries less has no bone
constexpr float kWoodPiece =
    0.05f;  // of the plant's radius: in a part of leaves, a larger piece is wood
constexpr float kWholePiece =
    0.5f;  // of a bone's length: a piece of wood smaller than this moves whole too
constexpr float    kGapCost     = 4.0f;  // a way through the air counts so many times its length
constexpr uint32_t kMostSamples = 4096;  // of a triangle
constexpr uint32_t kNone        = 0xFFFFFFFFu;
constexpr float    kPi          = 3.14159265f;

struct Grower {
    const std::vector<LeafVoxelPart>& parts;
    PlantBones&                       out;

    struct Piece {
        glm::vec3 middle{0.0f};
        float     area = 0.0f;
        bool      wood = false, whole = false;
        uint32_t  cell = kNone;  // of the wood, a leaf's nearest
    };
    struct Cell {
        glm::ivec3 at;
        float      wood = 0.0f, carries = 0.0f;  // surface: its own wood, with its leaves
        float      way     = 1e30f;              // from the foot, along the wood
        uint32_t   from    = kNone;              // the cell before it on that way
        uint32_t   stretch = kNone;
    };
    struct Stretch {
        uint32_t parent = kNone, bone = kNone;
        int      band = 0;
        float    wood = 0.0f, carries = 0.0f;
    };

    pieces::Box                        box;
    float                              cell = 0.0f, length = 0.0f;
    glm::ivec3                         size{0};
    std::vector<uint32_t>              grid;  // a place's cell of wood
    std::vector<Cell>                  cells;
    std::vector<Stretch>               stretches;
    std::vector<std::vector<Piece>>    pieceOf;   // of each part
    std::vector<std::vector<uint32_t>> vertexIn;  // ... a vertex's piece

    glm::ivec3 PlaceOf(const glm::vec3& p) const {
        return glm::clamp(glm::ivec3((p - box.lo) / cell), glm::ivec3(0), size - 1);
    }
    size_t Index(const glm::ivec3& c) const {
        return (static_cast<size_t>(c.z) * size.y + c.y) * size.x + c.x;
    }
    bool Inside(const glm::ivec3& c) const {
        return glm::all(glm::greaterThanEqual(c, glm::ivec3(0))) &&
               glm::all(glm::lessThan(c, size));
    }
    glm::vec3 Middle(const Cell& c) const {
        return box.lo + (glm::vec3(c.at) + 0.5f) * cell;
    }

    template <typename F>
    void Around(const glm::ivec3& at, F&& each) const {
        for (int z = -1; z <= 1; ++z)
            for (int y = -1; y <= 1; ++y)
                for (int x = -1; x <= 1; ++x)
                    if ((x || y || z) && Inside(at + glm::ivec3(x, y, z)))
                        each(at + glm::ivec3(x, y, z));
    }

    void MakeGrid() {
        for (const LeafVoxelPart& p : parts)
            for (uint32_t i : *p.Indices) box.Add((*p.Vertices)[i].Position);
        const glm::vec3 reach = box.hi - box.lo;
        cell                  = std::max(reach.x, std::max(reach.y, reach.z)) / kCells;
        length                = reach.y / kStretches;
        size                  = glm::ivec3(reach / cell) + 1;
        grid.assign(static_cast<size_t>(size.x) * size.y * size.z, kNone);
    }

    void FindPieces() {
        const float large = kWoodPiece * 0.5f * glm::length(box.hi - box.lo);
        for (const LeafVoxelPart& p : parts) {
            const bool             leaves = LeafVoxels::Suits(ClusterInputOf(p));
            std::vector<glm::vec3> at;
            for (const ModelVertex& v : *p.Vertices) at.push_back(v.Position);
            const pieces::Pieces found(at, p.Indices->data(), p.Indices->size() / 3);
            std::vector<Piece>&  mine = pieceOf.emplace_back(found.radius.size());
            for (size_t i = 0; i < mine.size(); ++i)
                mine[i].wood  = !leaves || found.radius[i] > large,
                mine[i].whole = !mine[i].wood || found.radius[i] < kWholePiece * length;
            std::vector<uint32_t>& in = vertexIn.emplace_back(at.size(), kNone);
            for (size_t t = 0; t < found.of.size(); ++t) {
                const uint32_t* c = p.Indices->data() + 3 * t;
                Piece&          k = mine[found.of[t]];
                const float     area =
                    0.5f * glm::length(glm::cross(at[c[1]] - at[c[0]], at[c[2]] - at[c[0]]));
                for (int n = 0; n < 3; ++n) in[c[n]] = found.of[t];
                k.middle += area * (at[c[0]] + at[c[1]] + at[c[2]]) / 3.0f, k.area += area;
                if (k.wood) AddWood(at[c[0]], at[c[1]], at[c[2]], area);
            }
            for (Piece& k : mine) k.middle /= std::max(k.area, 1e-20f);
        }
    }

    uint32_t CellAt(const glm::vec3& p) {
        uint32_t& at = grid[Index(PlaceOf(p))];
        if (at == kNone) {
            at = static_cast<uint32_t>(cells.size());
            cells.push_back({PlaceOf(p)});
        }
        return at;
    }

    void AddWood(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, float area) {
        CellAt(a), CellAt(b), CellAt(c);
        const uint32_t count =
            std::clamp(static_cast<uint32_t>(4.0f * area / (cell * cell)), 1u, kMostSamples);
        for (uint32_t i = 0; i < count; ++i) {
            // (The points of the plastic number's sequence, folded into the triangle: Roberts,
            // 2018.)
            glm::vec2 in =
                glm::fract(glm::vec2(0.5f) + (static_cast<float>(i) + 0.5f) *
                                                 glm::vec2(0.7548776662f, 0.5698402910f));
            if (in.x + in.y > 1.0f) in = 1.0f - in;
            cells[CellAt(a + in.x * (b - a) + in.y * (c - a))].wood +=
                area / static_cast<float>(count);
        }
    }

    // Each leaf hangs from the wood nearest to it, found by growing outwards from all the wood at
    // once.
    void HangLeaves() {
        for (Cell& c : cells) c.carries = c.wood;
        std::vector<uint32_t>   nearest = grid;
        std::vector<glm::ivec3> edge, next;
        for (const Cell& c : cells) edge.push_back(c.at);
        for (; !edge.empty(); edge.swap(next), next.clear())
            for (const glm::ivec3& at : edge)
                Around(at, [&](const glm::ivec3& to) {
                    if (nearest[Index(to)] != kNone) return;
                    nearest[Index(to)] = nearest[Index(at)];
                    next.push_back(to);
                });
        for (std::vector<Piece>& mine : pieceOf)
            for (Piece& k : mine) {
                k.cell = nearest[Index(PlaceOf(k.middle))];
                if (!k.wood) cells[k.cell].carries += k.area;
            }
    }

    using Way   = std::pair<float, uint32_t>;
    using Front = std::priority_queue<Way, std::vector<Way>, std::greater<>>;

    void Walk(Front& front) {
        while (!front.empty()) {
            const auto [way, i] = front.top();
            front.pop();
            if (way > cells[i].way) continue;
            Around(cells[i].at, [&, way = way, i = i](const glm::ivec3& to) {
                const uint32_t j = grid[Index(to)];
                if (j == kNone) return;
                const float there = way + cell * glm::length(glm::vec3(to - cells[i].at));
                if (there < cells[j].way)
                    cells[j].way = there, cells[j].from = i, front.push({there, j});
            });
        }
    }

    // The distances from the foot (Dijkstra, 1959). Wood that touches none of it yet is joined
    // where the gap is smallest.
    void Measure() {
        int low = size.y;
        for (const Cell& c : cells) low = std::min(low, c.at.y);
        Front front;
        for (uint32_t i = 0; i < cells.size(); ++i)
            if (static_cast<float>(cells[i].at.y - low) * cell <= kFoot * (box.hi.y - box.lo.y))
                cells[i].way = 0.0f, front.push({0.0f, i});
        Walk(front);
        while (Bridge(front)) Walk(front);
    }

    bool Bridge(Front& front) {
        std::vector<uint32_t> closest(grid.size(), kNone);
        std::vector<uint32_t> edge, next;
        bool                  left = false;
        for (uint32_t i = 0; i < cells.size(); ++i) {
            if (cells[i].way < 1e30f)
                closest[Index(cells[i].at)] = i,
                edge.push_back(static_cast<uint32_t>(Index(cells[i].at)));
            else
                left = true;
        }
        if (!left) return false;
        for (; !edge.empty() && front.empty(); edge.swap(next), next.clear())
            for (uint32_t e : edge) {
                const int        n = static_cast<int>(e);
                const glm::ivec3 at(n % size.x, n / size.x % size.y, n / size.x / size.y);
                Around(at, [&](const glm::ivec3& to) {
                    const size_t k = Index(to);
                    if (closest[k] != kNone) return;
                    closest[k] = closest[e], next.push_back(static_cast<uint32_t>(k));
                    if (grid[k] == kNone) return;
                    Cell&       c   = cells[grid[k]];
                    const Cell& was = cells[closest[e]];
                    c.way  = was.way + kGapCost * cell * glm::length(glm::vec3(c.at - was.at)),
                    c.from = closest[e];
                    front.push({c.way, grid[k]});
                });
            }
        return !front.empty();
    }

    int Band(const Cell& c) const {
        return static_cast<int>(c.way / length);
    }

    void FindStretches() {
        std::vector<uint32_t> root(cells.size());
        std::iota(root.begin(), root.end(), 0u);
        const auto find = [&](uint32_t v) {
            while (root[v] != v) root[v] = root[root[v]], v = root[v];
            return v;
        };
        const auto join = [&](uint32_t a, uint32_t b) {
            a = find(a), b = find(b), root[std::max(a, b)] = std::min(a, b);
        };
        uint32_t ground = kNone;
        for (uint32_t i = 0; i < cells.size(); ++i) {
            if (Band(cells[i]) == 0) ground == kNone ? void(ground = i) : join(ground, i);
            if (cells[i].from != kNone && Band(cells[cells[i].from]) == Band(cells[i]))
                join(cells[i].from, i);
            Around(cells[i].at, [&](const glm::ivec3& to) {
                const uint32_t j = grid[Index(to)];
                if (j != kNone && Band(cells[j]) == Band(cells[i])) join(i, j);
            });
        }
        std::vector<float> first;  // of a stretch: its nearest cell's distance
        for (uint32_t i = 0; i < cells.size(); ++i) {
            Cell& top = cells[find(i)];
            if (top.stretch == kNone) {
                top.stretch = static_cast<uint32_t>(stretches.size());
                stretches.push_back({kNone, kNone, Band(cells[i])}), first.push_back(1e30f);
            }
            cells[i].stretch = top.stretch;
            stretches[top.stretch].wood += cells[i].wood,
                stretches[top.stretch].carries += cells[i].carries;
        }
        for (const Cell& c : cells)
            if (c.from != kNone && c.way < first[c.stretch])
                first[c.stretch] = c.way, stretches[c.stretch].parent = c.from;
        for (Stretch& s : stretches)
            if (s.parent != kNone) s.parent = s.band == 0 ? kNone : cells[s.parent].stretch;
    }

    // What carries most first: a stretch never carries more than the one it grows from, so that one
    // is there already.
    void ChooseBones() {
        std::vector<uint32_t> order(stretches.size());
        std::iota(order.begin(), order.end(), 0u);
        std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            return stretches[a].band < stretches[b].band;
        });
        for (size_t i = order.size(); i-- > 0;)
            if (const Stretch& s = stretches[order[i]]; s.parent != kNone)
                stretches[s.parent].carries += s.carries;
        std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            return stretches[a].carries > stretches[b].carries;
        });
        const float all = stretches[order[0]].carries;
        for (uint32_t i : order) {
            Stretch& s = stretches[i];
            if (out.Bones.size() < PlantBones::kMost && s.carries >= kLeast * all) {
                PlantBone bone;
                bone.Parent  = s.parent == kNone ? -1 : static_cast<int>(stretches[s.parent].bone);
                bone.Carries = s.carries;
                s.bone       = static_cast<uint32_t>(out.Bones.size());
                out.Bones.push_back(bone);
            } else {
                s.bone = stretches[s.parent].bone | 0x80000000u;  // (moves as one with it)
            }
        }
    }

    void ShapeBones() {
        struct Ends {
            glm::vec3 from{0.0f}, to{0.0f};
            float     least = 1e30f, most = 0.0f, froms = 0.0f, tos = 0.0f;
        };
        std::vector<Ends> ends(out.Bones.size());
        const auto        own = [&](const Cell& c) {
            return (stretches[c.stretch].bone & 0x80000000u) == 0 ? &ends[stretches[c.stretch].bone]
                                                                         : nullptr;
        };
        for (const Cell& c : cells)
            if (Ends* e = own(c))
                e->least = std::min(e->least, c.way), e->most = std::max(e->most, c.way);
        for (const Cell& c : cells)
            if (Ends* e = own(c)) {
                if (c.way <= e->least + 1.5f * cell) e->from += Middle(c), e->froms += 1.0f;
                if (c.way >= e->most - 1.5f * cell) e->to += Middle(c), e->tos += 1.0f;
            }
        for (size_t b = 0; b < ends.size(); ++b)
            out.Bones[b].From = ends[b].from / ends[b].froms,
            out.Bones[b].To   = ends[b].to / ends[b].tos;
        FindThickness();
        FindFronts();
    }

    struct Bark {  // a triangle of a stretch's wood
        glm::vec3 at;
        float     area, away;
    };

    // Each of these tells too much where twigs or leaves are about, so the least is taken: how far
    // the bark is from its middle, a cylinder of the wood's surface, and what the leaves it feeds
    // would need of the branch it grows from (the pipe model: Shinozaki et al., 1964).
    void FindThickness() {
        std::vector<std::vector<Bark>> bark(stretches.size());
        for (size_t p = 0; p < parts.size(); ++p) {
            const std::vector<uint32_t>& ix = *parts[p].Indices;
            for (size_t i = 0; i < ix.size(); i += 3) {
                if (!pieceOf[p][vertexIn[p][ix[i]]].wood) continue;
                const glm::vec3 a = (*parts[p].Vertices)[ix[i]].Position,
                                b = (*parts[p].Vertices)[ix[i + 1]].Position,
                                c = (*parts[p].Vertices)[ix[i + 2]].Position;
                bark[cells[grid[Index(PlaceOf(a))]].stretch].push_back(
                    {(a + b + c) / 3.0f, 0.5f * glm::length(glm::cross(b - a, c - a)), 0.0f});
            }
        }
        std::vector<uint32_t> own(out.Bones.size(), kNone);
        for (uint32_t i = 0; i < stretches.size(); ++i)
            if ((stretches[i].bone & 0x80000000u) == 0) own[stretches[i].bone] = i;
        for (size_t n = 1; n < own.size(); ++n) {
            PlantBone&       b      = out.Bones[n];
            const PlantBone& parent = out.Bones[static_cast<size_t>(b.Parent)];
            b.Radius                = std::min(
                ThicknessOf(b, bark[own[n]]),
                stretches[own[n]].wood / (2.0f * kPi * std::max(glm::length(b.To - b.From), cell)));
            if (b.Parent > 0)
                b.Radius =
                    std::min(b.Radius, parent.Radius * std::sqrt(b.Carries / parent.Carries));
            else
                out.Bones[0].Radius = std::max(out.Bones[0].Radius, b.Radius);
        }
    }

    // The middle is looked for in the half of the surface nearest to it, over and over; that half
    // tells how far the bark is.
    static float ThicknessOf(const PlantBone& bone, std::vector<Bark>& bark) {
        const glm::vec3 along  = glm::normalize(bone.To - bone.From + glm::vec3(0.0f, 1e-6f, 0.0f));
        glm::vec3       middle = bone.From;
        float           away = 0.0f, all = 0.0f;
        for (const Bark& k : bark) all += k.area;
        for (int turn = 0; turn < 8; ++turn) {
            for (Bark& k : bark)
                k.away = glm::length((k.at - middle) - along * glm::dot(k.at - middle, along));
            std::sort(bark.begin(), bark.end(),
                      [](const Bark& a, const Bark& b) { return a.away < b.away; });
            glm::vec3 sum(0.0f);
            float     area = 0.0f;
            for (size_t i = 0; i < bark.size() && area < 0.5f * all; ++i)
                sum += bark[i].area * bark[i].at, area += bark[i].area, away = bark[i].away;
            middle = sum / std::max(area, 1e-20f);
        }
        return away;
    }

    // What the wind meets of each tree: the squares of a picture from the side that anything of it
    // is in, the mean of two sides. A branch has its share by what it carries. (One model may be a
    // few trees.)
    void FindFronts() {
        const size_t          count = out.Bones.size();
        std::vector<uint32_t> tree(count, 0);
        for (uint32_t n = 1; n < count; ++n)
            tree[n] = out.Bones[n].Parent == 0 ? n : tree[static_cast<size_t>(out.Bones[n].Parent)];
        std::vector<std::vector<uint8_t>> seen(count);
        std::vector<float>                front(count, 0.0f);
        const int                         across = size.x + size.z;
        for (size_t p = 0; p < parts.size(); ++p)
            for (uint32_t v : *parts[p].Indices) {
                const uint32_t t =
                    tree[stretches[cells[pieceOf[p][vertexIn[p][v]].cell].stretch].bone &
                         0x7FFFFFFFu];
                const glm::ivec3      at = PlaceOf((*parts[p].Vertices)[v].Position);
                std::vector<uint8_t>& s  = seen[t];
                if (s.empty()) s.assign(static_cast<size_t>(across) * size.y, 0);
                for (int x : {at.x, size.x + at.z}) {
                    uint8_t& one = s[static_cast<size_t>(at.y) * across + x];
                    if (!one) one = 1, front[t] += 0.5f * cell * cell;
                }
            }
        for (size_t n = 1; n < count; ++n)
            out.Bones[n].Front = front[tree[n]] * out.Bones[n].Carries / out.Bones[tree[n]].Carries;
    }

    // Along the first half of its bone a point goes over from the parent's turn to its own.
    uint32_t SkinAt(const glm::vec3& p, const Cell& c) const {
        const uint32_t b      = stretches[c.stretch].bone & 0x7FFFFFFFu;
        const int      parent = out.Bones[b].Parent;
        if (parent < 0) return PlantBones::Pack(b, b, 1.0f);
        if (stretches[c.stretch].bone & 0x80000000u)
            return PlantBones::Pack(b, static_cast<uint32_t>(parent), 1.0f);
        const glm::vec3 along = out.Bones[b].To - out.Bones[b].From;
        const float     in    = c.way +
                         glm::dot(p - Middle(c), along / std::max(glm::length(along), 1e-9f)) -
                         static_cast<float>(stretches[c.stretch].band) * length;
        return PlantBones::Pack(b, static_cast<uint32_t>(parent),
                                glm::clamp(2.0f * in / length, 0.0f, 1.0f));
    }

    void SkinVertices() {
        std::vector<pieces::Box> around(out.Bones.size());
        for (size_t p = 0; p < parts.size(); ++p) {
            std::vector<uint32_t>& skin = out.Skin.emplace_back();
            for (size_t v = 0; v < parts[p].Vertices->size(); ++v) {
                const glm::vec3 at = (*parts[p].Vertices)[v].Position;
                if (vertexIn[p][v] == kNone) {
                    skin.push_back(PlantBones::Pack(0, 0, 1.0f));  // (of no triangle)
                    continue;
                }
                const Piece& k = pieceOf[p][vertexIn[p][v]];
                skin.push_back(k.whole ? SkinAt(k.middle, cells[k.cell])
                                       : SkinAt(at, cells[grid[Index(PlaceOf(at))]]));
                around[PlantBones::BoneOf(skin.back())].Add(at);
            }
        }
        for (size_t b = 0; b < around.size(); ++b)
            out.Bones[b].Sphere = around[b].lo.x > around[b].hi.x
                                      ? glm::vec4(out.Bones[b].From, 0.0f)
                                      : glm::vec4(around[b].Centre(),
                                                  0.5f * glm::length(around[b].hi - around[b].lo));
    }

    void Run() {
        MakeGrid();
        if (!(cell > 0.0f) || !(length > 0.0f)) return;
        FindPieces();
        if (cells.empty()) return;
        HangLeaves();
        Measure();
        FindStretches();
        ChooseBones();
        ShapeBones();
        SkinVertices();
    }
};

}  // namespace

PlantBones PlantBones::Build(const std::vector<LeafVoxelPart>& parts) {
    SE_LOAD_SCOPE("PlantBones::Build");
    PlantBones out;
    for (const LeafVoxelPart& p : parts)
        if (p.Vertices->empty() || p.Indices->size() < 3) return out;
    if (parts.empty()) return out;
    Hasher key;
    for (const LeafVoxelPart& p : parts)
        key.Add(p.Vertices->data(), p.Vertices->size() * sizeof(ModelVertex))
            .Add(p.Indices->data(), p.Indices->size() * sizeof(uint32_t));
    if (CacheBlob blob = DiskCache::Open("plantbones", kCacheVersion, key.Value())) {
        BlobReader in(blob.Data(), blob.Size());
        out.Skin.resize(parts.size());
        in.Vec(out.Bones);
        for (std::vector<uint32_t>& skin : out.Skin) in.Vec(skin);
        if (in.AtEnd()) return out;
        out = {};
    }
    Grower{parts, out}.Run();
    out.Skin.resize(parts.size());
    BlobWriter blob;
    blob.Vec(out.Bones);
    for (const std::vector<uint32_t>& skin : out.Skin) blob.Vec(skin);
    DiskCache::Write("plantbones", kCacheVersion, key.Value(), blob.bytes.data(),
                     blob.bytes.size());
    return out;
}

}  // namespace se
