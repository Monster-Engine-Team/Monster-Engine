#pragma once

#include <glm.hpp>
#include <vector>

namespace se {

// Something a rope lies on: a capsule from a to b, a ball when the two meet.
struct RopeCapsule {
    glm::vec3 a{0.0f};
    glm::vec3 b{0.0f};
    float     radius = 0.1f;
};

struct RopeSettings {
    int       points     = 16;      // along the rope, both ends included (2 or more)
    float     length     = 1.0f;    // end to end at rest, metres
    float     thickness  = 0.004f;  // kept this far off whatever it lies on
    glm::vec3 gravity{0.0f, -9.81f, 0.0f};
    int       substeps   = 4;
    int       iterations = 6;       // passes over the constraints in each substep
    float     damping    = 2.0f;    // speed lost per second, as a rate (1/s)
    float     friction   = 0.5f;    // share of the sliding a contact takes away (0..1)
    float     maxFold    = 150.0f;  // degrees two neighbouring pieces may turn from straight
    float     maxSpeed   = 20.0f;   // m/s, against the frame the rope is carried in
    float     floorY     = -1e9f;   // a floor under it (none unless set)
};

// A rope or a strap made of points held apart by their spacing (position based dynamics:
// the points move freely, then each constraint puts them back in turn).
//
// Robust before it is exact: held points move to where they are taken over the substeps of a
// step (never in one jump), speed is capped, a fold sharper than maxFold is opened out, and a
// state that went bad (not a number, or a point gone far off) is laid back along the rope's
// held points and counted in Resets().
class Rope {
   public:
    // Laid along `path` (any number of points, 2 or more) at even spacing, still.
    void Init(const RopeSettings& settings, const std::vector<glm::vec3>& path);
    bool Ready() const { return !p_.empty(); }

    // Point i held where it is taken: it gets there over the next Step's substeps.
    void Pin(int i, const glm::vec3& to);
    void Unpin(int i);
    bool Pinned(int i) const;

    // Point i kept within `radius` of `at` (a strap kept on its shoulder whatever happens).
    void Tether(int i, const glm::vec3& at, float radius);
    void ClearTethers();

    // The rope passes within `radius` of `at` somewhere along it, and slides through freely (a
    // strap over a shoulder, a rope over a pulley): whichever piece is nearest is pulled to it.
    void Hook(const glm::vec3& at, float radius);
    void ClearHooks() { hooks_.clear(); }

    // The frame the rope is worn in moved by `delta` (from where it was to where it is, in the
    // world): every free point is carried `follow` of that move, its speed against the frame
    // kept (1: it rides along as if boxed in that frame; 0: the world holds it and it lags).
    // Held points are carried all the way: they belong to the frame.
    void Carry(const glm::mat4& delta, float follow);
    // Everything moved by `delta` at once, no speed gained.
    void Teleport(const glm::mat4& delta);

    // A new rest length, end to end (a strap let out or taken in): the points get there by the
    // constraints over the next steps, not at once.
    void SetLength(float length);
    // A floor under it from now on (none: -1e9).
    void SetFloor(float y) { s_.floorY = y; }

    void Step(float dt, const std::vector<RopeCapsule>& colliders);

    const std::vector<glm::vec3>& Points() const { return p_; }
    int   Count() const { return static_cast<int>(p_.size()); }
    float Spacing() const { return seg_; }
    float RestLength() const { return seg_ * static_cast<float>(p_.empty() ? 0 : p_.size() - 1); }
    float Length() const;                                // along the points as they are
    float MaxStretch() const { return maxStretch_; }     // the longest piece over its rest, minus 1 (last step)
    float DeepestContact() const { return deepest_; }    // how far a point was left inside a collider (last step)
    float FastestPoint() const { return fastest_; }      // m/s against the frame (last step)
    int   Resets() const { return resets_; }
    const RopeSettings& Settings() const { return s_; }

   private:
    void Reset();
    void Collide(glm::vec3& p, glm::vec3& prev, const std::vector<RopeCapsule>& colliders, bool friction);

    struct HookAt {
        glm::vec3 at;
        float     radius;
    };
    void PullToHooks();

    RopeSettings           s_;
    std::vector<HookAt>    hooks_;
    std::vector<glm::vec3> p_, prev_, pinFrom_, pinTo_, tetherAt_;
    std::vector<float>     invMass_, tetherR_;
    float                  seg_        = 0.0f;
    float                  maxStretch_ = 0.0f;
    float                  deepest_    = 0.0f;
    float                  fastest_    = 0.0f;
    int                    resets_     = 0;
};

}  // namespace se
