#pragma once
// The light that comes from round about to every surface on the screen, matt and rough (SE_SCREEN_LIGHT=1).
//
// A probe a tile of the screen sends its rays through the voxels; gi::SplitCascades shares them between probes and keeps them over
// time; each pixel reads the four probes round it on its own surface and is steadied with what it had. A pixel in a crease, which
// the probes round it are not, is darkened by how much more shut it is than they.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include <glm.hpp>

#include "engine/renderer/gi/SplitCascades.h"

namespace se {
class ComputeShader;
class GpuMarks;
namespace gi {

class VoxelLighting;

struct ScreenLightConfig {
    int   Tile            = 8;       // pixels from one probe to the next: 6 to 16
    float Kept            = 24.0f;   // frames of a pixel's light kept
    float Young           = 8.0f;    // frames in which a pixel come into sight goes over from the mean of the probes round it to its own light
    float MaxRay          = 40.0f;   // no ray brighter than this counts for more (pre-exposed)
    float MaxDistance     = 200.0f;  // m a ray goes
    float NearPlanes      = 1.0e6f;  // m of a ray that meets the surfaces in the voxels; past it, the whole voxel
    float Plane           = 0.35f;   // probe spacings off a pixel's plane at which a probe says 1 / 2 as much
    float Room            = 0.03f;   // of its distance, how far off what a pixel had may be to be the same surface's
    float OcclusionPixels = 12.0f;   // how far what shuts a crease is looked for (the probes tell what is further). 0: none
};

class ScreenLight {
   public:
    ScreenLight();
    ~ScreenLight();
    ScreenLight(const ScreenLight&)            = delete;
    ScreenLight& operator=(const ScreenLight&) = delete;

    // A lamp that moved or was switched since the last frame.
    struct ChangedLamp {
        glm::vec4 At{0.0f};      // place, range (m)
        glm::vec4 Way{0.0f};     // where it points, its cone's cosine (-2: all round)
        glm::vec4 Change{0.0f};  // how far it went (m), how far it turned (radians), 1: a door that moves
    };
    static constexpr int kMaxLamps = 8;
    struct Inputs {
        uint32_t    Depth = 0, Normal = 0, Moved = 0;  // the G-buffer's
        uint32_t    Sky = 0;                           // a cubemap (0: black)
        float       SkyLod = 0.0f, SkyScale = 1.0f;
        float       HistoryScale = 1.0f;               // this frame's exposure over the last one's
        glm::mat4   View{1.0f}, Projection{1.0f}, PrevViewProj{1.0f};
        ChangedLamp Lamps[kMaxLamps];
        int         LampCount = 0;
        std::function<void()> Beside;  // called once, while the rays are on the GPU
    };
    // False: nothing was made. Without voxels there is no light to find.
    bool Execute(int width, int height, const Inputs& in, const VoxelLighting* voxels);
    void ResetHistory() { historyValid_ = false; }
    void Shutdown();

    bool     Ready() const { return ready_; }
    uint32_t Diffuse() const { return diffuse_[cur_]; }    // RGBA16F: what comes to the surface over pi; a: how open it is close by
    uint32_t Mirrored() const { return mirrored_[cur_]; }  // RGBA16F: the mean of what a surface as rough mirrors

    // SE_SCREEN_LIGHT=1.
    static bool Asked();

    ScreenLightConfig&   Config() { return config_; }
    SplitCascadesConfig& Cascades() { return cascades_.Config(); }
    GpuMarks*            Marks = nullptr;

   private:
    bool Init();
    bool Resize(int width, int height);
    void Destroy();
    void Common(const ComputeShader& shader, const Inputs& in) const;
    void Place(const Inputs& in);
    void Trace(const Inputs& in, const VoxelLighting& voxels);
    void Exact();
    void Read(const Inputs& in, const VoxelLighting& voxels);
    void Brute(const Inputs& in, const VoxelLighting& voxels);
    SplitCascades::Frame CascadeFrame(const Inputs& in, const VoxelLighting& voxels) const;
    void                 Mark(const char* name) const;

    ScreenLightConfig config_;
    SplitCascades     cascades_;
    int               width_ = 0, height_ = 0, tile_ = 0, across_ = 0, down_ = 0;
    int               cur_ = 0;
    uint32_t          turn_ = 0;  // frames since the start
    glm::ivec2        shift_{0}, lastShift_{0};
    float             pixelScale_ = 0.001f;  // m a pixel, 1 m before the eye
    bool              made_ = false, failed_ = false, ready_ = false, historyValid_ = false;
    // The probes' (place, normal and openness, pixel), their rays' and the cascades' answer.
    uint32_t place_ = 0, normal_ = 0, screen_ = 0, rays_ = 0, moving_ = 0, source_ = 0, light_ = 0, harmonics_ = 0, exact_ = 0;
    uint32_t diffuse_[2] = {0, 0}, mirrored_[2] = {0, 0}, memory_[2] = {0, 0};
    std::shared_ptr<ComputeShader> placeShader_, traceShader_, exactShader_, readShader_;
    std::shared_ptr<ComputeShader> bruteShader_;  // SE_SCREEN_LIGHT_BRUTE=1: the right answer in place of the light, for checks
};

}  // namespace gi
}  // namespace se
