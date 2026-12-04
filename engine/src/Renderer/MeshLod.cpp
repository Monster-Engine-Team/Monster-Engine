#include "engine/renderer/MeshLod.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <unordered_map>

#include "meshoptimizer.h"

#include <glm.hpp>

namespace se {

std::vector<MeshLodLevel> MeshLod::Build(const float* positions, size_t vertexCount, size_t stride, const uint32_t* indices, size_t indexCount, const MeshLodOptions& options) {
    std::vector<MeshLodLevel> levels;
    if (!positions || !indices || vertexCount < 3 || indexCount < 3) return levels;
    const float           scale = meshopt_simplifyScale(positions, vertexCount, stride);
    const unsigned int    flags = options.LockBorder ? meshopt_SimplifyLockBorder : 0u;
    const float           weights[3] = {options.NormalWeight, options.NormalWeight, options.NormalWeight};
    std::vector<uint32_t> work(indexCount);
    size_t                before = indexCount;
    for (float ratio : options.Ratios) {
        const size_t target = std::max<size_t>(static_cast<size_t>(static_cast<double>(indexCount) * std::clamp(ratio, 0.0f, 1.0f)) / 3 * 3, 3);
        if (target >= before) continue;
        float  error = 0.0f;
        size_t got   = 0;
        // Every level from the original, not from the level before it: the errors do not add up.
        if (options.Normals && options.NormalStride > 0) {
            got = meshopt_simplifyWithAttributes(work.data(), indices, indexCount, positions, vertexCount, stride, options.Normals, options.NormalStride, weights, 3, nullptr, target,
                                                 options.MaxError, flags, &error);
        } else {
            got = meshopt_simplify(work.data(), indices, indexCount, positions, vertexCount, stride, target, options.MaxError, flags, &error);
        }
        // Worth having only if it is a good deal smaller than the one before.
        if (got < 3 || static_cast<double>(got) > static_cast<double>(before) * 0.85) break;
        MeshLodLevel level;
        level.Indices.resize(got);
        meshopt_optimizeVertexCache(level.Indices.data(), work.data(), got, vertexCount);
        level.Error = error * scale;
        // (Errors grow with the level: Select leans on it.)
        if (!levels.empty()) level.Error = std::max(level.Error, levels.back().Error);
        levels.push_back(std::move(level));
        before = got;
    }
    return levels;
}

std::vector<MeshThinLevel> MeshLod::Thin(const float* positions, size_t vertexCount, size_t stride, const uint32_t* indices, size_t indexCount,
                                         const std::vector<float>& keeps, float maxGrowth) {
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
