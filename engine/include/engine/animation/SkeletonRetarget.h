#pragma once
/**
 * SkeletonRetarget.h - One body's poses on another body, whatever the size of its bones.
 *
 * A pose is made for one skeleton (the source: what the clips, the physics and the game play on). A
 * model with other bones (longer legs, a child, a giant, more or fewer spine bones, another bind pose)
 * is drawn in that pose by:
 *
 *   1. its bind pose lined up with the source's, once: limbs and fingers point the same way;
 *   2. the pelvis moved in proportion to the two heights, and lowered where a foot is out of reach;
 *   3. each bone turned as the source's turned from its bind pose;
 *   4. feet and hands put where the source has them (sole on the same ground, palm on the same
 *      thing), elbows and knees keeping their plane;
 *   5. twist bones given their share of the turn of hand, foot and upper limb.
 *
 * With the same body on both sides the pose comes out as it went in.
 *
 * Space: metres, +Y up, +Z forward, +X to the body's left, the floor at y = 0 under the hips.
 */

#include <glm.hpp>
#include <gtc/quaternion.hpp>
#include <string>
#include <vector>

namespace se {

struct SkinnedModelData;

namespace anim {

class Pose;

struct Joint {
    glm::vec3 pos{0.0f};
    glm::quat rot{1.0f, 0.0f, 0.0f, 0.0f};
};

// Which joint is which in a person, found by name (Unreal's mannequin, Mixamo). -1 or empty where
// the body has none. Sides: 0 left, 1 right.
struct HumanoidJoints {
    int              hips = -1, chest = -1, head = -1;
    std::vector<int> spine;  // above the hips .. the chest
    std::vector<int> neck;   // above the chest .. the head
    int              clavicle[2] = {-1, -1}, upperArm[2] = {-1, -1}, lowerArm[2] = {-1, -1}, hand[2] = {-1, -1};
    int              thigh[2] = {-1, -1}, calf[2] = {-1, -1}, foot[2] = {-1, -1}, toe[2] = {-1, -1};
    std::vector<int> finger[2][5];  // thumb .. little finger: knuckle first

    // False where a limb is missing: the body cannot be posed as a person.
    bool Find(const std::vector<std::string>& names, const std::vector<int>& parents);
};

// A body at rest.
struct RetargetBody {
    std::vector<std::string> names;
    std::vector<int>         parents;  // -1: none
    std::vector<Joint>       rest;
    HumanoidJoints           map;
    std::vector<int>         order;  // parents before children

    // What each foot stands on, from its ankle: the lowest of the skin at the heel and under the ball.
    // (A bind pose may have the sole tilted: the ground it is made on does not tell.) Not known, it is
    // the floor right under the two joints.
    struct Sole {
        glm::vec3 heel{0.0f}, ball{0.0f};
        bool      known = false;
    };
    Sole sole[2];
    Sole SoleOf(int side) const;

    // The model file's own space -> this body's, and the size of each bone's bind matrix there.
    glm::mat4          toBody{1.0f};
    glm::mat4          toScene{1.0f};  // what the file's root node adds (the Animator takes it off again)
    float              scale = 1.0f;
    std::vector<float> boneScale;

    int Count() const { return static_cast<int>(rest.size()); }
    int Find(const std::string& name) const;

    // Fills `order` and `map` from names and parents. False: not a person.
    bool Finish();
    // A model's bind pose. height: how tall it stands, in metres (0: as `scale` already says).
    static bool FromModel(const SkinnedModelData& data, float height, RetargetBody& out);

   private:
    void ReadSoles(const SkinnedModelData& data);
};

struct RetargetOptions {
    // Feet and hands: 1 where the source has them (they stay on what it stands on and holds), 0 as far
    // as this body's own limbs take them.
    float feetToSource  = 1.0f;
    float handsToSource = 1.0f;
    // A limb too short for its goal is drawn out by at most this share of its length.
    float stretch = 0.04f;
    // How far the pelvis may go down for a foot to reach, as a share of its height.
    float drop = 0.15f;
};

// What the body is doing with its feet and hands at the moment: 1 on something, 0 free (on top of the
// options). A free hand hangs from this body's own shoulder, not where the other body's is.
struct RetargetTouch {
    float foot[2] = {1.0f, 1.0f};
    float hand[2] = {1.0f, 1.0f};
    // The left hand on the same thing as the right one: where the right hand ends short of the
    // source's place, the left one goes along.
    float together = 0.0f;
};

// A bone moved and turned on top of every pose, with all that is under it: done last, so that nothing
// takes it back (a hand moved leaves what it holds). In the body's axes as it stands at rest (x to its
// left, y up, z ahead), and carried along with the bone from there.
struct BoneOffset {
    std::string bone;
    glm::vec3   move{0.0f};  // m
    glm::quat   turn{1.0f, 0.0f, 0.0f, 0.0f};
};

class SkeletonRetarget {
   public:
    // False: one of the two is not a person.
    bool Build(const RetargetBody& source, const RetargetBody& target, const RetargetOptions& options = {});
    bool Ready() const { return !bones_.empty(); }

    // The source's joints (all of them, in the source body's space) -> the target's.
    void Solve(const std::vector<Joint>& source, std::vector<Joint>& target, const RetargetTouch& touch = {}) const;
    // How far the target's palm is from the source's: what the hand carries is drawn that much aside.
    glm::vec3 PalmShift(const std::vector<Joint>& source, const std::vector<Joint>& target, int side) const;
    // The target's joints as the pose of its model (Animator::ApplyPose).
    void ToPose(const std::vector<Joint>& target, Pose& out) const;

    const RetargetBody& Source() const { return source_; }
    const RetargetBody& Target() const { return target_; }
    // The target's bind pose lined up with the source's.
    const std::vector<Joint>& Aligned() const { return aligned_; }
    RetargetOptions&          Options() { return options_; }
    // From the next Solve on. Names the target has not got are left out.
    void SetOffsets(const std::vector<BoneOffset>& offsets);

   private:
    struct Bone {
        int   from = -1, next = -1;  // the source bones whose turn it takes (-1: it follows its parent)
        float between = 0.0f;        // 0: `from`'s, 1: `next`'s
        Joint local;                 // in its parent, lined up
    };
    struct Limb {
        int              start = -1, mid = -1, end = -1;         // the target's
        int              sStart = -1, sMid = -1, sEnd = -1;      // the source's
        std::vector<int> upper, lower, tip;                      // what turns with each (parents first)
        float            upperLength = 0.0f, lowerLength = 0.0f;
        float            sourceLength = 0.0f;
        glm::vec3        hinge{0.0f};      // the axis it bends about, in the start joint's frame
        glm::vec3        touch{0.0f};      // what lands on the goal, in the end joint's frame
        glm::vec3        sTouch{0.0f};     // the same point of the source
    };
    struct Twist {
        int       bone = -1, driver = -1, sDriver = -1;
        bool      matched = false;                // the source has it too: only the difference is added
        float     share   = 0.0f;
        glm::vec3 axis{0.0f}, sAxis{0.0f};        // the limb's length, in the driver's frame at rest
        glm::vec3 inBone{0.0f};
    };

    void  AlignRest();
    void  AddLimb(int start, int mid, int end, int sStart, int sMid, int sEnd, const glm::vec3& hinge);
    void  AddTwists();
    void  Reach(const Limb& limb, const glm::vec3& goal, float straight, std::vector<Joint>& out) const;
    float TwistOf(const std::vector<Joint>& rest, const std::vector<int>& parents, const std::vector<Joint>& now, int driver, const glm::vec3& axis) const;

    RetargetBody       source_, target_;
    RetargetOptions    options_;
    struct Offset {
        int        bone = -1;
        BoneOffset by;
    };
    std::vector<Offset> offsets_;  // parents before children
    void                ApplyOffsets(std::vector<Joint>& out) const;
    std::vector<Joint> aligned_;
    std::vector<Bone>  bones_;
    std::vector<Limb>  legs_, arms_;
    std::vector<Twist> twists_;
};

}  // namespace anim
}  // namespace se
