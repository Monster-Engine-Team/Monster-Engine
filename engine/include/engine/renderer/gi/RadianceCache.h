#pragma once
// The light that comes to points of the world from far off, kept in probes on world grids round the
// eye (Lumen's radiance cache, as its screen probe gather uses it: LumenRadianceCache.cpp; the design
// and its numbers, the code our own):
//   - Clipmaps grids of GridResolution^3 cells, the first FirstExtent m each side of the eye, each next
//     twice as wide; a probe stands at a cell's centre.
//   - Only probes some screen probe needs are kept (the eight round each screen probe, in the finest
//     grid that holds it), and only for KeepFrames frames after the last that needed one.
//   - A probe holds ProbeResolution^2 octahedral texels of the light coming in, traced through the
//     voxels (gi::VoxelLighting) from TMin = a cell's diagonal out: what is nearer is the screen
//     probe's to trace. New probes are traced first, then the rest in turn, TraceBudget a frame.
//   - A screen probe's ray goes TMin and another cell's diagonal (CoverageDistance), then takes the
//     light along it from those of the eight probes round the screen probe that the screen probe sees
//     (a probe past a wall sees what is past it), if all of them are traced.
#include <cstdint>
#include <memory>
#include <string>

#include <glm.hpp>

namespace se {
class ComputeShader;
class GpuMarks;
namespace gi {
class VoxelLighting;

struct RadianceCacheConfig {
    int   Clipmaps        = 4;      // r.Lumen.ScreenProbeGather.RadianceCache.NumClipmaps
    int   GridResolution  = 48;     // .GridResolution
    float FirstExtent     = 25.0f;  // m, the first grid's half width (.ClipmapWorldExtent)
    int   ProbeResolution = 32;     // .ProbeResolution
    int   AtlasProbes     = 64;     // probes a side of the atlas (.ProbeAtlasResolutionInProbes is 128)
    int   TraceBudget     = 100;    // probes traced a frame, besides new ones (.NumProbesToTraceBudget)
    int   KeepFrames      = 8;      // r.Lumen.RadianceCache.NumFramesToKeepCachedProbes
};

class RadianceCache {
   public:
    RadianceCache();
    ~RadianceCache();
    RadianceCache(const RadianceCache&)            = delete;
    RadianceCache& operator=(const RadianceCache&) = delete;

    // probePos: the screen probes' world positions (rgba32f, w: depth ahead, 0 none), probes a side.
    // probeNormal: the normals of the surfaces they lie on (0: they stand in the air).
    // voxels ready; sky a cube (0: none). Marks, keeps and traces the probes this frame needs.
    bool Update(uint32_t probePos, uint32_t probeNormal, int probesX, int probesY, const glm::vec3& eye, const VoxelLighting& voxels, uint32_t sky, float skyLod,
                float skyScale);
    // The same in two halves: which probes this frame needs, and their rays (nothing waits for those here: vkgl::Overlap).
    bool Choose(uint32_t probePos, uint32_t probeNormal, int probesX, int probesY, const glm::vec3& eye, const VoxelLighting& voxels);
    void Trace(const VoxelLighting& voxels, uint32_t sky, float skyLod, float skyScale);
    void Shutdown();
    void Reset() { reset_ = true; }

    // What a shader needs to read the cache (SampleGlsl): its uniforms, buffers 4, 5 and 7 and the atlas
    // at the given texture unit.
    void Bind(ComputeShader& shader, int unit) const;
    // GLSL: bool rcSample(vec3 p, vec3 d, uint seen, out vec3 light, out float reach): the light coming
    // to p from d out of the probes round p it sees (seen: rcSeen(its place in probePos)), and how far a
    // ray must go before taking it.
    static const char* SampleGlsl();

    RadianceCacheConfig&       Config() { return config_; }
    const RadianceCacheConfig& Config() const { return config_; }
    float CellSize(int clipmap) const;
    // The last frame's count of probes kept, and traced (read back only when asked).
    void     CountProbes(bool on) { count_ = on; }
    GpuMarks* Marks = nullptr;  // (each pass's GPU time, when set)
    uint32_t ProbesKept() const { return kept_; }
    uint32_t ProbesTraced() const { return traced_; }
    // For a view of the cache (ScreenProbeGather's 18 to 20): whether there is one to read, the frame of
    // the last Update (a probe's state.y is the frame it was last traced at), and the frames a probe
    // waits for its turn when nothing has changed.
    bool     Live() const { return ready_ && atlas_ != 0 && capacity_ > 0; }
    uint32_t Frame() const { return frame_; }
    int      Round() const { return config_.TraceBudget > 0 && capacity_ > config_.TraceBudget ? capacity_ / config_.TraceBudget : 1; }

   private:
    void BindAll(ComputeShader& s) const;
    bool Init();
    void Destroy();

    RadianceCacheConfig            config_;
    bool                           ready_ = false, reset_ = true, count_ = false;
    int                            capacity_ = 0, grid_ = 0, clipmaps_ = 0, res_ = 0;
    uint32_t                       frame_ = 0, kept_ = 0, traced_ = 0;
    uint32_t                       indirect_ = 0, probes_ = 0, counters_ = 0, atlas_ = 0, seen_ = 0;
    size_t                         seenRoom_ = 0;
    int                            across_ = 0;
    glm::ivec3                     corner_[4]{};
    std::shared_ptr<ComputeShader> init_, free_, mark_, schedule_, trace_;
};

}  // namespace gi
}  // namespace se
