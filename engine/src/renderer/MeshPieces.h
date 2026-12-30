#pragma once
// MeshPieces.h - the separate pieces of a mesh: LeafVoxels.cpp and PlantBones.cpp tell leaves from
// wood by them.
#include <algorithm>
#include <cstdint>
#include <glm.hpp>
#include <numeric>
#include <vector>

namespace se::pieces {

struct Box {
    glm::vec3 lo{1e30f}, hi{-1e30f};
    void      Add(const glm::vec3& p) {
        lo = glm::min(lo, p), hi = glm::max(hi, p);
    }
    glm::vec3 Centre() const {
        return 0.5f * (lo + hi);
    }
};

// The separate pieces: triangles joined by a vertex, or by two in one place.
struct Pieces {
    std::vector<uint32_t> of;      // a triangle: its piece
    std::vector<float>    radius;  // a piece

    Pieces(const std::vector<glm::vec3>& at, const uint32_t* indices, size_t triangles) {
        const std::vector<uint32_t> place = Places(at);
        std::vector<uint32_t>       root(at.size());
        std::iota(root.begin(), root.end(), 0u);
        const auto find = [&](uint32_t v) {
            while (root[v] != v) root[v] = root[root[v]], v = root[v];
            return v;
        };
        for (size_t c = 0; c < 3 * triangles; c += 3)
            for (size_t k = 1; k < 3; ++k) {
                const uint32_t a = find(place[indices[c]]), b = find(place[indices[c + k]]);
                root[std::max(a, b)] = std::min(a, b);
            }
        std::vector<uint32_t> number(at.size(), 0xFFFFFFFFu);
        std::vector<Box>      boxes;
        of.resize(triangles);
        for (size_t t = 0; t < triangles; ++t) {
            uint32_t& n = number[find(place[indices[3 * t]])];
            if (n == 0xFFFFFFFFu) n = static_cast<uint32_t>(boxes.size()), boxes.emplace_back();
            of[t] = n;
            for (size_t k = 0; k < 3; ++k) boxes[n].Add(at[indices[3 * t + k]]);
        }
        for (const Box& b : boxes) radius.push_back(0.5f * glm::length(b.hi - b.lo));
    }

   private:
    // Each vertex's first in the same place.
    static std::vector<uint32_t> Places(const std::vector<glm::vec3>& at) {
        std::vector<uint32_t> order(at.size()), first(at.size());
        std::iota(order.begin(), order.end(), 0u);
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            const glm::vec3 &p = at[a], &q = at[b];
            return p.x != q.x ? p.x < q.x : p.y != q.y ? p.y < q.y : p.z != q.z ? p.z < q.z : a < b;
        });
        for (size_t i = 0; i < order.size(); ++i)
            first[order[i]] =
                i > 0 && at[order[i]] == at[order[i - 1]] ? first[order[i - 1]] : order[i];
        return first;
    }
};

}  // namespace se::pieces
