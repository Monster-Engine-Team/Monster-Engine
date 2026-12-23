#pragma once

#include <cstdint>
#include <glm.hpp>
#include <memory>

namespace se {

class ComputeShader;

struct SSGIConfig {
    bool  Enabled         = false;
    float ResolutionScale = 0.5f;  // the rays are traced at this fraction of the screen
    int   RayCount        = 8;     // rays from each traced point
    int   StepsPerRay     = 12;    // depth tests along each, closer together near the start
    float MaxDistance     = 8.0f;  // metres a ray goes
    float Intensity       = 1.0f;  // 1: as much light as the surfaces met sent out
    int   BlurRadius      = 2;     // traced points (each way) mixed into a screen pixel
    int   DebugMode       = 0;     // 0 off, 1 the SH coefficients, 2 the light it adds (x2)
};

// Light bounced off what is on the screen, out to MaxDistance. From each point a few rays go
// through the depth buffer; where one meets a surface, the light that surface sent out in the
// last frame (the picture before the lens, reprojected) comes back along it. A surface whose
// bounce is baked (G-buffer albedo alpha below 0.5) is not taken again: its bounce is in the
// baked map and the probes already. The light is kept as L1 spherical harmonics and read back
// with each pixel's own normal after a depth- and normal-aware blur.
//
// Output (GetRadianceTexture): irradiance / pi, so that diffuse colour x it is the light the
// surface sends back. It needs last frame's picture: without one Execute returns false and
// nothing should be added.
class SSGIPass {
public:
    SSGIPass();
    ~SSGIPass();

    SSGIPass(const SSGIPass&)            = delete;
    SSGIPass& operator=(const SSGIPass&) = delete;

    bool Init(int width, int height);
    void Shutdown();
    void Resize(int width, int height);

    // This frame's depth, normals (world; w 2 on mirrors) and albedo (a 1 where the bounce is
    // not baked); history: last frame's picture before the lens, seen through prevViewProj.
    // skipGround: what faces up is left out (the ground's bounce is given whole elsewhere).
    bool Execute(uint32_t depthTex, uint32_t normalTex, uint32_t albedoTex, uint32_t historyTex, const glm::mat4& projection, const glm::mat4& view,
                 const glm::mat4& prevViewProj, bool skipGround = false);

    void SetEnabled(bool enabled) { config_.Enabled = enabled; }
    bool IsEnabled() const { return config_.Enabled; }
    bool IsReady() const { return config_.Enabled && initialized_; }

    SSGIConfig&       GetConfig() { return config_; }
    const SSGIConfig& GetConfig() const { return config_; }
    void              SetConfig(const SSGIConfig& config) { config_ = config; }

    uint32_t GetRadianceTexture() const { return finalRadianceTex_; }
    uint32_t GetSHTexture(int index) const { return (index >= 0 && index < 4) ? shCoeffTex_[index] : 0; }

    bool IsInitialized() const { return initialized_; }
    int  GetWorkWidth() const { return workWidth_; }
    int  GetWorkHeight() const { return workHeight_; }

private:
    void CreateTextures();
    void DestroyTextures();

    bool initialized_  = false;
    int  screenWidth_  = 0, screenHeight_ = 0;
    int  workWidth_    = 0, workHeight_ = 0;

    SSGIConfig config_;

    uint32_t shCoeffTex_[4]    = {0, 0, 0, 0};  // L1 SH of the light that came in, at the work size
    uint32_t finalRadianceTex_ = 0;             // irradiance / pi at the screen size

    std::shared_ptr<ComputeShader> traceShader_;
    std::shared_ptr<ComputeShader> resolveShader_;
};

}  // namespace se
