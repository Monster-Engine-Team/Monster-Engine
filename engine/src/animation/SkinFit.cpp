#include "engine/animation/SkinFit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <queue>
#include <unordered_map>

#include "engine/Log.h"
#include "engine/resources/ModelData.h"

namespace se::anim {

namespace {

float Between(const RetargetBody& b, int x, int y) { return glm::distance(b.rest[static_cast<size_t>(x)].pos, b.rest[static_cast<size_t>(y)].pos); }

// The weights of a vertex as a list, and back: the heaviest kept, adding up to one.
using Weights = std::vector<std::pair<int, float>>;

constexpr float kBend = 1.3f;  // rad: how far a limb or a finger bends

void Add(Weights& w, int bone, float x) {
    if (x <= 0.0f) return;
    for (auto& e : w)
        if (e.first == bone) return void(e.second += x);
    w.push_back({bone, x});
}

void Write(Weights& w, SkinnedVertex& v) {
    std::sort(w.begin(), w.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    for (int k = 0; k < MAX_BONE_INFLUENCE; ++k) {
        const bool has   = static_cast<size_t>(k) < w.size();
        v.BoneIds[k]     = has ? w[static_cast<size_t>(k)].first : -1;
        v.BoneWeights[k] = has ? w[static_cast<size_t>(k)].second : 0.0f;
    }
    v.NormalizeWeights();
}

bool Under(const std::vector<int>& parents, int bone, int above) {
    while (bone >= 0 && bone != above) bone = parents[static_cast<size_t>(bone)];
    return bone >= 0;
}

// How far each joint turns against the one above it (rad): limbs and fingers far, a twist bone about the
// limb only, where its skin already is.
std::vector<float> Bends(const RetargetBody& body) {
    std::vector<float>    bends(body.rest.size(), 0.3f);
    const HumanoidJoints& m    = body.map;
    const auto            wide = [&](int b) {
        if (b >= 0) bends[static_cast<size_t>(b)] = kBend;
    };
    for (int s = 0; s < 2; ++s) {
        for (int b : {m.thigh[s], m.calf[s], m.foot[s], m.toe[s], m.upperArm[s], m.lowerArm[s], m.hand[s]}) wide(b);
        for (const auto& finger : m.finger[s])
            for (int b : finger) wide(b);
    }
    for (int b = 0; b < static_cast<int>(bends.size()); ++b) {
        int   driver = -1, tip = -1;
        float share = 0.0f;
        if (TwistShare(body, b, driver, tip, share)) bends[static_cast<size_t>(b)] = 0.05f;
    }
    return bends;
}

// Down to as many bones as a vertex holds: the two that move most alike become one, and little weight
// before much. (By weight alone a sleeve lost the arm and kept three bones of the back.)
void Trim(Weights& w, const std::vector<int>& parents, const std::vector<float>& bends) {
    const auto apart = [&](int a, int b) {
        float up = 0.0f;
        for (int x = a; x >= 0; up += bends[static_cast<size_t>(x)], x = parents[static_cast<size_t>(x)]) {
            float down = 0.0f;
            for (int y = b; y >= 0; down += bends[static_cast<size_t>(y)], y = parents[static_cast<size_t>(y)])
                if (x == y) return up + down;
        }
        return 1000.0f;
    };
    while (w.size() > MAX_BONE_INFLUENCE) {
        size_t from = 0, to = 1;
        float  least = std::numeric_limits<float>::max();
        for (size_t a = 0; a < w.size(); ++a)
            for (size_t b = 0; b < w.size(); ++b)
                if (const float cost = a == b ? least : w[a].second * apart(w[a].first, w[b].first); cost < least) least = cost, from = a, to = b;
        w[to].second += w[from].second;
        w.erase(w.begin() + static_cast<std::ptrdiff_t>(from));
    }
}

// The mesh as a net: the vertices at one place are one knot (a seam of the texture is none of the skin).
struct Net {
    std::vector<SkinnedVertex*>                     vertices;
    std::vector<int>                                knot;  // of each vertex
    std::vector<glm::vec3>                          at;    // body space
    std::vector<std::vector<std::pair<int, float>>> next;  // to which knot, how far
};

Net NetOf(SkinnedModelData& data, const RetargetBody& body) {
    struct Hash {
        size_t operator()(const glm::vec3& p) const {
            const std::hash<float> h;
            return h(p.x) ^ (h(p.y) * 73856093u) ^ (h(p.z) * 19349663u);
        }
    };
    Net                                      net;
    std::unordered_map<glm::vec3, int, Hash> places;
    for (auto& mesh : data.SubMeshes) {
        const size_t base = net.vertices.size();
        for (SkinnedVertex& v : mesh.Vertices) {
            const auto [it, fresh] = places.try_emplace(v.Position + 0.0f, static_cast<int>(net.at.size()));
            if (fresh) net.at.push_back(glm::vec3(body.toBody * glm::vec4(v.Position, 1.0f)));
            net.vertices.push_back(&v), net.knot.push_back(it->second);
        }
        net.next.resize(net.at.size());
        const auto tie = [&](int a, int b) {
            for (const auto& [to, l] : net.next[static_cast<size_t>(a)])
                if (to == b) return;
            net.next[static_cast<size_t>(a)].push_back({b, glm::distance(net.at[static_cast<size_t>(a)], net.at[static_cast<size_t>(b)])});
        };
        for (size_t i = 0; i + 2 < mesh.Indices.size(); i += 3)
            for (int k = 0; k < 3; ++k) {
                const int a = net.knot[base + mesh.Indices[i + static_cast<size_t>(k)]], b = net.knot[base + mesh.Indices[i + static_cast<size_t>((k + 1) % 3)]];
                if (a != b) tie(a, b), tie(b, a);
            }
    }
    return net;
}

bool Loose(const SkinnedVertex& v, int bones) {
    for (int k = 0; k < MAX_BONE_INFLUENCE; ++k)
        if (v.BoneIds[k] >= 0 && v.BoneIds[k] < bones && v.BoneWeights[k] > 0.0f) return false;
    return true;
}

}  // namespace

int BindLooseSkin(SkinnedModelData& data, const RetargetBody& body) {
    const int bones = static_cast<int>(body.rest.size());
    int       loose = 0;
    for (const auto& mesh : data.SubMeshes)
        for (const SkinnedVertex& v : mesh.Vertices) loose += Loose(v, bones);
    if (loose == 0) return 0;

    Net                  net = NetOf(data, body);
    std::vector<Weights> knots(net.at.size());
    for (size_t i = 0; i < net.vertices.size(); ++i)
        for (int k = 0; k < MAX_BONE_INFLUENCE; ++k)
            if (const SkinnedVertex& v = *net.vertices[i]; v.BoneIds[k] >= 0 && v.BoneIds[k] < bones) Add(knots[static_cast<size_t>(net.knot[i])], v.BoneIds[k], v.BoneWeights[k]);
    // From the edge of the hole inwards.
    for (bool more = true; more;) {
        more = false;
        std::vector<std::pair<size_t, Weights>> found;
        for (size_t i = 0; i < knots.size(); ++i) {
            if (!knots[i].empty()) continue;
            Weights w;
            for (const auto& [to, l] : net.next[i])
                for (const auto& [b, x] : knots[static_cast<size_t>(to)]) Add(w, b, x / std::max(l, 1e-5f));
            if (!w.empty()) found.push_back({i, w});
        }
        for (auto& [i, w] : found) knots[i] = std::move(w), more = true;
    }
    // A piece with nothing on a bone in all of it goes, whole, with the skin nearest to it: the nearest
    // piece first, so that a finger finds the hand that was just bound.
    struct Piece {
        std::vector<size_t> knots;
        size_t              by   = 0;
        float               away = std::numeric_limits<float>::max();
    };
    std::vector<Piece>  pieces;
    std::vector<size_t> held;
    std::vector<char>   seen(knots.size(), 0);
    for (size_t i = 0; i < knots.size(); ++i) {
        if (!knots[i].empty()) held.push_back(i);
        if (!knots[i].empty() || seen[i]) continue;
        Piece p;
        p.knots.push_back(i), seen[i] = 1;
        for (size_t k = 0; k < p.knots.size(); ++k)
            for (const auto& [to, l] : net.next[p.knots[k]])
                if (!seen[static_cast<size_t>(to)]) seen[static_cast<size_t>(to)] = 1, p.knots.push_back(static_cast<size_t>(to));
        pieces.push_back(std::move(p));
    }
    if (held.empty()) return 0;
    while (!pieces.empty()) {
        for (Piece& p : pieces)
            for (size_t i : p.knots)
                for (size_t h : held)
                    if (const float d = glm::distance(net.at[h], net.at[i]); d < p.away) p.away = d, p.by = h;
        const auto next = std::min_element(pieces.begin(), pieces.end(), [](const Piece& a, const Piece& b) { return a.away < b.away; });
        for (size_t i : next->knots) knots[i] = knots[next->by];
        held = std::move(next->knots);  // (the others have been measured against all before it)
        pieces.erase(next);
    }
    for (size_t i = 0; i < net.vertices.size(); ++i)
        if (Loose(*net.vertices[i], bones)) {
            Weights w = knots[static_cast<size_t>(net.knot[i])];
            Write(w, *net.vertices[i]);
        }
    return loose;
}

namespace {

// The nearest of a set of points, by cells.
class Nearest {
   public:
    Nearest(const std::vector<glm::vec3>& at, const std::vector<size_t>& of, float cell) : at_(at), cell_(cell) { Add(of); }
    void Add(const std::vector<size_t>& of) {
        for (size_t i : of) {
            const glm::ivec3 c = Cell(at_[i]);
            cells_[Key(c)].push_back(i), low_ = glm::min(low_, c), high_ = glm::max(high_, c);
        }
    }
    // (away: how far; none: at.size())
    size_t Find(const glm::vec3& p, float& away, float reach = 1e9f) const {
        const glm::ivec3 c     = Cell(p);
        const glm::ivec3 off   = glm::max(glm::max(low_ - c, c - high_), glm::ivec3(0)), span = high_ - low_;
        const int        first = std::max({off.x, off.y, off.z}), last = first + std::max({span.x, span.y, span.z}) + 1;
        size_t           found = at_.size();
        away                   = std::numeric_limits<float>::max();
        for (int r = first; r <= last && static_cast<float>(r - 1) * cell_ <= std::min(away, reach); ++r)
            for (int x = -r; x <= r; ++x)
                for (int y = -r; y <= r; ++y)
                    for (int z = -r; z <= r; z += std::abs(x) == r || std::abs(y) == r ? 1 : std::max(2 * r, 1))
                        if (const auto it = cells_.find(Key(c + glm::ivec3(x, y, z))); it != cells_.end())
                            for (size_t i : it->second)
                                if (const float d = glm::distance(at_[i], p); d < away) away = d, found = i;
        return found;
    }

   private:
    glm::ivec3      Cell(const glm::vec3& p) const { return glm::ivec3(glm::floor(p / cell_)); }
    static uint64_t Key(const glm::ivec3& c) {
        const auto part = [](int v) { return static_cast<uint64_t>(v + (1 << 20)) & 0x1fffffu; };
        return part(c.x) | part(c.y) << 21 | part(c.z) << 42;
    }
    const std::vector<glm::vec3>&                     at_;
    float                                             cell_;
    glm::ivec3                                        low_{1 << 19}, high_{-(1 << 19)};
    std::unordered_map<uint64_t, std::vector<size_t>> cells_;
};

// The ends of a bone: its joint, and the next one's (a last one goes on as long as the one before it).
std::pair<glm::vec3, glm::vec3> Ends(const RetargetBody& body, int bone) {
    const glm::vec3 from = body.rest[static_cast<size_t>(bone)].pos;
    glm::vec3       sum(0.0f);
    int             n = 0;
    for (int b = 0; b < static_cast<int>(body.parents.size()); ++b) {
        int   driver = -1, tip = -1;
        float share = 0.0f;
        if (body.parents[static_cast<size_t>(b)] != bone || TwistShare(body, b, driver, tip, share)) continue;
        sum += body.rest[static_cast<size_t>(b)].pos, ++n;
    }
    if (n > 0) return {from, sum / static_cast<float>(n)};
    const int up = body.parents[static_cast<size_t>(bone)];
    return {from, up < 0 ? from : from + (from - body.rest[static_cast<size_t>(up)].pos)};
}

// Whether that skin goes round the bone (three quarters of the way at least): a sleeve does, the side of
// a jacket beside it does not.
bool GoesRound(const std::vector<glm::vec3>& at, const std::vector<size_t>& skin, const std::pair<glm::vec3, glm::vec3>& bone, float reach) {
    const glm::vec3 d = bone.second - bone.first;
    const float     l = glm::length(d);
    if (l < 1e-5f) return false;
    const glm::vec3      u = d / l, a = glm::normalize(glm::cross(u, std::abs(u.y) < 0.8f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0))), b = glm::cross(u, a);
    std::array<bool, 12> seen{};
    for (size_t i : skin) {
        const glm::vec3 v = at[i] - bone.first;
        const float     t = glm::dot(v, u), x = glm::dot(v, a), y = glm::dot(v, b), r = std::sqrt(x * x + y * y);
        if (t <= 0.0f || t >= l || r >= reach || r < 1e-5f) continue;
        seen[static_cast<size_t>((std::atan2(y, x) + 3.14159265f) / 6.2831853f * 12.0f) % 12] = true;
    }
    return std::count(seen.begin(), seen.end(), true) >= 9;
}

// The parts of `of` that hang together among those `in` takes, the largest first.
std::vector<std::vector<size_t>> Parts(const Net& net, const std::vector<size_t>& of, const std::function<bool(size_t)>& in) {
    std::vector<std::vector<size_t>> out;
    std::vector<char>                seen(net.at.size(), 0);
    for (size_t i : of) {
        if (seen[i] || !in(i)) continue;
        std::vector<size_t> part{i};
        seen[i] = 1;
        for (size_t k = 0; k < part.size(); ++k)
            for (const auto& [to, l] : net.next[part[k]])
                if (const size_t o = static_cast<size_t>(to); !seen[o] && in(o)) seen[o] = 1, part.push_back(o);
        out.push_back(std::move(part));
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.size() > b.size(); });
    return out;
}

// From one corner of the box round it to the other.
float Span(const Net& net, const std::vector<size_t>& piece) {
    glm::vec3 low(std::numeric_limits<float>::max()), high(-low);
    for (size_t i : piece) low = glm::min(low, net.at[i]), high = glm::max(high, net.at[i]);
    return piece.empty() ? 0.0f : glm::distance(low, high);
}

// How large the body is, of a grown person.
float SizeOf(const RetargetBody& body) { return std::max(body.rest[static_cast<size_t>(body.map.hips)].pos.y, 1e-3f) / 0.92f; }

// The weights of each knot, a row of all the bones, adding up to one (or all none).
std::vector<float> OwnOf(const Net& net, size_t bones) {
    std::vector<float> own(net.at.size() * bones, 0.0f);
    for (size_t i = 0; i < net.vertices.size(); ++i)
        for (int k = 0; k < MAX_BONE_INFLUENCE; ++k)
            if (const SkinnedVertex& v = *net.vertices[i]; v.BoneIds[k] >= 0 && v.BoneIds[k] < static_cast<int>(bones)) own[static_cast<size_t>(net.knot[i]) * bones + static_cast<size_t>(v.BoneIds[k])] += v.BoneWeights[k];
    for (size_t i = 0; i < net.at.size(); ++i) {
        float* row = &own[i * bones];
        if (const float total = std::accumulate(row, row + bones, 0.0f); total > 0.0f)
            for (size_t b = 0; b < bones; ++b) row[b] /= total;
    }
    return own;
}

int Store(Net& net, const std::vector<float>& own, const std::vector<char>& touched, const RetargetBody& body) {
    const size_t             bones   = body.rest.size();
    const std::vector<float> bends   = Bends(body);
    int                      changed = 0;
    for (size_t i = 0; i < net.vertices.size(); ++i) {
        const size_t k = static_cast<size_t>(net.knot[i]);
        if (!touched[k]) continue;
        Weights w;
        for (size_t b = 0; b < bones; ++b)
            if (own[k * bones + b] > 1e-3f) w.push_back({static_cast<int>(b), own[k * bones + b]});
        if (w.empty()) continue;
        Trim(w, body.parents, bends);
        Write(w, *net.vertices[i]);
        ++changed;
    }
    return changed;
}

}  // namespace

int FreeStraySkin(SkinnedModelData& data, const RetargetBody& body) {
    const size_t bones = body.rest.size();
    if (bones == 0 || body.map.hips < 0) return 0;
    const float       size = SizeOf(body);
    Net               net  = NetOf(data, body);
    const size_t      knots = net.at.size();
    std::vector<float> own  = OwnOf(net, bones);
    std::vector<char>  touched(knots, 0);

    // The pieces the mesh is in: those that lie on larger ones, and the rest.
    std::vector<size_t> all(knots), base;
    std::iota(all.begin(), all.end(), size_t{0});
    std::vector<std::vector<size_t>> held, riders;
    Nearest                          ground(net.at, {}, 0.03f * size);
    // (The largest first by what it spans: a button of many triangles lies on a sleeve of few.)
    auto pieces = Parts(net, all, [](size_t) { return true; });
    std::stable_sort(pieces.begin(), pieces.end(), [&](const auto& a, const auto& b) { return Span(net, a) > Span(net, b); });
    for (auto& piece : pieces) {
        size_t on = 0;
        float  gap = 0.0f;
        if (!base.empty())
            for (size_t i : piece) on += ground.Find(net.at[i], gap, 0.02f * size) < knots && gap < 0.02f * size;
        if (static_cast<float>(on) > 0.6f * static_cast<float>(piece.size())) {
            riders.push_back(std::move(piece));
            continue;
        }
        ground.Add(piece);
        base.insert(base.end(), piece.begin(), piece.end());
        held.push_back(std::move(piece));
    }

    // `row` made even along a piece: each knot half its own, half its neighbours'.
    std::vector<size_t> place(knots);
    const auto          smooth = [&](const std::vector<size_t>& piece, std::vector<float>& full, int passes) {
        std::vector<size_t> used;
        for (size_t b = 0; b < bones; ++b)
            for (size_t k = 0; k < piece.size(); ++k)
                if (full[k * bones + b] > 0.0f) {
                    used.push_back(b);
                    break;
                }
        const size_t       wide = used.size();
        std::vector<float> row(piece.size() * wide), now(row.size());
        for (size_t k = 0; k < piece.size(); ++k) {
            place[piece[k]] = k;
            for (size_t b = 0; b < wide; ++b) row[k * wide + b] = full[k * bones + used[b]];
        }
        for (int pass = 0; pass < passes; ++pass) {
            for (size_t k = 0; k < piece.size(); ++k) {
                const auto& next = net.next[piece[k]];
                for (size_t b = 0; b < wide; ++b) now[k * wide + b] = row[k * wide + b] * (next.empty() ? 1.0f : 0.5f);
                for (const auto& [to, l] : next) {
                    const float* from = &row[place[static_cast<size_t>(to)] * wide];
                    for (size_t b = 0; b < wide; ++b) now[k * wide + b] += 0.5f * from[b] / static_cast<float>(next.size());
                }
            }
            row.swap(now);
        }
        for (size_t k = 0; k < piece.size(); ++k)
            for (size_t b = 0; b < wide; ++b) full[k * bones + used[b]] = row[k * wide + b];
    };

    // The arms keep to the skin they are in: from the hand up, so that what one gives back the next has.
    std::vector<char>  beyond(bones), arm(knots, 0);
    std::vector<float> share(knots, 0.0f), away(knots);
    const auto         shareOf = [&](size_t i) {
        float x = 0.0f;
        for (size_t b = 0; b < bones; ++b)
            if (beyond[b]) x += own[i * bones + b];
        return x;
    };
    for (int s = 0; s < 2; ++s)
        for (const int joint : {body.map.hand[s], body.map.lowerArm[s], body.map.upperArm[s]}) {
            if (joint < 0) continue;
            for (size_t b = 0; b < bones; ++b) beyond[b] = Under(body.parents, static_cast<int>(b), joint);
            const glm::vec3 at = body.rest[static_cast<size_t>(joint)].pos;
            // Its own part of each piece.
            std::vector<size_t> sleeve;
            for (const auto& piece : held) {
                for (size_t i : piece) share[i] = shareOf(i), away[i] = std::numeric_limits<float>::max();
                for (const auto& part : Parts(net, piece, [&](size_t i) { return share[i] >= 0.5f; })) {
                    bool round = false;
                    for (size_t b = 0; b < bones && !round; ++b) round = beyond[b] && GoesRound(net.at, part, Ends(body, static_cast<int>(b)), 0.15f * size);
                    if (!round) continue;
                    for (size_t i : part) {
                        away[i] = 0.0f, sleeve.push_back(i);
                        if (joint == body.map.upperArm[s]) arm[i] = 1;
                    }
                }
            }
            const Nearest seam(net.at, sleeve, 0.03f * size);
            for (const auto& piece : held) {
                float most = 0.0f;
                bool  has  = false;
                for (size_t i : piece) most = std::max(most, share[i]), has = has || away[i] <= 0.0f;
                if (most < 1e-3f) continue;
                // How far the rest is from it along the skin. Of a piece with none, the edge that meets the arm's
                // at the joint is where it begins (a vest and its sleeves, a sleeve and its glove).
                using Step = std::pair<float, size_t>;
                std::priority_queue<Step, std::vector<Step>, std::greater<>> open;
                for (size_t i : piece) {
                    float gap = 0.0f;
                    if (!has && glm::distance(net.at[i], at) < 0.10f * size && seam.Find(net.at[i], gap, 0.015f * size) < knots && gap < 0.015f * size) away[i] = std::max(gap, 1e-4f);
                    if (away[i] < 1e9f) open.push({away[i], i});
                }
                while (!open.empty()) {
                    const auto [d, i] = open.top();
                    open.pop();
                    if (d > away[i]) continue;
                    for (const auto& [to, l] : net.next[i])
                        if (d + l < away[static_cast<size_t>(to)]) away[static_cast<size_t>(to)] = d + l, open.push({d + l, static_cast<size_t>(to)});
                }
                std::vector<std::pair<size_t, float>> over;  // (place in the piece, the share it may have)
                for (size_t k = 0; k < piece.size(); ++k) {
                    const size_t i = piece[k];
                    if (away[i] <= 0.0f) continue;
                    // (From half at the edge to none. Twice that way left the arm a tenth of a coat's hem, half a
                    // metre from the shoulder.)
                    const float h = std::max(0.45f * glm::distance(net.at[i], at), 0.12f * size), t = 0.5f + 0.5f * std::min(away[i] / h, 1.0f);
                    if (const float to = 1.0f - t * t * (3.0f - 2.0f * t); share[i] - to > 1e-3f) over.push_back({k, to});
                }
                if (over.empty()) continue;
                // What is taken off it goes to the bones the skin there has besides, made even along the piece:
                // of a vertex nearly all on the arm the little it has of others says nothing.
                std::vector<float> rest(piece.size() * bones);
                for (size_t k = 0; k < piece.size(); ++k)
                    for (size_t b = 0; b < bones; ++b) rest[k * bones + b] = beyond[b] ? 0.0f : own[piece[k] * bones + b];
                smooth(piece, rest, 8);
                std::unique_ptr<Nearest> free;
                for (const auto& [k, to] : over) {
                    const size_t i     = piece[k];
                    float*       r     = &rest[k * bones];
                    float        total = std::accumulate(r, r + bones, 0.0f);
                    if (total < 1e-2f) {
                        // None far and wide: those of the nearest skin that has.
                        if (!free) {
                            std::vector<size_t> others;
                            for (size_t o : base)
                                if (shareOf(o) < 0.5f) others.push_back(o);
                            free = std::make_unique<Nearest>(net.at, others, 0.03f * size);
                        }
                        float        gap  = 0.0f;
                        const size_t like = free->Find(net.at[i], gap);
                        if (like >= knots) continue;
                        for (size_t b = 0; b < bones; ++b) r[b] = beyond[b] ? 0.0f : own[like * bones + b];
                        total = std::accumulate(r, r + bones, 0.0f);
                    }
                    if (total < 1e-4f) continue;
                    for (size_t b = 0; b < bones; ++b)
                        if (float& w = own[i * bones + b]; beyond[b]) w *= to / share[i];
                        else w += (share[i] - to) * r[b] / total;
                    touched[i] = 1;
                }
            }
        }

    // What lies on something is on the arm as far as that is. One piece, one thing under it: a pouch between
    // the jacket and the sleeve is on the one it is nearest to.
    for (size_t b = 0; b < bones; ++b) beyond[b] = (body.map.upperArm[0] >= 0 && Under(body.parents, static_cast<int>(b), body.map.upperArm[0])) || (body.map.upperArm[1] >= 0 && Under(body.parents, static_cast<int>(b), body.map.upperArm[1]));
    std::array<std::vector<size_t>, 2> on;  // the trunk and the legs; the arms
    for (size_t i : base) on[arm[i] ? 1 : 0].push_back(i);
    const std::array<Nearest, 2> under = {Nearest(net.at, on[0], 0.03f * size), Nearest(net.at, on[1], 0.03f * size)};
    for (const auto& piece : riders) {
        const auto close = [&](int side) {
            std::vector<float> g(piece.size());
            for (size_t k = 0; k < piece.size(); ++k) under[static_cast<size_t>(side)].Find(net.at[piece[k]], g[k], 0.06f * size);
            const size_t n = std::max<size_t>(g.size() / 4, 1);
            std::nth_element(g.begin(), g.begin() + static_cast<std::ptrdiff_t>(n - 1), g.end());
            return g[n - 1];
        };
        const Nearest&     from = under[on[1].empty() || (!on[0].empty() && close(0) <= close(1)) ? 0 : 1];
        std::vector<float> below(piece.size() * bones);
        for (size_t k = 0; k < piece.size(); ++k) {
            float        gap  = 0.0f;
            const size_t like = from.Find(net.at[piece[k]], gap);
            std::copy_n(own.begin() + static_cast<std::ptrdiff_t>(like * bones), bones, below.begin() + static_cast<std::ptrdiff_t>(k * bones));
        }
        // (Two neighbours may have found skin some way apart: made even over 4 cm.)
        float length = 0.0f;
        int   edges = 0;
        for (size_t i : piece)
            for (const auto& [to, l] : net.next[i]) length += l, ++edges;
        const float steps = edges > 0 && length > 0.0f ? 0.04f * size * static_cast<float>(edges) / length : 0.0f;
        smooth(piece, below, static_cast<int>(std::clamp(steps * steps, 8.0f, 80.0f)));
        std::vector<float> want(piece.size(), 0.0f);
        float              most = 0.0f;
        for (size_t k = 0; k < piece.size(); ++k) {
            for (size_t b = 0; b < bones; ++b)
                if (beyond[b]) want[k] += below[k * bones + b];
            const float has = shareOf(piece[k]);
            // (A little of an arm is much where there is none of it: a belt is half a metre from the shoulder.)
            most = std::max(most, want[k] < 0.01f && has > 0.02f ? 1.0f : std::abs(want[k] - has));
        }
        if (most < 0.1f) continue;
        for (size_t k = 0; k < piece.size(); ++k) {
            const size_t i   = piece[k];
            const float  has = shareOf(i);
            const bool   off = want[k] < has;  // off the arm, or onto it
            const float  given = off ? has : 1.0f - has, keeps = off ? want[k] : 1.0f - want[k], gets = off ? 1.0f - want[k] : want[k];
            if (given < 1e-4f || gets < 1e-4f) continue;
            for (size_t b = 0; b < bones; ++b)
                if (float& w = own[i * bones + b]; (beyond[b] != 0) == off) w *= keeps / given;
                else w += std::abs(want[k] - has) * below[k * bones + b] / gets;
            touched[i] = 1;
        }
    }
    return Store(net, own, touched, body);
}

int StiffenSmallPieces(SkinnedModelData& data, const RetargetBody& body) {
    const size_t bones = body.rest.size();
    if (bones == 0 || body.map.hips < 0) return 0;
    const float         size = SizeOf(body);
    Net                 net  = NetOf(data, body);
    std::vector<float>  own  = OwnOf(net, bones);
    std::vector<char>   touched(net.at.size(), 0);
    std::vector<size_t> all(net.at.size());
    std::iota(all.begin(), all.end(), size_t{0});
    for (const auto& piece : Parts(net, all, [](size_t) { return true; })) {
        if (piece.size() < 2 || Span(net, piece) > 0.03f * size) continue;
        std::vector<float> mean(bones, 0.0f);
        for (size_t i : piece)
            for (size_t b = 0; b < bones; ++b) mean[b] += own[i * bones + b] / static_cast<float>(piece.size());
        float most = 0.0f;
        for (size_t i : piece) {
            float off = 0.0f;
            for (size_t b = 0; b < bones; ++b) off += 0.5f * std::abs(own[i * bones + b] - mean[b]);
            most = std::max(most, off);
        }
        if (most < 0.02f) continue;
        for (size_t i : piece) std::copy(mean.begin(), mean.end(), own.begin() + static_cast<std::ptrdiff_t>(i * bones)), touched[i] = 1;
    }
    return Store(net, own, touched, body);
}

int SoftenCliffs(SkinnedModelData& data, const RetargetBody& body, float most) {
    const size_t bones = body.rest.size();
    if (bones == 0 || body.map.hips < 0 || most <= 0.0f) return 0;
    const float              shortest = 0.004f * SizeOf(body);
    Net                      net      = NetOf(data, body);
    const size_t             knots    = net.at.size();
    std::vector<float>       own      = OwnOf(net, bones);
    std::vector<char>        touched(knots, 0);
    const std::vector<float> bends = Bends(body);
    std::vector<float>       swing(bones);  // how far a joint takes what is 1 m from it
    for (size_t b = 0; b < bones; ++b) swing[b] = 2.0f * std::sin(0.5f * bends[b]);
    // How much of each knot turns with each joint.
    std::vector<float> with(knots * bones, 0.0f);
    const auto         gather = [&](size_t i) {
        float* row = &with[i * bones];
        std::fill(row, row + bones, 0.0f);
        for (size_t b = 0; b < bones; ++b)
            if (const float w = own[i * bones + b]; w > 0.0f)
                for (int x = static_cast<int>(b); x >= 0; x = body.parents[static_cast<size_t>(x)]) row[x] += w;
    };
    for (size_t i = 0; i < knots; ++i) gather(i);
    // By how many times its length the edge is drawn out, every joint as far as it goes.
    const auto drawn = [&](size_t a, size_t b, float l) {
        float sum = 0.0f;
        for (size_t k = 0; k < bones; ++k)
            if (const float d = std::abs(with[a * bones + k] - with[b * bones + k]); d > 1e-3f) sum += d * swing[k] * glm::distance(net.at[a], body.rest[k].pos);
        return sum / std::max(l, shortest);
    };
    std::vector<size_t> look(knots), torn;
    std::iota(look.begin(), look.end(), size_t{0});
    std::vector<char>  listed(knots, 0);
    std::vector<float> now;
    for (int pass = 0; pass < 200; ++pass) {
        torn.clear();
        for (size_t i : look)
            for (const auto& [to, l] : net.next[i])
                if (drawn(i, static_cast<size_t>(to), l) > most) {
                    torn.push_back(i);
                    break;
                }
        if (torn.empty()) break;
        now.assign(torn.size() * bones, 0.0f);
        for (size_t k = 0; k < torn.size(); ++k) {
            const auto& next = net.next[torn[k]];
            float*      row  = &now[k * bones];
            for (size_t b = 0; b < bones; ++b) row[b] = 0.5f * own[torn[k] * bones + b];
            for (const auto& [to, l] : next)
                for (size_t b = 0; b < bones; ++b) row[b] += 0.5f * own[static_cast<size_t>(to) * bones + b] / static_cast<float>(next.size());
        }
        std::fill(listed.begin(), listed.end(), char{0});
        look.clear();
        for (size_t k = 0; k < torn.size(); ++k) {
            const size_t i = torn[k];
            Weights      w;
            for (size_t b = 0; b < bones; ++b)
                if (now[k * bones + b] > 1e-3f) w.push_back({static_cast<int>(b), now[k * bones + b]});
            float total = 0.0f;
            for (const auto& [b, x] : w) total += x;
            std::fill_n(own.begin() + static_cast<std::ptrdiff_t>(i * bones), bones, 0.0f);
            for (const auto& [b, x] : w) own[i * bones + static_cast<size_t>(b)] = x / total;
            gather(i), touched[i] = 1;
            if (!listed[i]) listed[i] = 1, look.push_back(i);
            for (const auto& [to, l] : net.next[i])
                if (!listed[static_cast<size_t>(to)]) listed[static_cast<size_t>(to)] = 1, look.push_back(static_cast<size_t>(to));
        }
    }
    return Store(net, own, touched, body);
}

int EaseWeights(SkinnedModelData& data, const RetargetBody& body, float most) {
    const size_t bones = body.rest.size();
    if (most <= 0.0f || bones == 0) return 0;
    const std::vector<float> bends = Bends(body);

    Net                net   = NetOf(data, body);
    const size_t       knots = net.at.size();
    std::vector<float> own(knots * bones, 0.0f);
    for (size_t i = 0; i < net.vertices.size(); ++i)
        for (int k = 0; k < MAX_BONE_INFLUENCE; ++k)
            if (const SkinnedVertex& v = *net.vertices[i]; v.BoneIds[k] >= 0 && v.BoneIds[k] < static_cast<int>(bones)) own[static_cast<size_t>(net.knot[i]) * bones + static_cast<size_t>(v.BoneIds[k])] += v.BoneWeights[k];
    for (size_t i = 0; i < knots; ++i) {
        float total = 0.0f;
        for (size_t b = 0; b < bones; ++b) total += own[i * bones + b];
        if (total > 0.0f)
            for (size_t b = 0; b < bones; ++b) own[i * bones + b] /= total;
    }

    std::vector<char>  touched(knots, 0), beyond(bones);
    std::vector<float> share(knots), away(knots);
    std::vector<int>   in(knots), out(knots);  // the two ends of the edge the way over is nearest at
    for (int joint = 0; joint < static_cast<int>(bones); ++joint) {
        if (bends[static_cast<size_t>(joint)] < kBend) continue;
        // What of each knot goes with the joint, and how far it is along the skin from the line where
        // half of it does.
        const glm::vec3 at = body.rest[static_cast<size_t>(joint)].pos;
        for (size_t b = 0; b < bones; ++b) beyond[b] = Under(body.parents, static_cast<int>(b), joint);
        for (size_t i = 0; i < knots; ++i) {
            share[i] = 0.0f, away[i] = std::numeric_limits<float>::max();
            for (size_t b = 0; b < bones; ++b)
                if (beyond[b]) share[i] += own[i * bones + b];
        }
        using Step = std::pair<float, size_t>;
        std::priority_queue<Step, std::vector<Step>, std::greater<>> open;
        const auto                                                   reach = [&](size_t i, float d, int inner, int outer) {
            if (d >= away[i]) return;
            away[i] = d, in[i] = inner, out[i] = outer;
            open.push({d, i});
        };
        for (size_t i = 0; i < knots; ++i)
            for (const auto& [to, l] : net.next[i]) {
                const size_t o = static_cast<size_t>(to);
                if (share[i] < 0.5f || share[o] >= 0.5f) continue;
                const float part = (share[i] - 0.5f) / (share[i] - share[o]);
                reach(i, l * part, static_cast<int>(i), to), reach(o, l * (1.0f - part), static_cast<int>(i), to);
            }
        // As long a way over as the joint draws the skin apart: the further from it the longer.
        const auto half = [&](size_t i) { return 0.75f * kBend * glm::distance(net.at[i], at) / most; };
        while (!open.empty()) {
            const auto [d, i] = open.top();
            open.pop();
            if (d > away[i] || d > half(i)) continue;
            for (const auto& [to, l] : net.next[i]) reach(static_cast<size_t>(to), d + l, in[i], out[i]);
        }
        const std::vector<float> was = own;
        for (size_t i = 0; i < knots; ++i) {
            const float h = half(i);
            if (away[i] >= h) continue;
            const float t = 0.5f + 0.5f * away[i] / std::max(h, 1e-6f), full = t * t * (3.0f - 2.0f * t);
            const float to = share[i] >= 0.5f ? std::min(share[i], full) : std::max(share[i], 1.0f - full);
            if (std::abs(to - share[i]) < 1e-3f) continue;
            // Each side as it was shared out here; where there was nothing of it, as at the line.
            float inner = 0.0f, outer = 0.0f;
            const auto mixed = [&](size_t b) { return was[i * bones + b] + 0.05f * was[static_cast<size_t>(beyond[b] ? in[i] : out[i]) * bones + b]; };
            for (size_t b = 0; b < bones; ++b) (beyond[b] ? inner : outer) += mixed(b);
            for (size_t b = 0; b < bones; ++b) own[i * bones + b] = mixed(b) * (beyond[b] ? to / std::max(inner, 1e-6f) : (1.0f - to) / std::max(outer, 1e-6f));
            touched[i] = 1;
        }
    }
    int changed = 0;
    for (size_t i = 0; i < net.vertices.size(); ++i) {
        const size_t k = static_cast<size_t>(net.knot[i]);
        if (!touched[k]) continue;
        Weights w;
        for (size_t b = 0; b < bones; ++b)
            if (own[k * bones + b] > 1e-3f) w.push_back({static_cast<int>(b), own[k * bones + b]});
        if (w.empty()) continue;
        Trim(w, body.parents, bends);
        Write(w, *net.vertices[i]);
        ++changed;
    }
    return changed;
}

SkinRepairs RepairSkin(SkinnedModelData& data, RetargetBody& body) {
    SkinRepairs done;
    done.loose = BindLooseSkin(data, body);
    done.stray = FreeStraySkin(data, body);
    done.eased = EaseWeights(data, body);
    done.stiff = StiffenSmallPieces(data, body);
    done.soft  = SoftenCliffs(data, body);
    done.heels = SettleFootWeights(data, body);  // (after the easing, that would take the sole up the shin)
    done.twist = SpreadTwistWeights(data, body);
    return done;
}

int SettleFootWeights(SkinnedModelData& data, RetargetBody& body) {
    const std::vector<float> bends   = Bends(body);
    int                      changed = 0;
    for (int s = 0; s < 2; ++s) {
        const int calf = body.map.calf[s], foot = body.map.foot[s];
        if (calf < 0 || foot < 0) continue;
        const float ankle = body.rest[static_cast<size_t>(foot)].pos.y;
        const auto  shin  = [&](int b) { return b >= 0 && Under(body.parents, b, calf) && !Under(body.parents, b, foot); };
        const auto  high  = [&](const SkinnedVertex& v) { return glm::vec3(body.toBody * glm::vec4(v.Position, 1.0f)).y; };
        float       floor = ankle;
        for (const auto& mesh : data.SubMeshes)
            for (const SkinnedVertex& v : mesh.Vertices)
                for (int k = 0; k < MAX_BONE_INFLUENCE; ++k)
                    if (v.BoneWeights[k] > 0.0f && v.BoneIds[k] >= 0 && Under(body.parents, v.BoneIds[k], calf)) floor = std::min(floor, high(v));
        if (ankle - floor < 1e-4f) continue;
        for (auto& mesh : data.SubMeshes)
            for (SkinnedVertex& v : mesh.Vertices) {
                const float down = std::clamp(2.0f * (ankle - high(v)) / (ankle - floor), 0.0f, 1.0f), share = down * down * (3.0f - 2.0f * down);
                Weights     w;
                float       moved = 0.0f;
                for (int k = 0; k < MAX_BONE_INFLUENCE; ++k) {
                    if (v.BoneIds[k] < 0 || v.BoneWeights[k] <= 0.0f) continue;
                    const float off = shin(v.BoneIds[k]) ? share * v.BoneWeights[k] : 0.0f;
                    Add(w, v.BoneIds[k], v.BoneWeights[k] - off), Add(w, foot, off);
                    moved += off;
                }
                if (moved < 1e-4f) continue;
                Trim(w, body.parents, bends);
                Write(w, v);
                ++changed;
            }
    }
    if (changed > 0) RetargetBody::FromModel(data, 0.0f, body);
    return changed;
}

namespace {

constexpr float kLeastSize = 0.2f, kMostSize = 3.0f;  // times: past these the skin folds or tears

// The child with the most bones under it, one that is not on the bone itself. -1: none.
int LongestChild(const RetargetBody& body, int bone) {
    int            next = -1;
    std::ptrdiff_t most = 0;
    for (int c = 0; c < body.Count(); ++c) {
        if (body.parents[static_cast<size_t>(c)] != bone || Between(body, c, bone) < 1e-4f) continue;
        const std::ptrdiff_t under = std::count_if(body.order.begin(), body.order.end(), [&](int b) { return Under(body.parents, b, c); });
        if (under > most) most = under, next = c;
    }
    return next;
}

// Which way a bone goes: a hand to its middle knuckle, a limb or the trunk to the next joint of its
// chain (the child with the most bones under it), the last of a chain on from the one above it.
glm::vec3 AlongBone(const RetargetBody& body, int bone) {
    const auto at   = [&](int b) { return body.rest[static_cast<size_t>(b)].pos; };
    int        next = -1;
    for (int side = 0; side < 2; ++side)
        if (bone == body.map.hand[side] && !body.map.finger[side][2].empty()) next = body.map.finger[side][2][0];
    if (next < 0) next = LongestChild(body, bone);
    const int       above = body.parents[static_cast<size_t>(bone)];
    const glm::vec3 way   = next >= 0 ? at(next) - at(bone) : above >= 0 ? at(bone) - at(above) : glm::vec3(0.0f);
    return glm::length(way) > 1e-5f ? glm::normalize(way) : glm::vec3(0.0f, 1.0f, 0.0f);
}

// The bind pose drawn out: what each bone does to the skin on it (about its joint) and to where the
// joints under it are.
void Redraw(SkinnedModelData& data, RetargetBody& body, const std::vector<glm::mat3>& draw) {
    const HumanoidJoints&  m = body.map;
    const size_t           n = body.rest.size();
    std::vector<glm::vec3> to(n);
    for (int b : body.order) {
        const size_t i = static_cast<size_t>(b);
        const int    p = body.parents[i];
        to[i] = p < 0 ? body.rest[i].pos : to[static_cast<size_t>(p)] + draw[static_cast<size_t>(p)] * (body.rest[i].pos - body.rest[static_cast<size_t>(p)].pos);
    }
    // The feet stay on the ground the file has: longer legs lift the rest.
    float lift = 0.0f;
    for (int s = 0; s < 2; ++s) lift += 0.5f * (body.rest[static_cast<size_t>(m.foot[s])].pos.y - to[static_cast<size_t>(m.foot[s])].y);
    for (int b : body.order)
        for (int up = b; up >= 0; up = body.parents[static_cast<size_t>(up)])
            if (up == m.hips) {
                to[static_cast<size_t>(b)].y += lift;
                break;
            }

    const glm::mat4 back = glm::inverse(body.toBody);
    const glm::mat3 turn = glm::mat3(body.toBody), turnBack = glm::mat3(back);
    data.Bounds.Min = glm::vec3(1e30f), data.Bounds.Max = glm::vec3(-1e30f);
    for (auto& mesh : data.SubMeshes) {
        for (SkinnedVertex& v : mesh.Vertices) {
            const glm::vec3 p = glm::vec3(body.toBody * glm::vec4(v.Position, 1.0f));
            glm::vec3       at(0.0f);
            glm::mat3       skin(0.0f);
            float           total = 0.0f;
            for (int k = 0; k < MAX_BONE_INFLUENCE; ++k) {
                const int b = v.BoneIds[k];
                if (b < 0 || b >= static_cast<int>(n) || v.BoneWeights[k] <= 0.0f) continue;
                at += v.BoneWeights[k] * (to[static_cast<size_t>(b)] + draw[static_cast<size_t>(b)] * (p - body.rest[static_cast<size_t>(b)].pos));
                skin += v.BoneWeights[k] * draw[static_cast<size_t>(b)];
                total += v.BoneWeights[k];
            }
            if (total > 0.0f) {
                v.Position           = glm::vec3(back * glm::vec4(at / total, 1.0f));
                const glm::mat3 flat = turnBack * (skin / total) * turn;
                const auto      unit = [](const glm::vec3& d, const glm::vec3& was) { return glm::length(d) > 1e-8f ? glm::normalize(d) : was; };
                v.Normal             = unit(glm::transpose(glm::inverse(flat)) * v.Normal, v.Normal);
                v.Tangent            = unit(flat * v.Tangent, v.Tangent);
                v.Bitangent          = unit(flat * v.Bitangent, v.Bitangent);
            }
            data.Bounds.Min = glm::min(data.Bounds.Min, v.Position);
            data.Bounds.Max = glm::max(data.Bounds.Max, v.Position);
        }
    }
    std::vector<glm::mat4> bind(n);
    for (size_t i = 0; i < n; ++i) {
        bind[i]                    = glm::inverse(data.Bones[i].OffsetMatrix);
        bind[i][3]                 = back * glm::vec4(to[i], 1.0f);
        data.Bones[i].OffsetMatrix = glm::inverse(bind[i]);
    }
    for (size_t i = 0; i < n; ++i) {
        const int p                  = data.Bones[i].ParentIndex;
        data.Bones[i].LocalTransform = glm::inverse(p >= 0 ? bind[static_cast<size_t>(p)] : data.GlobalInverseTransform) * bind[i];
    }
    RetargetBody::FromModel(data, 0.0f, body);
}

}  // namespace

void FitProportions(SkinnedModelData& data, RetargetBody& body, const RetargetBody& reference, const ProportionFit& fit) {
    const HumanoidJoints& m = body.map;
    const HumanoidJoints& r = reference.map;
    const size_t          n = body.rest.size();
    if (n == 0 || data.Bones.size() != n || r.hips < 0) return;

    // What each bone does to the skin on it: drawn out along its own length, about its joint.
    std::vector<glm::mat3> draw(n, glm::mat3(1.0f));
    std::vector<char>      own(n, 0);  // a part of its own; the others go with their parent
    const auto             keep = [&](int b) {
        if (b >= 0) own[static_cast<size_t>(b)] = 1;
    };
    const auto along = [&](int b, int to, float times) {
        if (b < 0 || to < 0) return;
        const glm::vec3 d = body.rest[static_cast<size_t>(to)].pos - body.rest[static_cast<size_t>(b)].pos;
        keep(b);
        if (glm::length(d) < 1e-6f) return;
        const glm::vec3 u            = glm::normalize(d);
        draw[static_cast<size_t>(b)] = glm::mat3(1.0f) + (times - 1.0f) * glm::outerProduct(u, u);
    };
    const auto limb = [&](int b, int to, int rb, int rto, float amount, float by = 1.0f) { along(b, to, glm::mix(1.0f, by * Between(reference, rb, rto) / std::max(Between(body, b, to), 1e-5f), amount)); };
    keep(m.hips);
    for (int b : m.neck) keep(b);
    if (!m.spine.empty() && !m.neck.empty() && !r.spine.empty() && !r.neck.empty()) {
        const auto path = [](const RetargetBody& b) {
            float l = Between(b, b.map.hips, b.map.spine[0]);
            for (size_t i = 0; i + 1 < b.map.spine.size(); ++i) l += Between(b, b.map.spine[i], b.map.spine[i + 1]);
            return l + Between(b, b.map.chest, b.map.neck[0]);
        };
        // (The pelvis keeps its size: the rest of the trunk takes the whole difference.)
        const float low = Between(body, m.hips, m.spine[0]), have = path(body), want = glm::mix(have, path(reference), fit.trunk);
        const float times = std::max((want - low) / std::max(have - low, 1e-5f), 0.1f);
        for (size_t i = 0; i < m.spine.size(); ++i) along(m.spine[i], i + 1 < m.spine.size() ? m.spine[i + 1] : m.neck[0], times);
    }
    for (int s = 0; s < 2; ++s) {
        if (m.clavicle[s] != m.chest) limb(m.clavicle[s], m.upperArm[s], r.clavicle[s], r.upperArm[s], fit.trunk);
        limb(m.upperArm[s], m.lowerArm[s], r.upperArm[s], r.lowerArm[s], fit.arms);
        limb(m.lowerArm[s], m.hand[s], r.lowerArm[s], r.hand[s], fit.arms);
        // The legs so long that the hip joints stand as high: ankles are not all as high over the sole.
        const auto  over  = [s](const RetargetBody& b, int joint) { return b.rest[static_cast<size_t>(joint)].pos.y - b.rest[static_cast<size_t>(b.map.foot[s])].pos.y - b.SoleOf(s).ball.y; };
        const float hip   = over(reference, r.thigh[s]);
        const float times = std::clamp((hip - over(body, m.foot[s])) / std::max(hip - over(reference, r.foot[s]), 1e-4f), 0.5f, 1.5f);
        limb(m.thigh[s], m.calf[s], r.thigh[s], r.calf[s], fit.legs, times);
        limb(m.calf[s], m.foot[s], r.calf[s], r.foot[s], fit.legs, times);
        keep(m.hand[s]), keep(m.foot[s]);
    }
    for (int b : body.order) {
        const size_t i = static_cast<size_t>(b);
        if (body.parents[i] >= 0 && !own[i]) draw[i] = draw[static_cast<size_t>(body.parents[i])];
    }
    Redraw(data, body, draw);
}

void SizeBones(SkinnedModelData& data, RetargetBody& body, const std::vector<BoneSize>& sizes) {
    const size_t           n = body.rest.size();
    std::vector<glm::mat3> draw(n, glm::mat3(1.0f));
    bool                   any = false;
    if (n == 0 || data.Bones.size() != n || body.map.hips < 0) return;
    for (int b : body.order) {
        const size_t i = static_cast<size_t>(b);
        if (body.parents[i] >= 0) draw[i] = draw[static_cast<size_t>(body.parents[i])];
        for (const BoneSize& s : sizes) {
            if (body.Find(s.bone) != b || (s.length == 1.0f && s.thickness == 1.0f)) continue;
            const float     length = std::clamp(s.length, kLeastSize, kMostSize), thickness = std::clamp(s.thickness, kLeastSize, kMostSize);
            const glm::vec3 u = AlongBone(body, b);
            draw[i]           = (glm::mat3(thickness) + (length - thickness) * glm::outerProduct(u, u)) * draw[i];
            any               = true;
        }
    }
    if (any) Redraw(data, body, draw);
}

int SpreadTwistWeights(SkinnedModelData& data, const RetargetBody& body) {
    const size_t      n = body.rest.size();
    std::vector<char> carries(n, 0);
    for (const auto& mesh : data.SubMeshes)
        for (const SkinnedVertex& v : mesh.Vertices)
            for (int k = 0; k < MAX_BONE_INFLUENCE; ++k)
                if (v.BoneIds[k] >= 0 && v.BoneIds[k] < static_cast<int>(n) && v.BoneWeights[k] > 0.0f) carries[static_cast<size_t>(v.BoneIds[k])] = 1;

    // Along each limb: who the skin follows, and where.
    struct Limb {
        glm::vec3                          from{0.0f}, way{0.0f};  // way: over the length squared
        std::vector<std::pair<float, int>> at;
        bool                               upper = false, has = false;
    };
    std::map<int, Limb> limbs;
    for (int b = 0; b < static_cast<int>(n); ++b) {
        int   driver = -1, tip = -1;
        float share = 0.0f;
        if (!TwistShare(body, b, driver, tip, share)) continue;
        const int limb = body.parents[static_cast<size_t>(b)];
        Limb&     l    = limbs[limb];
        l.upper        = driver == limb;
        l.has          = l.has || carries[static_cast<size_t>(b)];
        l.from         = body.rest[static_cast<size_t>(limb)].pos;
        const glm::vec3 d = body.rest[static_cast<size_t>(tip)].pos - l.from;
        l.way          = d / std::max(glm::dot(d, d), 1e-8f);
        l.at.push_back({l.upper ? share + 1.0f : share, b});
    }
    for (auto& [bone, l] : limbs) {
        l.at.push_back({l.upper ? 1.0f : 0.0f, bone});
        std::sort(l.at.begin(), l.at.end());
    }
    const std::vector<float> bends   = Bends(body);
    int                      changed = 0;
    for (auto& mesh : data.SubMeshes) {
        for (SkinnedVertex& v : mesh.Vertices) {
            Weights w;
            bool    any = false;
            for (int k = 0; k < MAX_BONE_INFLUENCE; ++k) {
                if (v.BoneIds[k] < 0 || v.BoneWeights[k] <= 0.0f) continue;
                const auto l = limbs.find(v.BoneIds[k]);
                if (l == limbs.end() || l->second.has) {
                    Add(w, v.BoneIds[k], v.BoneWeights[k]);
                    continue;
                }
                const auto&     at = l->second.at;
                const glm::vec3 p  = glm::vec3(body.toBody * glm::vec4(v.Position, 1.0f));
                const float     t  = std::clamp(glm::dot(p - l->second.from, l->second.way), at.front().first, at.back().first);
                size_t          i  = 0;
                while (i + 2 < at.size() && at[i + 1].first < t) ++i;
                const float f = at.size() < 2 ? 0.0f : std::clamp((t - at[i].first) / std::max(at[i + 1].first - at[i].first, 1e-5f), 0.0f, 1.0f);
                Add(w, at[i].second, v.BoneWeights[k] * (1.0f - f));
                if (at.size() > 1) Add(w, at[i + 1].second, v.BoneWeights[k] * f);
                any = true;
            }
            if (!any) continue;
            Trim(w, body.parents, bends);
            Write(w, v);
            ++changed;
        }
    }
    return changed;
}

}  // namespace se::anim
