#pragma once
/**
 * LocalGiPass.h - The bounce of light that moves (a torch, a lamp carried about)
 *
 * The baked light knows nothing of a lamp that moves. Whoever owns the lamp says what its light
 * falls on, as patches: a matte disc each, with the light it sends on. This pass keeps two boxes
 * of probes round a centre (the player), a fine one inside a coarse one, fixed to the world's own
 * grid as they follow it: each probe sums the patches it sees, by a ray to each through what
 * stands still (SceneRenderer::SetStaticOccluders), and holds how far it sees each way. The
 * scene's shaders read the probes round each point (local_gi.glsl), each only as far as it sees
 * the point. A probe's light is blended over a few frames, so a patch that jumps does not pop.
 * The patches are the light's every bounce: the owner follows its light as far as it likes.
 *
 * Or the probes follow it on themselves (SetFeedback): the patches are then the first bounce
 * alone, and each frame every probe adds, for each way of its reach tile, the light the surface
 * met that way sends back (its colour, SceneRenderer::Occluder::Color, over pi, times the light
 * falling on it as the probes held it the frame before). The blend over frames sums the series:
 * every bounce, one more a frame.
 */

#include <cstdint>
#include <glm.hpp>
#include <memory>
#include <vector>

namespace se {

class Shader;

struct LocalGiPatch {
    glm::vec3 Position{0.0f};  // a little off its surface
    float     Radius2 = 0.01f; // its radius squared, m2 (nearer than that it lights as a disc, not a point)
    glm::vec3 Normal{0.0f, 1.0f, 0.0f};
    float     Range = 5.0f;    // m: nothing beyond
    glm::vec3 Intensity{0.0f}; // what it sends straight out of its face, as the sun's at 1 m
    float     Pad = 0.0f;
};

class LocalGiPass {
public:
    static constexpr int   kNx = 24, kNy = 12, kNz = 24;  // probes of each level
    static constexpr int   kTile = 8;                     // texels to the side of a probe's reach tile
    static constexpr int   kMaxPatches = 256;
    static constexpr int   kSplit = 8;                     // pixels a probe's patches are shared among
    static constexpr float kSpacing[2] = {0.5f, 2.0f};    // m between probes: the fine level, the coarse
    static constexpr float kSurfaceOffset = 0.08f;        // m off a surface a point reads at

    ~LocalGiPass() { Shutdown(); }
    void Shutdown();
    // One frame: the patches lit now, the centre the boxes follow (the feet of whoever they are
    // for: the boxes reach further up than down), the seconds since the last
    // call, and what stands still (the buffers of traced_shadow.glsl, `stamp` changing when they
    // do). With no patches the light fades out, then the pass rests (Active() false).
    void Update(const std::vector<LocalGiPatch>& patches, const glm::vec3& center, float dt, uint32_t occluderNodes, uint32_t occluderShapes, int occluderCount,
                uint32_t stamp);
    bool Active() const { return active_; }
    // The light after the patches' followed by the probes themselves (above); off, the patches
    // are all there is.
    void SetFeedback(bool on) { feedback_ = on; }
    bool Feedback() const { return feedback_; }
    // Something that moves and stands in the light's way: a capsule (a body's limb).
    struct Blocker {
        glm::vec3 A{0.0f}, B{0.0f};
        float     Radius = 0.1f;
    };
    static constexpr int kMaxBlockers = 64;
    // The first bounce summed point by point for this picture (local_gi_first.frag), past the
    // blockers: after Update, with the picture's depth and normals. While it is there the scene's
    // shaders take the first bounce from it and only the later ones from the probes.
    void First(uint32_t width, uint32_t height, uint32_t depth, uint32_t normal, const glm::mat4& viewProj, const glm::vec4& proj, const glm::vec3& eye,
               const std::vector<Blocker>& blockers, uint32_t occluderNodes, uint32_t occluderShapes, int occluderCount);
    void DropFirst() { firstReady_ = false; }
    // Sets local_gi.glsl's uniforms on a shader that is bound (uGiOn 0 while resting or `on` false).
    // `whole`: every bounce from the probes, whatever First gave (for a pass that is not the picture).
    void Bind(const Shader& shader, bool on, bool whole = false) const;
    // A level's first probe (for checks and debug views).
    glm::vec3 Origin(int level) const { return origin_[level]; }
    int       ReachRefreshes() const { return refreshes_; }

private:
    bool Ensure();
    void Draw() const;
    std::shared_ptr<Shader> reach_, gather_, sum_, first_, firstBlur_;
    uint32_t  firstTexture_ = 0, openTexture_ = 0, firstFbo_ = 0, smoothTexture_[2] = {0, 0}, smoothFbo_ = 0, laterTexture_[2] = {0, 0}, firstW_ = 0, firstH_ = 0, fullW_ = 0, fullH_ = 0;
    int       patchCount_ = 0, firstCount_ = 0;
    uint32_t  firstBuffer_ = 0;
    std::vector<LocalGiPatch> held_;  // this frame's patches, for First
    bool      firstTried_ = false, firstReady_ = false;
    bool      tried_ = false, active_ = false, history_ = false, feedback_ = false;
    uint32_t  coef_[2] = {0, 0}, coefFbo_[2] = {0, 0}, parts_ = 0, partsFbo_ = 0, reachTexture_ = 0, hitTexture_ = 0, reachFbo_ = 0, patchBuffer_ = 0;
    float     solid_[kTile * kTile] = {};  // steradians of each texel of a reach tile
    uint32_t  vao_ = 0, vbo_ = 0;
    int       front_ = 0;  // the coefficients the scene reads
    glm::vec3 origin_[2] = {glm::vec3(0.0f), glm::vec3(0.0f)};
    bool      placed_[2] = {false, false};
    uint32_t  stamp_ = 0;
    int       stampCount_ = -1, refreshes_ = 0;
    float     dark_ = 0.0f;  // s since a patch was last lit
};

}  // namespace se
