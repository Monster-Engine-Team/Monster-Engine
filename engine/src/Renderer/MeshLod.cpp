#include "engine/renderer/MeshLod.h"

#include <algorithm>
#include <cmath>

#include "meshoptimizer.h"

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
