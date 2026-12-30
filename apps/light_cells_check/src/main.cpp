// light_cells_check: light_cells::Sort gives, word for word, what going through every cell with every sphere gives.
// Prints what sorting one view takes.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>

#include <gtc/matrix_transform.hpp>

#include "engine/renderer/LightCells.h"

namespace {

using namespace se::light_cells;

struct Box {
    glm::vec3 lo, hi;  // in the eye's axes
};

Box CellBox(int x, int y, int z, float px, float py) {
    const float step = std::log(kFar / kNear) / static_cast<float>(kZ);
    const float d0 = kNear * std::exp(step * static_cast<float>(z)), d1 = z == kZ - 1 ? 1e6f : kNear * std::exp(step * static_cast<float>(z + 1));
    const auto  side = [&](int cell, int of, float p, float& lo, float& hi) {
        const float a = (static_cast<float>(cell) / static_cast<float>(of) * 2.0f - 1.0f) / p, b = (static_cast<float>(cell + 1) / static_cast<float>(of) * 2.0f - 1.0f) / p;
        lo = std::min({a * d0, a * d1, b * d0, b * d1}), hi = std::max({a * d0, a * d1, b * d0, b * d1});
    };
    Box box;
    side(x, kX, px, box.lo.x, box.hi.x), side(y, kY, py, box.lo.y, box.hi.y);
    box.lo.z = -d1, box.hi.z = -d0;
    return box;
}

bool ConeReaches(const glm::vec3& tip, const glm::vec3& way, float cosHalf, const Box& b) {
    const glm::vec3 to     = (b.lo + b.hi) * 0.5f - tip;
    const float     radius = glm::length(b.hi - b.lo) * 0.5f, along = glm::dot(to, way);
    const float     aside  = std::sqrt(std::max(glm::dot(to, to) - along * along, 0.0f));
    return along > -radius && aside * cosHalf - along * std::sqrt(std::max(1.0f - cosHalf * cosHalf, 0.0f)) <= radius;
}

bool Reaches(const Box& cell, const glm::vec3& c, float r, const glm::vec3& way, float cosHalf, float px, float py) {
    const float ahead = -c.z;
    if (ahead + r <= kNear) return false;
    if (std::abs(c.x) * px - ahead > r * std::sqrt(px * px + 1.0f) || std::abs(c.y) * py - ahead > r * std::sqrt(py * py + 1.0f)) return false;
    const glm::vec3 d = c - glm::clamp(c, cell.lo, cell.hi);
    if (d.x * d.x + d.y * d.y + d.z * d.z > r * r) return false;
    return cosHalf <= 0.0f || ConeReaches(c, way, cosHalf, {glm::max(cell.lo, c - r), glm::min(cell.hi, c + r)});
}

struct Scene {
    glm::mat4              view, projection;
    std::vector<glm::vec4> spheres, cones;
};

Scene Make(int lamps, bool cones, std::mt19937& dice) {
    const auto any = [&](float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(dice); };
    const auto way = [&] { return glm::normalize(glm::vec3(any(-1, 1), any(-1, 1), any(-1, 1)) + 1e-4f); };
    Scene      s{glm::lookAt(glm::vec3(0.0f, 1.7f, 0.0f), way() * 5.0f, glm::vec3(0.0f, 1.0f, 0.0f)), glm::perspective(any(0.7f, 1.5f), 16.0f / 9.0f, 0.05f, 500.0f), {}, {}};
    for (int i = 0; i < lamps; ++i) {
        s.spheres.push_back(glm::vec4(any(-40, 40), any(-3, 8), any(-40, 40), i % 9 ? any(0.2f, 9.0f) : any(15.0f, 40.0f)));
        s.cones.push_back(cones && i % 3 ? glm::vec4(way(), any(0.05f, 0.9999f)) : glm::vec4(0.0f, 0.0f, 0.0f, -1.0f));
    }
    return s;
}

std::vector<uint32_t> Plainly(const Scene& s) {
    const float           px = s.projection[0][0], py = s.projection[1][1];
    std::vector<uint32_t> data(static_cast<size_t>(kX * kY * kZ) * 2);
    for (int cell = 0; cell < kX * kY * kZ; ++cell) {
        const Box box = CellBox(cell % kX, cell / kX % kY, cell / (kX * kY), px, py);
        data[static_cast<size_t>(cell) * 2] = static_cast<uint32_t>(data.size());
        for (size_t i = 0; i < s.spheres.size(); ++i) {
            const glm::vec3 c = glm::vec3(s.view * glm::vec4(glm::vec3(s.spheres[i]), 1.0f)), way = glm::vec3(s.view * glm::vec4(glm::vec3(s.cones[i]), 0.0f));
            if (Reaches(box, c, s.spheres[i].w, way, s.cones[i].w, px, py)) data.push_back(static_cast<uint32_t>(i)), ++data[static_cast<size_t>(cell) * 2 + 1];
        }
    }
    return data;
}

}  // namespace

int main() {
    std::mt19937 dice(3);
    int          wrong = 0;
    for (const int lamps : {0, 1, 24, 130, 700}) {
        int    same = 0;
        size_t most = 0;
        double took = 0.0;
        for (int k = 0; k < 40; ++k) {
            const Scene           s = Make(lamps, k % 2 == 0, dice);
            std::vector<uint32_t> data;
            Sort(s.view, s.projection, s.spheres, &s.cones, data);  // (its room made)
            const auto start = std::chrono::steady_clock::now();
            Sort(s.view, s.projection, s.spheres, &s.cones, data);
            took += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
            same += data == Plainly(s) ? 1 : 0;
            most = std::max(most, data.size() - static_cast<size_t>(kX * kY * kZ) * 2);
        }
        wrong += same == 40 ? 0 : 1;
        std::printf("%s %3d lamps: %d of 40 views the same, up to %zu in the lists, %.0f us a view\n", same == 40 ? "ok  " : "FAIL", lamps, same, most, took / 40);
    }
    return wrong;
}
