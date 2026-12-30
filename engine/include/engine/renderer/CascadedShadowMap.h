#pragma once

#include <cstdint>
#include <algorithm>
#include <array>
#include <cmath>
#include <glm.hpp>

class Camera;  // Global namespace

namespace se {

constexpr int CASCADE_COUNT = 6;
// The first four hold what is within the cascades' distance; the others the shadows further off, each as many times
// as far as the one before (a texel then covers as many pixels in each). The air and the glass read the near ones alone.
constexpr int NEAR_CASCADES = 4;

struct CascadeData {
    glm::mat4 ViewProjection;
    float SplitDepth = 0.0f;
    // The sphere round the slice of the view the cascade holds (what its map is fitted to).
    glm::vec3 Center{0.0f};
    float     Radius = 0.0f;
};

class CascadedShadowMap {
public:
    CascadedShadowMap() = default;
    ~CascadedShadowMap();
    
    void Init(int resolution = 2048);
    void Shutdown();
    bool IsInitialized() const { return initialized_; }
    
    void BeginShadowPass();
    void BeginCascade(int cascadeIndex, bool clear = true);
    void EndShadowPass();
    
    void CalculateCascades(const Camera& camera, const glm::vec3& lightDir, float aspectRatio, float maxDistance = 100.0f, float farDistance = 0.0f);
    
    // Those there are this frame: NEAR_CASCADES, or all where farDistance is past maxDistance.
    int Count() const { return count_; }
    uint32_t GetTextureArray() const { return shadowTextureArray_; }
    // A second array of the same size, a layer a cascade: what stands still in each (SceneRenderer's
    // sun cache). Made the first time it is asked for.
    uint32_t GetCacheArray();
    const glm::mat4& GetCascadeMatrix(int index) const { return cascadeData_[index].ViewProjection; }
    float GetCascadeSplit(int index) const { return cascadeData_[index].SplitDepth; }
    const CascadeData& GetCascade(int index) const { return cascadeData_[index]; }
    // Keeps a cascade where `was` put it (its map not drawn again this frame).
    void KeepCascade(int index, const CascadeData& was) {
        const float split = cascadeData_[index].SplitDepth;
        cascadeData_[index] = was, cascadeData_[index].SplitDepth = split;
    }
    int GetResolution() const { return resolution_; }
    // How much of a map of `resolution` texels a side is still in it once moved by `texels` (0: moved past its edge).
    static float KeptShare(const glm::vec2& texels, int resolution) {
        const float side = static_cast<float>(resolution);
        return std::max(1.0f - std::abs(texels.x) / side, 0.0f) * std::max(1.0f - std::abs(texels.y) / side, 0.0f);
    }
    
    void SetSplitLambda(float lambda) { splitLambda_ = lambda; }
    float GetSplitLambda() const { return splitLambda_; }

private:
    void CalculateSplitDepths(float nearPlane, float farPlane);
    glm::mat4 CalculateLightSpaceMatrix(const Camera& camera, const glm::vec3& lightDir, float aspectRatio, float nearSplit, float farSplit, CascadeData& out);
    
    uint32_t shadowFBO_ = 0;
    uint32_t shadowTextureArray_ = 0;
    uint32_t cacheArray_ = 0;
    int resolution_ = 2048;
    int count_ = NEAR_CASCADES;
    bool initialized_ = false;
    
    std::array<CascadeData, CASCADE_COUNT> cascadeData_;
    float splitLambda_ = 0.85f;  // Practical split scheme interpolation (0 = uniform, 1 = logarithmic)
};

}  // namespace se
