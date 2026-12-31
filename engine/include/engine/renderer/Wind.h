#pragma once
/**
 * Wind.h - The wind over the scene, and how a plant's bones (PlantBones.h) give way to it.
 *
 * The gusts are waves carried along by the wind, with the strength at each frequency that is
 * measured over open country (Kaimal et al., 1972). A bone is a beam of green wood: the steady wind
 * bends it, and each wave moves it as a damped spring, most at the bone's own frequency. Nothing is
 * kept from frame to frame: a pose follows from the time alone.
 */
#include <complex>
#include <glm.hpp>
#include <vector>

#include "engine/renderer/PlantBones.h"

namespace se {

struct Wind {
    static constexpr int kWaves = 12;

    // Metres a second, 10 m above the ground. 0: nothing moves. SE_WIND sets it at the start.
    static constexpr float kBreeze =
        4.0f;  // what it starts at: leaves and small twigs in constant motion (Beaufort 3)
    static float& Speed();
    // Where it blows to: degrees from +x towards +z.
    static float&    Way();
    // A plant whose top the wind moves by less than this many pixels on the picture stands still. 0: all of them sway.
    static constexpr float kStillUnder = 1.0f;  // what it starts at: under a pixel nothing is seen to move
    static float&          StillUnder();
    static glm::vec3 Direction();

    // A wave's cycles a second, and how much faster and slower the wind blows with it, of the
    // wind's speed.
    static float Frequency(int wave);
    static float Strength(int wave);
    static float Phase(int wave);  // radians at the start, of the gusts along the wind
    static float PhaseAcross(int wave);
    static constexpr float kAcross = 0.75f;  // how strong those across it are
    static constexpr float kLeast  = 0.1f;   // m/s the gusts travel at, at the least
};

class PlantSway {
   public:
    explicit PlantSway(std::vector<PlantBone> bones);

    size_t Bones() const {
        return bones_.size();
    }
    // Each bone's matrix, from where the plant grew to where the wind has it, in the plant's own
    // space. Returns how far from its place any of it is, in the world.
    float Pose(const glm::mat4& world, double time, std::vector<glm::mat4>& pose);

    // The most Pose returns in the wind there is now, for a copy that is not scaled.
    float Reach();
    // How far the gusts take it from where the steady wind holds it, nine times in ten at least: what moves in time. No more than Reach.
    float Swing();
    // Radians a bone may turn.
    float Most() const {
        return most_;
    }
    // plant_sway.comp's, for the wind there is now.
    struct GpuBone {
        glm::vec4 from;     // PlantBone::From, its parent's number
        glm::vec4 towards;  // Beam::towards, Beam::bend
        glm::vec2 answers[Wind::kWaves];
    };
    void Write(std::vector<GpuBone>& out);

    struct Beam {
        glm::vec3 towards{0.0f};     // from its foot to the middle of what it carries
        float     bend      = 0.0f;  // radians in the steady wind across it
        float     frequency = 0.0f;  // of its own, cycles a second
    };
    const std::vector<Beam>& Beams();  // in the wind there is now

   private:
    void Answer();  // to the wind there is now

    std::vector<PlantBone> bones_;
    std::vector<Beam>      beams_;
    std::vector<float> force_;  // the steady wind's bend for each N/m2 it presses with, of a bone
    std::vector<std::complex<float>> answers_;           // a bone's to each wave
    float                            most_     = 1.0f;   // radians a bone may turn
    float                            reach_    = 0.0f, swing_ = 0.0f;
    float                            answered_ = -1.0f;  // the wind's speed those are for
};

}  // namespace se
