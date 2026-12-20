#pragma once

#include <cstdint>
#include <glm.hpp>
#include <memory>
#include <vector>

namespace se {

class ComputeShader;
class Shader;

// How far the sun gets past what stands still (sun_reach.glsl): made once, a strip a frame, by the
// rays the lamps' shadows follow, and kept for as long as the sun and what stands still do. Inside
// a building nearly everything is surely dark: its pixels then read no cascade, and what stands
// there is drawn into none (its shadow falls where it is dark already). SE_SUN_REACH=0: off.
class SunReach {
public:
    static constexpr int   kSize = 2048, kRows = 128, kCpuLevel = 3;
    static constexpr float kTexel = 0.06f;  // m, at most: a gap narrower than that could be missed
    static constexpr int   kStood = 20;     // frames the sun has to have stood (a day that turns asks for nothing)

    ~SunReach() { Shutdown(); }
    void Shutdown();
    // lo, hi: the box round what stands still. `stamp` changes with it.
    void Update(const glm::vec3& sunDir, const glm::vec3& eye, const glm::vec3& lo, const glm::vec3& hi, uint32_t nodes, uint32_t shapes, int count, uint32_t stamp);
    bool Ready() const { return ready_; }
    void Bind(const Shader& shader) const;
    void Bind(const ComputeShader& shader) const;
    // sunReachDark, on the CPU (a coarser level: it says dark less often, never more).
    bool Dark(const glm::vec3& centre, float radius) const;
    int  Fills() const { return fills_; }
    float LitShare() const { return litShare_; }  // of the picture's texels, those nothing that stands still covers

private:
    bool Ensure();
    std::shared_ptr<ComputeShader> shader_;
    std::vector<float>             cpu_;
    glm::vec3 dir_{0.0f}, across_{0.0f}, up_{0.0f}, corner_{0.0f}, middle_{0.0f};
    glm::vec4 rowAcross_{0.0f}, rowUp_{0.0f}, rowAlong_{0.0f};
    float     texel_ = 0.0f, deep_ = 0.0f, litShare_ = 0.0f;
    uint32_t  texture_ = 0, stamp_ = 0;
    int       row_ = -1, stood_ = 0, fills_ = 0;
    bool      tried_ = false, ready_ = false, whole_ = false;
};

}  // namespace se
