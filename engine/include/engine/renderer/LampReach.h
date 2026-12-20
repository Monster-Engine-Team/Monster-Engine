#pragma once

#include <cstdint>
#include <glm.hpp>
#include <memory>
#include <vector>

namespace se {

class Shader;

// How far each lamp that stands still sees each way, kept for as long as it and what stands still
// do: a layer a lamp of 256 x 256 directions (lamp_reach.frag), filled a few lamps a frame by the
// same rays that the scene follows to the lamps (traced_shadow.glsl). A point behind a wall is then
// known to be dark from one reading, and only what may be lit is worth a ray. A level of rooms with
// lamps has hundreds of them in reach of a point, all but a few behind walls.
class LampReach {
public:
    static constexpr int kSize = 256, kLamps = 256, kAFrame = 8;
    // Frames a lamp has to have stood before it is filled: a torch in a hand is drawn at one place for
    // two or three frames between steps of the game's clock, and was filled each time.
    static constexpr int kStood = 20;

    struct Lamp {
        glm::vec3 Position{0.0f};
        float     Range = 0.0f;
        bool      Wanted = false;  // (a lamp that follows no ray asks for nothing)
    };

    ~LampReach() { Shutdown(); }
    void Shutdown();
    // Fills what is missing. `stamp` changes with what stands still. After it, LayerOf says which
    // layer holds each lamp of the list, -1 for none (moving, or not filled yet).
    void     Update(const std::vector<Lamp>& lamps, uint32_t occluderNodes, uint32_t occluderShapes, int occluderCount, uint32_t stamp);
    int      LayerOf(size_t lamp) const { return lamp < layerOf_.size() ? layerOf_[lamp] : -1; }
    uint32_t Texture() const { return texture_; }
    int      Filled() const { return filled_; }  // lamps filled by the last Update

private:
    struct Slot {
        glm::vec3 position{0.0f};
        float     range = 0.0f;
        bool      taken = false, ready = false;
        uint64_t  seen = 0;
        int       stood = 0;
    };
    bool Ensure();

    std::shared_ptr<Shader> shader_;
    std::vector<Slot>       slots_;
    std::vector<int>        layerOf_;
    uint32_t                texture_ = 0, fbo_ = 0, vao_ = 0, vbo_ = 0, stamp_ = 0;
    uint64_t                frame_ = 0;
    int                     filled_ = 0;
    bool                    tried_ = false, first_ = true;
};

}  // namespace se
