#include "engine/impostor/ViewGrid.h"

#include <algorithm>
#include <cmath>
#include <gtc/constants.hpp>
#include <vector>

namespace se::impostor {

namespace {

float SignOf(float v) { return v < 0.0f ? -1.0f : 1.0f; }

// `p` in [-1, 1] on both axes. The middle is straight up, the border the horizon.
glm::vec3 UpperHalf(const glm::vec2& p) {
    const glm::vec2 turned(0.5f * (p.x + p.y), 0.5f * (p.x - p.y));
    return glm::normalize(glm::vec3(turned.x, 1.0f - std::abs(turned.x) - std::abs(turned.y), turned.y));
}

// The middle is straight up, the four corners straight down.
glm::vec3 WholeSphere(const glm::vec2& p) {
    const float height = 1.0f - std::abs(p.x) - std::abs(p.y);
    glm::vec2   flat   = p;
    if (height < 0.0f) flat = {(1.0f - std::abs(p.y)) * SignOf(p.x), (1.0f - std::abs(p.x)) * SignOf(p.y)};
    return glm::normalize(glm::vec3(flat.x, height, flat.y));
}

float DegreesBetween(const glm::vec3& a, const glm::vec3& b) {
    return glm::degrees(std::atan2(glm::length(glm::cross(a, b)), glm::dot(a, b)));
}

}  // namespace

glm::vec2 ViewGrid::PlaceOf(int column, int row) const { return glm::vec2(column, row) / static_cast<float>(side_ - 1) * 2.0f - 1.0f; }

glm::vec3 ViewGrid::ToEye(int column, int row) const { return ToEyeAt(PlaceOf(column, row)); }

ViewFrame ViewGrid::Frame(int column, int row) const { return FrameAt(PlaceOf(column, row)); }

glm::vec3 ViewGrid::ToEyeAt(const glm::vec2& place) const { return dome_ == Dome::Upper ? UpperHalf(place) : WholeSphere(place); }

ViewFrame ViewGrid::FrameAt(const glm::vec2& place) const {
    constexpr float kUpright = 0.9999f;  // above it the world's up gives no sideways
    const glm::vec3 eye      = ToEyeAt(place);
    const glm::vec3 above    = std::abs(eye.y) > kUpright ? glm::vec3(0.0f, 0.0f, -SignOf(eye.y)) : glm::vec3(0.0f, 1.0f, 0.0f);
    const glm::vec3 right    = glm::normalize(glm::cross(above, eye));
    return {eye, right, glm::cross(eye, right)};
}

GridMeasure ViewGrid::Measure() const {
    constexpr float        kSame = 0.01f;  // degrees
    GridMeasure            m{.cameras = Count()};
    std::vector<glm::vec3> met;
    float                  sum = 0.0f;
    int                    gaps = 0;
    const auto             gap = [&](const glm::vec3& a, const glm::vec3& b) {
        const float degrees = DegreesBetween(a, b);
        sum += degrees, ++gaps;
        m.mostGap = std::max(m.mostGap, degrees);
    };
    for (int row = 0; row < side_; ++row)
        for (int column = 0; column < side_; ++column) {
            const glm::vec3 eye = ToEye(column, row);
            if (std::none_of(met.begin(), met.end(), [&](const glm::vec3& other) { return DegreesBetween(eye, other) < kSame; })) met.push_back(eye);
            if (column + 1 < side_) gap(eye, ToEye(column + 1, row));
            if (row + 1 < side_) gap(eye, ToEye(column, row + 1));
        }
    m.distinct = static_cast<int>(met.size());
    m.meanGap  = sum / static_cast<float>(gaps);
    return m;
}

}  // namespace se::impostor
