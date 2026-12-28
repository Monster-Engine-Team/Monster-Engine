#pragma once
// Ghosts of the brightest lights, as a real lens draws them (SE_LENS_FLARE=1): LensSystem.h works out where each pair of its
// surfaces throws the light, the GPU finds the lights and draws a shape for each. The shaders are in assets/shaders/lens.

#include <cstdint>
#include <memory>

#include <glm.hpp>

namespace se {

class Shader;

class LensFlare {
public:
    static bool Wanted();  // SE_LENS_FLARE, read once

    ~LensFlare();

    struct Exposure {
        float    scale   = 1.0f;
        uint32_t adapted = 0;  // the adapted luminance, a texel (0: none), and what is made of it: key / it, from least to most
        float    key = 0.18f, least = 0.5f, most = 3.0f;
    };
    // The sun is told, not found: the picture's own is cut short (skybox.frag), some 1/4000 of its light.
    struct Sun {
        glm::vec2 place{-1.0f};      // of its middle, 0 to 1 across the picture
        glm::vec2 radius{0.0f};      // in the same
        glm::vec3 light{0.0f};       // what a pixel of its disc has x the disc's share of the picture's area; 0: no sun
        uint32_t  depth = 0;         // the scene's depth: what stands before it
        static Sun Of(const glm::vec3& towards, const glm::vec3& onGround, const glm::mat4& view, const glm::mat4& projection, uint32_t depth);
    };
    struct Inputs {
        Sun       sun;
        uint32_t  picture = 0;  // the scene's light, before any bloom
        uint32_t  target  = 0;  // frame buffer the flares are added to
        glm::ivec2 size{0}, targetSize{0};
        Exposure  exposure;
        int       blades    = 0;      // of the iris; 0: round
        float     iris      = 1.0f;   // how far it is open, 1: f/2
        float     intensity = 1.0f;
        float     threshold = 1.0f;   // the exposed light at which a pixel begins to leave ghosts
        glm::vec3 tint{1.0f};
    };
    // Leaves blending and the depth test off.
    void Execute(const Inputs& in);

private:
    struct Target {
        uint32_t   frame = 0, textures[2] = {};
        glm::ivec2 size{0};
    };
    static constexpr int kSteps = 4;  // the bright light small, by tiles, the strongest tiles, the ghosts

    bool Prepare(const Inputs& in);
    void MakeTargets(glm::ivec2 size);
    void MakeLens(float iris);
    void Release();
    void Begin(const Target& target) const;
    void FindLights(const Inputs& in);
    void DrawGhosts(const Inputs& in);
    void AddTo(const Inputs& in);

    std::shared_ptr<Shader> find_, ghosts_, add_;
    Target                  steps_[kSteps];
    glm::ivec2              size_{0};
    uint32_t                vao_ = 0, lens_ = 0;
    float                   iris_ = -1.0f, focal_ = 0.0f, pupil_ = 0.0f;
    int                     ghostCount_ = 0;
};

}  // namespace se
