#pragma once
// The light of the two rooms: found on every surface with Split Radiance Cascades, then shown to an eye, the lamp's
// shadows and the reflections worked out for each pixel. And the same view by paths traced at random, to hold it to.
#include <cstdint>
#include <glm.hpp>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "RoomScene.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/GpuMarks.h"
#include "engine/renderer/gi/WorldCascades.h"

namespace room {

struct Eye {
    glm::vec3 At{0.19f, 0.34f, 0.93f};
    float     Yaw = -0.58f, Pitch = 0.26f;
    float     Half = 0.68f;  // the tangent of half the angle it sees up and down
};

// Which way it looks.
inline glm::vec3 Ahead(const Eye& eye) { return -glm::vec3(std::cos(eye.Pitch) * std::sin(eye.Yaw), std::sin(eye.Pitch), std::cos(eye.Pitch) * std::cos(eye.Yaw)); }

class RoomLight {
   public:
    explicit RoomLight(int texels);
    ~RoomLight();
    RoomLight(const RoomLight&)            = delete;
    RoomLight& operator=(const RoomLight&) = delete;

    Scene Rooms;           // move things, then Update
    int   Every = 4;       // frames until each ray is traced again where nothing changes: 1, 2 or 4
    float First = 1.5958f; // texels the first cascade reaches
    float Close = 0.5f;    // of that reach, what the next cascade leaves out

    void SetTexels(int texels);
    void Update();
    // part 0: all; 1: the light alone, every surface half grey; 2: that without what comes straight from the lamp.
    void View(const Eye& eye, int width, int height, int part = 0);
    // One frame of either: probes in the world (Grid), or a probe a texel on every surface (Update, then View).
    void Draw(const Eye& eye, int width, int height, int part = 0);
    void Reference(const Eye& eye, int width, int height, int paths, bool again, int part = 0);
    void Picture(int x, int y, bool reference, float exposure);  // to the bound framebuffer, of the last view's size

    // The last view held against the last reference, both of part 1 or 2.
    struct Error {
        double Mean = 0.0, Bias = 0.0, Worst = 0.0, Patches = 0.0;  // %: of 8 x 8 pixels, the same signed, the 95th in 100, how uneven side by side
    };
    Error              Compare(const std::string& map = {}) const;
    std::vector<float> Colours() const;
    bool KeepReference(const std::string& path) const, TakeReference(const std::string& path, int width, int height);

    bool                  World = true, Walls = true;  // Walls: probes know what stands between them
    se::gi::WorldCascades Grid;

    int    Paths() const { return begun_; }
    size_t Rays() const { return Rooms.Tiles.size() * 64 * 16 / static_cast<size_t>(every_); }
    double Megabytes() const;
    se::GpuMarks Marks;

   private:
    static constexpr int kSettle = 16;  // frames for a change to go round the rooms
    const se::ComputeShader& Use(const char* name, const std::string& head, std::initializer_list<const char*> parts);
    void Shade(const Eye& eye, int part);
    void Look(uint32_t program, const Eye& eye) const;
    void Resize(int width, int height);
    void Textures();
    void Send();

    std::map<std::string, std::unique_ptr<se::ComputeShader>> programs_;
    uint32_t block_ = 0, tiles_ = 0, raw_ = 0, fours_ = 0, arrives_ = 0, sends_ = 0, picture_ = 0, none_ = 0;
    uint32_t seen_ = 0, colour_ = 0, shine_ = 0, sum_ = 0;
    int      width_ = 0, height_ = 0, frame_ = 0, begun_ = 0, hurry_ = kSettle, every_ = 1;
    Block    before_{};
    Eye      eye_;
};

}  // namespace room
