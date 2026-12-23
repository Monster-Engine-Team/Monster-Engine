#pragma once

#include <glad/glad.h>
#include <charconv>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <glm.hpp>

namespace lab {

/** @brief Two-sided opaque occluders in normalized room coordinates for the thin-wall experiment. */
struct Occluders {
    static constexpr size_t kMaxTriangles = 48;
    std::vector<glm::vec4> vertices;

    bool Load(const std::string& path) {
        std::ifstream file(path);
        if (!file) return false;
        std::vector<glm::vec4> points, triangles;
        std::string line, token;
        while (std::getline(file, line)) {
            std::istringstream row(line);
            if (!(row >> token)) continue;
            if (token == "v") {
                glm::vec4 p(1.0f);
                if (!(row >> p.x >> p.y >> p.z) || points.size() >= 65536) return false;
                for (int i = 0; i < 3; ++i)
                    if (!std::isfinite(p[i]) || p[i] < 0.0f || p[i] > 1.0f) return false;
                points.push_back(p);
            } else if (token == "f") {
                if (triangles.size() >= 3 * kMaxTriangles) return false;
                for (int i = 0; i < 3; ++i) {
                    if (!(row >> token)) return false;
                    int index = 0;
                    const char* end = token.data() + token.size();
                    const auto result = std::from_chars(token.data(), end, index);
                    if (result.ec != std::errc{} || (result.ptr != end && *result.ptr != '/')) return false;
                    if (index < 0) index += static_cast<int>(points.size()) + 1;
                    if (index < 1 || static_cast<size_t>(index) > points.size()) return false;
                    triangles.push_back(points[index - 1]);
                }
                if (row >> token && token[0] != '#') return false;
                const auto* v = triangles.data() + triangles.size() - 3;
                if (glm::length(glm::cross(glm::vec3(v[1] - v[0]), glm::vec3(v[2] - v[0]))) < 1e-8f) return false;
            }
        }
        if (file.bad() || triangles.empty()) return false;
        vertices.swap(triangles);
        return true;
    }

    void Wall() {
        vertices = {{0.5f, 0, 0, 1}, {0.5f, 1, 0, 1}, {0.5f, 1, 1, 1},
                    {0.5f, 0, 0, 1}, {0.5f, 1, 1, 1}, {0.5f, 0, 1, 1}};
    }

    void Bind(unsigned program, int phase) const {
        if (!program) return;
        glUniform1i(glGetUniformLocation(program, "uTriangles"), static_cast<int>(vertices.size() / 3));
        if (vertices.empty()) return;
        glUniform4fv(glGetUniformLocation(program, "uVertex[0]"), static_cast<int>(vertices.size()), &vertices.front().x);
        glUniform1f(glGetUniformLocation(program, "uShift"), 0.1f * std::sin(6.2831853f * static_cast<float>(phase) / 32.0f));
    }
};

}  // namespace lab
