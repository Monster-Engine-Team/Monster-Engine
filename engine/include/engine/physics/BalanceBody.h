#pragma once
/**
 * BalanceBody - A physical humanoid that keeps its balance: the procedural physics animation
 * library's body (libs/ppa: 21 parts, 20 joints, ppa::HumanoidRigPreset) and its controller
 * (ppa::ProceduralCharacter: the dynamic balancer stepping to the capture point, gravity
 * compensation per subtree, arm and trunk behaviours, catch fall), on the caller's physics.
 *
 * Engine-neutral: the rigid bodies, joints and joint drives are the caller's, reached through
 * BalanceWorld. BalanceBody is the library's ppa::IPhysicsAdapter over it:
 *   - every part is a rigid body (a capsule along its bone, a box for a foot), every joint a ball
 *     joint or a hinge with the library's limits;
 *   - the library's muscle (stiffness omega^2, damping, torque cap) becomes the joint's drive, its
 *     gravity compensation torques are put on the two bodies of the joint;
 *   - the library works Z up (x right, y forward); BalanceWorld is Y up. The body is placed by
 *     `place` (a point on the ground under the pelvis and a yaw), and the library sees a Z-up world
 *     with that point at its origin;
 *   - the library ticks at 60 Hz whatever the frame rate (its balancer is tuned there; stepped with
 *     144 Hz frames it took more steps and fell from pushes it holds at 60). Between its ticks the
 *     bodies keep the torques of the last one.
 *
 * Joint angles (lean1, lean2, twist) follow the library's leg IK (InverseKinematics.cpp): lean1
 * tilts the child's bone forward (+y of the parent), lean2 tilts it outwards, twist turns it about
 * itself. For the hips and shoulders, which the IK aims, the angles give the bone's direction in the
 * parent (0, 0: straight down); for the rest they are measured from the standing pose.
 *
 *     MyWorld world(physics);                   // implements se::BalanceWorld
 *     se::BalanceBody body;
 *     body.Build(&world, {spot, yaw});          // standing, balancing
 *     body.Tick(dt);                            // each frame, before the physics steps
 *     body.Push(se::BalanceBody::Spine2, {0.0f, 0.0f, -80.0f});
 */

#include <functional>
#include <memory>
#include <string>

#include <glm.hpp>
#include <gtc/quaternion.hpp>

namespace ppa {
class ProceduralCharacter;
}

namespace se {

// The physics a BalanceBody is built in (Y up; metres, kilograms, seconds). Bodies and joints are
// the caller's ids.
class BalanceWorld {
   public:
    struct Pose {
        glm::vec3 pos{0.0f};
        glm::quat rot{1.0f, 0.0f, 0.0f, 0.0f};
    };
    // A capsule along its body's Y (radius, and the length of the cylinder between the caps), or a box.
    struct Shape {
        bool      box = false;
        float     radius = 0.0f, height = 0.0f;
        glm::vec3 half{0.0f};  // box half extents
    };
    struct Part {
        int   index = 0;  // BalanceBody::PartId
        Shape shape;
        Pose  pose;
        float mass = 1.0f, friction = 0.65f, restitution = 0.05f;
        float damping = 0.04f;        // linear and angular, the share of the speed lost per second
        float minInertia = 0.0025f;   // kg m^2 at least about each principal axis (the light parts stay stable)
        float torsionFriction = 0.0f; // m: a sole's grip against turning on the spot (0: none)
        bool  foot = false;
    };
    // A ball joint holds the child's frame X inside an elliptical cone (half angles about the
    // parent frame's Y and Z) and its twist about X within [twistLo, twistHi]. A hinge turns about Z
    // within [lo, hi].
    struct Joint {
        bool  hinge = false;
        float swingY = 0.0f, swingZ = 0.0f, twistLo = 0.0f, twistHi = 0.0f;
        float lo = 0.0f, hi = 0.0f;
    };
    // A joint's muscle: it turns the child's frame towards `target` (in the parent's frame).
    // Springs: stiffness N m per rad, damping N m s per rad, at most maxTorque N m (axisShare of it
    // about the frame's X, Y and Z). acceleration: stiffness 1/s^2 and damping 1/s on the joint's own
    // load, no cap. servoRate > 0: a velocity servo asking for servoRate x the turn still needed,
    // keeping servoKeep of the speed it has, capped at maxTorque.
    struct Drive {
        glm::quat target{1.0f, 0.0f, 0.0f, 0.0f};
        float     stiffness = 0.0f, damping = 0.0f, maxTorque = 0.0f;
        glm::vec3 axisShare{1.0f};
        bool      acceleration = false;
        float     servoRate = 0.0f, servoKeep = 0.0f;
    };
    struct Hit {
        glm::vec3 point{0.0f}, normal{0.0f, 1.0f, 0.0f};
        int       body = -1;
    };
    // normal: from bodyB towards bodyA.
    using ContactFn = std::function<void(int bodyA, int bodyB, const glm::vec3& point, const glm::vec3& normal)>;

    virtual ~BalanceWorld() = default;

    virtual int  AddPart(const Part& part) = 0;
    virtual void RemoveBody(int body) = 0;
    virtual int  AddJoint(int parent, int child, const Pose& frameParent, const Pose& frameChild, const Joint& joint) = 0;
    virtual void RemoveJoint(int joint) = 0;
    virtual void SetDrive(int joint, const Drive& drive) = 0;
    virtual void IgnorePair(int a, int b) = 0;  // the two never collide

    virtual Pose      GetPose(int body) const = 0;
    virtual Pose      DrawPose(int body) const { return GetPose(body); }  // interpolated for drawing
    virtual glm::vec3 LinearVelocity(int body) const = 0;
    virtual glm::vec3 AngularVelocity(int body) const = 0;
    virtual float     Mass(int body) const = 0;
    virtual glm::vec3 LocalInertia(int body) const = 0;
    // The child frame in the parent frame, as the joint is now (BalanceBody::MappingReport).
    virtual glm::quat JointRelative(int joint) const = 0;

    // Torques last over the coming step (until the world clears them after it).
    virtual void ApplyTorque(int body, const glm::vec3& torque) = 0;
    virtual void ApplyImpulse(int body, const glm::vec3& impulse, const glm::vec3& at) = 0;
    virtual void ApplyCentralImpulse(int body, const glm::vec3& impulse) = 0;
    virtual void SetVelocity(int body, const glm::vec3& linear, const glm::vec3& angular) = 0;

    // Against the ground and what lies on it, never a character: what a foot can stand on.
    virtual bool      Raycast(const glm::vec3& from, const glm::vec3& to, Hit& hit) const = 0;
    virtual glm::vec3 PointVelocity(int body, const glm::vec3& point) const = 0;  // zero for fixed or keyframed bodies
    virtual void      ForEachContact(const ContactFn& fn) const = 0;             // the last step's contacts
    virtual float     Gravity() const = 0;  // m/s^2 along Y (negative: down)
};

class BalanceBody {
   public:
    enum { kParts = 21, kJoints = 20 };
    // The library's parts (ppa::BodyPartId).
    enum PartId {
        Pelvis, ThighL, ShinL, FootL, ThighR, ShinR, FootR, Spine0, Spine1, Spine2, Spine3,
        ClavicleL, UpperArmL, ForearmL, HandL, ClavicleR, UpperArmR, ForearmR, HandR, Neck, Head
    };

    struct Settings {
        // N m per rad of the joints' muscles for each unit of the library's muscleStrength
        // (omega^2): the library gives strengths as a natural frequency squared, which needs a load
        // to become a torque. 2.5: at 1 the legs hold the body standing but a swing leg is too slow
        // for a recovery step (11 of 24 chest pushes held); 2.5 holds all 24, up to 108 N s from any side.
        float driveGain   = 2.5f;
        bool  gravityComp = true;  // the library's subtree gravity compensation (PostureConfig)
        bool  softLimits  = true;  // the library's soft-limit springs (SetSoftLimitsEnabled)
        float partTorqueScale = 1.0f;  // on the torques the library puts on single parts (foot slip, upright)
        // Drives in acceleration mode: muscleStrength and muscleDamping act on each joint's own load
        // (1/s^2, 1/s), as the library's reference solver integrates them, without a torque cap.
        bool  accelDrives = false;
        // Drives as velocity servos, as the library's own Bullet adapter drives its joint motors:
        // speed = this x the library's internalStiffness x the angle still needed (1/s), keeping 0.15
        // of the speed, capped at the library's force cap. 0: springs.
        float servoRate = 0.0f;
        // Checks: > 0 holds every joint at the rest pose with this stiffness (omega^2) and leaves the
        // library out, to see the body stand as a statue on the physics alone.
        float holdRest = 0.0f;
        float footFriction = 1.15f, bodyFriction = 0.65f;
    };

    BalanceBody();
    ~BalanceBody();
    BalanceBody(const BalanceBody&)            = delete;
    BalanceBody& operator=(const BalanceBody&) = delete;

    // The body standing with its feet on the ground at place.pos, facing place.rot's -Z (the
    // library's +y), and the controller on it balancing (BodyBalance + DynamicBalancer). The world
    // must outlive the body (or Destroy it first).
    bool Build(BalanceWorld* world, const BalanceWorld::Pose& place, const Settings& settings);
    bool Build(BalanceWorld* world, const BalanceWorld::Pose& place) { return Build(world, place, Settings{}); }
    void Destroy();
    bool Built() const;

    // Before the physics steps by dt: reads the bodies, runs the library's controller (at 60 Hz),
    // sets the joints' muscles and the torques for the step.
    void Tick(float dt);
    // Every muscle off, no gravity compensation: the library's RelaxAll (a dead body).
    void Relax();
    // Balancing again (after Relax, or after the balancer gave up).
    void Balance();

    // A push (N s, world) at a part's centre of mass.
    void Push(int part, const glm::vec3& impulse);
    // Every part moving at `linear` (m/s, world), none turning: a body built under someone walking.
    void SetVelocity(const glm::vec3& linear);

    // World pose of a part (its centre of mass; X right, Y up, Z back of the body at rest), and the
    // body it is.
    BalanceWorld::Pose         PartPose(int part) const;
    BalanceWorld::Pose         PartDrawPose(int part) const;
    int                        PartBody(int part) const;
    int                        PartOfBody(int body) const;  // -1: not one of ours
    const BalanceWorld::Shape& PartShape(int part) const;
    glm::quat                  ShapeFrame(int part) const;  // the rigid body's frame in the part's (a capsule's Y along the bone)
    static const char*         PartName(int part);
    static int                 Parent(int part);

    // What the controller reads, in the world.
    glm::vec3   CentreOfMass() const;
    glm::vec3   ComVelocity() const;
    float       PelvisHeight() const;  // above the ground under it (m)
    float       HeadHeight() const;
    float       Upright() const;       // dot of the trunk (pelvis to chest) with up: 1 upright
    int         Steps() const;         // steps taken since Build / Balance
    int         Ticks() const;         // the library's ticks since Build: 60 a second at any frame rate
    bool        Failed() const;        // the balancer gave up
    bool        Relaxed() const;
    const char* FailReason() const;
    const char* Phase() const;         // standing, stepping_left, stepping_right, failed, relaxed
    bool        FootDown(int side) const;  // 0 left, 1 right: on the ground this tick
    // Muscle and gravity compensation torques in the last tick (N m, summed).
    float       GravityTorque() const;
    // Checks the angle mapping against the library, after a Tick: the worst joint where the
    // library's own joint frames give other angles than ours, and the worst where our drive target
    // for the angles read is not the joint as it is (rad each, with the joints' names).
    std::string MappingReport() const;

    ppa::ProceduralCharacter& Controller();
    const Settings&           GetSettings() const;
    BalanceWorld::Pose        Place() const;

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace se
