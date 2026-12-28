#include "engine/renderer/MeshLod.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <unordered_map>

#include "engine/core/DiskCache.h"
#include "engine/core/LoadProfile.h"
#include "meshoptimizer.h"

#include <glm.hpp>

namespace se {

namespace {

// The levels are kept in the DiskCache, keyed by everything they are made from. Raise this when
// what Build or Thin makes changes for the same input: an edit of BuildUncached or ThinUncached
// below. The meshoptimizer version is in the key on its own.
constexpr uint32_t kCacheVersion = 4;
constexpr int      kMeshopt      = MESHOPTIMIZER_VERSION;

// The bytes of `count` elements of `size` bytes, `stride` bytes apart.
void AddStrided(Hasher& h, const void* first, size_t count, size_t stride, size_t size) {
    if (!first || count == 0) return;
    h.Add(first, (count - 1) * stride + size);
}

}  // namespace

std::vector<MeshLodLevel> MeshLod::Build(const float* positions, size_t vertexCount, size_t stride, const uint32_t* indices, size_t indexCount, const MeshLodOptions& options) {
    SE_LOAD_SCOPE("MeshLod::Build");
    if (!positions || !indices || vertexCount < 3 || indexCount < 3) return {};
    Hasher key;
    key.Pod(kMeshopt).Pod(vertexCount).Pod(stride).Pod(indexCount).Vec(options.Ratios).Pod(options.MaxError).Pod(options.LockBorder);
    AddStrided(key, positions, vertexCount, stride, 3 * sizeof(float));
    key.Add(indices, indexCount * sizeof(uint32_t));
    if (options.Normals && options.NormalStride > 0) {
        key.Pod(options.NormalStride).Pod(options.NormalWeight);
        AddStrided(key, options.Normals, vertexCount, options.NormalStride, 3 * sizeof(float));
    }
    if (options.Extra && options.ExtraStride > 0 && options.ExtraCount > 0) {
        key.Pod(options.ExtraStride).Pod(options.ExtraCount).Pod(options.ExtraWeight);
        AddStrided(key, options.Extra, vertexCount, options.ExtraStride, static_cast<size_t>(options.ExtraCount) * sizeof(float));
    }
    key.Pod(options.MaxVolumeLoss).Pod(options.PruneFrom).Pod(options.VolumeLossGrowth).Pod(options.CautionFrom).Pod(options.Caution);
    if (CacheBlob blob = DiskCache::Open("meshlod", kCacheVersion, key.Value())) {
        SE_LOAD_SCOPE("MeshLod::Build cache read");
        BlobReader                in(blob.Data(), blob.Size());
        std::vector<MeshLodLevel> levels;
        uint32_t                  n = 0;
        in.Pod(n);
        for (uint32_t i = 0; i < n && in.Ok(); ++i) {
            MeshLodLevel l;
            in.Pod(l.Error), in.Vec(l.Indices);
            levels.push_back(std::move(l));
        }
        if (in.AtEnd()) {
            DiskCache::Tally(blob.Data(), blob.Size());
            return levels;
        }
    }
    std::vector<MeshLodLevel> levels = BuildUncached(positions, vertexCount, stride, indices, indexCount, options);
    BlobWriter out;
    out.Pod(static_cast<uint32_t>(levels.size()));
    for (const MeshLodLevel& l : levels) out.Pod(l.Error), out.Vec(l.Indices);
    DiskCache::Tally(out.bytes.data(), out.bytes.size());
    DiskCache::Write("meshlod", kCacheVersion, key.Value(), out.bytes.data(), out.bytes.size());
    return levels;
}

std::vector<MeshThinLevel> MeshLod::Thin(const float* positions, size_t vertexCount, size_t stride, const uint32_t* indices, size_t indexCount,
                                         const std::vector<float>& keeps, float maxGrowth) {
    SE_LOAD_SCOPE("MeshLod::Thin");
    if (!positions || !indices || vertexCount < 3 || indexCount < 3) return {};
    Hasher key;
    key.Pod(kMeshopt).Pod(vertexCount).Pod(stride).Pod(indexCount).Vec(keeps).Pod(maxGrowth);
    AddStrided(key, positions, vertexCount, stride, 3 * sizeof(float));
    key.Add(indices, indexCount * sizeof(uint32_t));
    if (CacheBlob blob = DiskCache::Open("meshthin", kCacheVersion, key.Value())) {
        SE_LOAD_SCOPE("MeshLod::Thin cache read");
        BlobReader                 in(blob.Data(), blob.Size());
        std::vector<MeshThinLevel> levels;
        uint32_t                   n = 0;
        in.Pod(n);
        for (uint32_t i = 0; i < n && in.Ok(); ++i) {
            MeshThinLevel l;
            in.Pod(l.Keep), in.Pod(l.Error), in.Vec(l.Vertices), in.Vec(l.Positions), in.Vec(l.Indices);
            levels.push_back(std::move(l));
        }
        if (in.AtEnd()) {
            DiskCache::Tally(blob.Data(), blob.Size());
            return levels;
        }
    }
    std::vector<MeshThinLevel> levels = ThinUncached(positions, vertexCount, stride, indices, indexCount, keeps, maxGrowth);
    BlobWriter out;
    out.Pod(static_cast<uint32_t>(levels.size()));
    for (const MeshThinLevel& l : levels) out.Pod(l.Keep), out.Pod(l.Error), out.Vec(l.Vertices), out.Vec(l.Positions), out.Vec(l.Indices);
    DiskCache::Tally(out.bytes.data(), out.bytes.size());
    DiskCache::Write("meshthin", kCacheVersion, key.Value(), out.bytes.data(), out.bytes.size());
    return levels;
}

namespace {
// Which vertices lie on a closed part of the mesh: a part (what its triangles join up through
// vertices in the same place) every edge of which has a triangle on each side. A character is
// such parts and a few open ones (a cap, a card); only the closed ones enclose a volume.
std::vector<uint8_t> ClosedVertices(const float* positions, size_t vertexCount, size_t stride, const uint32_t* indices, size_t indexCount) {
    std::vector<uint32_t> welded(indexCount);
    meshopt_generateShadowIndexBuffer(welded.data(), indices, indexCount, positions, vertexCount, 3 * sizeof(float), stride);
    std::vector<uint32_t> weldOf(vertexCount, UINT32_MAX), parent(vertexCount);
    std::iota(parent.begin(), parent.end(), 0u);
    for (size_t i = 0; i < indexCount; ++i) weldOf[indices[i]] = welded[i];
    auto find = [&](uint32_t v) {
        while (parent[v] != v) v = parent[v] = parent[parent[v]];
        return v;
    };
    std::unordered_map<uint64_t, int> edges;
    edges.reserve(indexCount);
    for (size_t i = 0; i + 2 < indexCount; i += 3) {
        for (int k = 0; k < 3; ++k) {
            const uint32_t a = welded[i + static_cast<size_t>(k)], b = welded[i + static_cast<size_t>((k + 1) % 3)];
            if (a == b) continue;
            parent[find(a)] = find(b);
            // One way round adds, the other takes away: a closed surface leaves every edge at nought.
            edges[(static_cast<uint64_t>(std::min(a, b)) << 32) | std::max(a, b)] += a < b ? 1 : -1;
        }
    }
    std::vector<uint8_t> open(vertexCount, 0), closed(vertexCount, 0);
    for (const auto& [edge, n] : edges) {
        if (n != 0) open[find(static_cast<uint32_t>(edge >> 32))] = 1;
    }
    for (size_t v = 0; v < vertexCount; ++v) closed[v] = weldOf[v] != UINT32_MAX && !open[find(weldOf[v])];
    return closed;
}
// The volume the triangles on closed parts enclose.
double EnclosedBy(const float* positions, size_t stride, const uint32_t* indices, size_t indexCount, const std::vector<uint8_t>& closed) {
    auto at = [&](uint32_t i) {
        const float* p = reinterpret_cast<const float*>(reinterpret_cast<const unsigned char*>(positions) + static_cast<size_t>(i) * stride);
        return glm::dvec3(p[0], p[1], p[2]);
    };
    double v = 0.0;
    for (size_t i = 0; i + 2 < indexCount; i += 3) {
        if (!closed[indices[i]]) continue;
        v += glm::dot(at(indices[i]), glm::cross(at(indices[i + 1]), at(indices[i + 2])));
    }
    return std::abs(v) / 6.0;
}
}  // namespace

float MeshLod::VolumeKept(const float* positions, size_t vertexCount, size_t stride, const uint32_t* indices, size_t indexCount, const uint32_t* level, size_t levelCount) {
    if (!positions || !indices || !level || vertexCount < 3) return 1.0f;
    const std::vector<uint8_t> closed = ClosedVertices(positions, vertexCount, stride, indices, indexCount);
    const double               whole  = EnclosedBy(positions, stride, indices, indexCount, closed);
    return whole > 0.0 ? static_cast<float>(EnclosedBy(positions, stride, level, levelCount, closed) / whole) : 1.0f;
}

std::vector<MeshLodLevel> MeshLod::BuildUncached(const float* positions, size_t vertexCount, size_t stride, const uint32_t* indices, size_t indexCount,
                                                 const MeshLodOptions& options) {
    SE_LOAD_SCOPE("MeshLod::Build (simplify)");
    std::vector<MeshLodLevel> levels;
    if (!positions || !indices || vertexCount < 3 || indexCount < 3) return levels;
    const float scale = meshopt_simplifyScale(positions, vertexCount, stride);
    // What a collapse is weighed by besides where the vertices are: the normals, then the extras.
    const bool         normals = options.Normals && options.NormalStride > 0;
    const bool         extras  = options.Extra && options.ExtraStride > 0 && options.ExtraCount > 0;
    const int          count   = std::min((normals ? 3 : 0) + (extras ? options.ExtraCount : 0), 32);
    std::vector<float> attributes, weights;
    if (count > 0) {
        attributes.resize(vertexCount * static_cast<size_t>(count));
        for (size_t v = 0; v < vertexCount; ++v) {
            float* out = &attributes[v * static_cast<size_t>(count)];
            int    k   = 0;
            if (normals) {
                const float* n = reinterpret_cast<const float*>(reinterpret_cast<const unsigned char*>(options.Normals) + v * options.NormalStride);
                out[k++] = n[0], out[k++] = n[1], out[k++] = n[2];
            }
            if (extras) {
                const float* e = reinterpret_cast<const float*>(reinterpret_cast<const unsigned char*>(options.Extra) + v * options.ExtraStride);
                for (int i = 0; i < options.ExtraCount && k < count; ++i) out[k++] = e[i];
            }
        }
        for (int k = 0; k < count; ++k) weights.push_back(normals && k < 3 ? options.NormalWeight : options.ExtraWeight);
    }
    // The volume is watched only where there is one to watch.
    const std::vector<uint8_t> closed = options.MaxVolumeLoss > 0.0f ? ClosedVertices(positions, vertexCount, stride, indices, indexCount) : std::vector<uint8_t>();
    const double               whole  = closed.empty() ? 0.0 : EnclosedBy(positions, stride, indices, indexCount, closed);
    const bool                 watch  = whole > 0.0;
    std::vector<uint32_t> work(indexCount);
    size_t                before = indexCount;
    int                   number = 0;
    for (float ratio : options.Ratios) {
        const size_t target = std::max<size_t>(static_cast<size_t>(static_cast<double>(indexCount) * std::clamp(ratio, 0.0f, 1.0f)) / 3 * 3, 3);
        const int    here   = number++;
        if (target >= before) continue;
        const unsigned int flags = (options.LockBorder ? meshopt_SimplifyLockBorder : 0u) | (options.PruneFrom >= 0 && here >= options.PruneFrom ? meshopt_SimplifyPrune : 0u);
        float  error = 0.0f, limit = options.MaxError;
        size_t got   = 0;
        // Every level from the original, not from the level before it: the errors do not add up.
        for (int attempt = 0; attempt < 6; ++attempt) {
            if (count > 0) {
                got = meshopt_simplifyWithAttributes(work.data(), indices, indexCount, positions, vertexCount, stride, attributes.data(), static_cast<size_t>(count) * sizeof(float),
                                                     weights.data(), static_cast<size_t>(count), nullptr, target, limit, flags, &error);
            } else {
                got = meshopt_simplify(work.data(), indices, indexCount, positions, vertexCount, stride, target, limit, flags, &error);
            }
            if (!watch || whole <= 0.0 || got < 3) break;
            const double kept = EnclosedBy(positions, stride, work.data(), got, closed) / whole;
            if (std::abs(1.0 - kept) <= static_cast<double>(options.VolumeLossAt(here))) break;
            limit *= 0.5f;  // it caved in (or swelled): allow less, and take what triangles that leaves
        }
        // Worth having only if it is a good deal smaller than the one before.
        if (got < 3 || static_cast<double>(got) > static_cast<double>(before) * 0.85) break;
        MeshLodLevel level;
        level.Indices.resize(got);
        meshopt_optimizeVertexCache(level.Indices.data(), work.data(), got, vertexCount);
        level.Error = error * scale * (options.CautionFrom >= 0 && here >= options.CautionFrom ? std::max(options.Caution, 1.0f) : 1.0f);
        // (Errors grow with the level: Select leans on it.)
        if (!levels.empty()) level.Error = std::max(level.Error, levels.back().Error);
        levels.push_back(std::move(level));
        before = got;
    }
    return levels;
}

std::vector<MeshThinLevel> MeshLod::ThinUncached(const float* positions, size_t vertexCount, size_t stride, const uint32_t* indices, size_t indexCount,
                                                 const std::vector<float>& keeps, float maxGrowth) {
    SE_LOAD_SCOPE("MeshLod::Thin (pieces)");
    std::vector<MeshThinLevel> levels;
    if (!positions || !indices || vertexCount < 3 || indexCount < 3) return levels;
    auto P = [&](size_t v) {
        const float* p = reinterpret_cast<const float*>(reinterpret_cast<const char*>(positions) + v * stride);
        return glm::vec3(p[0], p[1], p[2]);
    };
    // The pieces: vertices joined by a triangle, or lying in the same place.
    std::vector<uint32_t> root(vertexCount);
    std::iota(root.begin(), root.end(), 0u);
    auto find = [&](uint32_t v) {
        while (root[v] != v) root[v] = root[root[v]], v = root[v];
        return v;
    };
    auto join = [&](uint32_t a, uint32_t b) {
        a = find(a), b = find(b);
        if (a != b) root[std::max(a, b)] = std::min(a, b);
    };
    for (size_t t = 0; t + 2 < indexCount; t += 3) join(indices[t], indices[t + 1]), join(indices[t], indices[t + 2]);
    {
        std::unordered_map<uint64_t, uint32_t> seen;
        seen.reserve(vertexCount);
        for (size_t v = 0; v < vertexCount; ++v) {
            const glm::vec3 p = P(v);
            uint32_t        q[3];
            for (int k = 0; k < 3; ++k) q[k] = static_cast<uint32_t>(static_cast<int32_t>(std::floor(p[k] * 1e5f)));
            const uint64_t key = (static_cast<uint64_t>(q[0]) * 73856093ull) ^ (static_cast<uint64_t>(q[1]) * 19349663ull << 1) ^ (static_cast<uint64_t>(q[2]) * 83492791ull << 2);
            auto           it  = seen.find(key);
            if (it == seen.end()) seen.emplace(key, static_cast<uint32_t>(v));
            else if (P(it->second) == p) join(static_cast<uint32_t>(v), it->second);
        }
    }
    // Each piece's middle and size; its own number (its first vertex) decides when it goes.
    std::unordered_map<uint32_t, uint32_t> pieceOf;
    std::vector<glm::vec3>                 middle;
    std::vector<float>                     radius, draw;
    std::vector<uint32_t>                  count, piece(vertexCount);
    for (size_t v = 0; v < vertexCount; ++v) {
        const uint32_t r  = find(static_cast<uint32_t>(v));
        auto           it = pieceOf.find(r);
        if (it == pieceOf.end()) {
            it = pieceOf.emplace(r, static_cast<uint32_t>(middle.size())).first;
            middle.push_back(glm::vec3(0.0f)), radius.push_back(0.0f), count.push_back(0);
            uint32_t x = r * 0x9e3779b9u;
            x ^= x >> 16, x *= 0x7feb352du, x ^= x >> 15, x *= 0x846ca68bu, x ^= x >> 16;
            draw.push_back(static_cast<float>(x & 0xffffffu) / 16777216.0f);
        }
        piece[v] = it->second;
        middle[it->second] += P(v), ++count[it->second];
    }
    for (size_t i = 0; i < middle.size(); ++i) middle[i] /= static_cast<float>(std::max(count[i], 1u));
    for (size_t v = 0; v < vertexCount; ++v) radius[piece[v]] = std::max(radius[piece[v]], glm::length(P(v) - middle[piece[v]]));
    double meanRadius = 0.0;
    for (float r : radius) meanRadius += r;
    meanRadius /= static_cast<double>(std::max<size_t>(radius.size(), 1));
    for (float keep : keeps) {
        keep = std::clamp(keep, 0.001f, 1.0f);
        MeshThinLevel level;
        size_t        kept = 0;
        for (float d : draw) kept += d < keep;
        if (kept == 0) break;
        level.Keep          = static_cast<float>(kept) / static_cast<float>(draw.size());
        const float growth  = std::min(1.0f / std::sqrt(level.Keep), maxGrowth);
        level.Error         = static_cast<float>(meanRadius) * (growth - 1.0f);
        std::vector<int64_t> remap(vertexCount, -1);
        for (size_t t = 0; t + 2 < indexCount; t += 3) {
            if (draw[piece[indices[t]]] >= keep) continue;
            for (int k = 0; k < 3; ++k) {
                const uint32_t v = indices[t + k];
                if (remap[v] < 0) {
                    remap[v] = static_cast<int64_t>(level.Vertices.size());
                    level.Vertices.push_back(v);
                    const glm::vec3 c = middle[piece[v]], p = c + (P(v) - c) * growth;
                    level.Positions.insert(level.Positions.end(), {p.x, p.y, p.z});
                }
                level.Indices.push_back(static_cast<uint32_t>(remap[v]));
            }
        }
        if (level.Indices.empty()) break;
        levels.push_back(std::move(level));
    }
    return levels;
}

void MeshLod::OrderForReuse(std::vector<uint32_t>& indices) {
    static const bool on = [] {
        const char* v = std::getenv("SE_MESH_ORDER");
        return !(v && v[0] == '0');
    }();
    if (!on || indices.size() < 3) return;
    SE_LOAD_SCOPE("MeshLod::OrderForReuse");
    constexpr size_t kHeld      = 32;    // vertices a card is taken to have at hand, the oldest let go first
    constexpr float  kPoorOrder = 1.5f;  // times each vertex is run, on average, from which ordering pays
    const size_t        vertexCount = static_cast<size_t>(*std::max_element(indices.begin(), indices.end())) + 1;
    std::vector<size_t> ranAt(vertexCount, 0);  // (0: never)
    size_t              runs = 0, used = 0;
    for (uint32_t v : indices) {
        if (ranAt[v] != 0 && runs - ranAt[v] < kHeld) continue;
        used += ranAt[v] == 0;
        ranAt[v] = ++runs;
    }
    if (static_cast<float>(runs) < kPoorOrder * static_cast<float>(used)) return;
    meshopt_optimizeVertexCache(indices.data(), indices.data(), indices.size(), vertexCount);
}

float MeshLod::Pixels(float error, float distance, float fovY, float viewportHeight) {
    const float d = std::max(distance, 1e-4f);
    return error / d * (viewportHeight / (2.0f * std::tan(fovY * 0.5f)));
}

float MeshLod::Distance(float error, float fovY, float viewportHeight, float pixels) {
    return error * (viewportHeight / (2.0f * std::tan(fovY * 0.5f))) / std::max(pixels, 1e-4f);
}

int MeshLod::Select(const std::vector<float>& errors, float distance, float fovY, float viewportHeight, float pixels, int current) {
    const int n = static_cast<int>(errors.size());
    if (n == 0) return 0;
    auto pick = [&](float allowed) {
        int level = 0;
        for (int i = 1; i < n; ++i) {
            if (Pixels(errors[static_cast<size_t>(i)], distance, fovY, viewportHeight) <= allowed) level = i;
            else break;
        }
        return level;
    };
    const int want = pick(pixels);
    if (current < 0 || current >= n || want == current) return want;
    // Coarser only once it is clearly allowed; finer only once it is clearly needed.
    if (want > current) return std::max(current, pick(pixels * 0.8f));
    return std::min(current, pick(pixels * 1.2f));
}

}  // namespace se
