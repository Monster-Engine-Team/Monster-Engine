#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <glm.hpp>

namespace se {

struct IBLResult {
    uint32_t EnvironmentCubemap = 0;    // Original HDR cubemap
    uint32_t IrradianceCubemap = 0;     // Diffuse convolution
    uint32_t PrefilteredCubemap = 0;    // Specular prefiltered (mipmapped)
    uint32_t DfgLut = 0;                // Split-sum LUT
    int CubemapSize = 512;
    int PrefilteredMipLevels = 5;
    int LutSize = 128;
    bool Valid = false;
};

class IBLProcessor {
public:
    static IBLResult ProcessHDR(const std::filesystem::path& hdrPath, int cubemapSize = 512);
    // The same from a panorama in memory: width * height RGB floats, the first row the lowest
    // (straight down), u from -180 to 180 degrees about +Y starting at -X. For a sky made in code.
    static IBLResult ProcessEquirect(const float* rgb, int width, int height, int cubemapSize = 256);
    static uint32_t GenerateDfgLut(int size = 128);
    // The split-sum table itself (scale, bias for each view angle and roughness), on the CPU.
    static void ComputeDfg(int size, std::vector<float>& out);
    static void Cleanup(IBLResult& result);
    
private:
    static uint32_t LoadHDRTexture(const std::filesystem::path& path);
    static uint32_t EquirectToCubemap(uint32_t equirectTex, int size);
    static uint32_t GenerateIrradianceCubemap(uint32_t envCubemap, int size);
    static uint32_t GeneratePrefilteredCubemap(uint32_t envCubemap, int baseSize, int& outMipLevels);
    
    static uint32_t CreateCubemapShader(const std::string& vertSrc, const std::string& fragSrc);
    static void RenderToCubemap(uint32_t shader, uint32_t cubemap, int size, int mipLevel = 0);
    
    static uint32_t cubemapVAO_;
    static uint32_t cubemapVBO_;
    static bool initialized_;
    
    static void InitCubeGeometry();
    friend class IBLRefresher;
};

// A sky's maps made again and again as the sky changes (the day going on) without a hitch: the
// textures are made once and drawn into again, two sets in turn (the one in use is never drawn
// into), the work is split over three frames, and each texel reads a few dozen samples from the
// environment's mips (filtered importance sampling) in place of thousands from its top level.
// The DFG table is the same for every sky and is not made here (DfgLut stays 0).
class IBLRefresher {
public:
    IBLRefresher() = default;
    IBLRefresher(const IBLRefresher&)            = delete;
    IBLRefresher& operator=(const IBLRefresher&) = delete;
    ~IBLRefresher() = default;  // (Release() first, with the graphics context current)

    // Starts a set from a panorama as ProcessEquirect takes it; false while one is under way.
    bool Begin(const float* rgb, int width, int height, int cubemapSize = 256);
    // Starts a set whose environment the caller draws: into the cube given back, a face at a time (FaceView, 90 degrees), and
    // then says so with CubeDrawn(); Step() makes the rest. 0 while a set is under way.
    uint32_t BeginCube(int cubemapSize = 128);
    void     CubeDrawn();
    static const glm::mat4& FaceView(int face);
    // The next piece of the set under way, one a frame. True on the step that finishes it:
    // Current() is that set from then on.
    bool Step();
    bool Busy() const { return phase_ != 0; }
    // The last finished set (Valid false before the first).
    const IBLResult& Current() const { return sets_[front_]; }
    void Release();

private:
    void Resize(int cubemapSize);
    IBLResult& Back();  // the set that is not in use, its textures made
    IBLResult sets_[2]{};
    int       front_ = 0, phase_ = 0, cubemapSize_ = 0, equirectW_ = 0, equirectH_ = 0;
    uint32_t  equirect_ = 0, fbo_ = 0;
};

}  // namespace se
