#include "engine/physics/BalanceBody.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <utility>
#include <vector>

#include <gtc/constants.hpp>
#include <ppa/ProceduralPhysicsAnim.h>

namespace se {

namespace {

using V    = glm::vec3;
using Q    = glm::quat;
using Pose = BalanceWorld::Pose;

ppa::Vec3 P(const V& v) { return {v.x, v.y, v.z}; }
V         G(const ppa::Vec3& v) { return {v.x, v.y, v.z}; }
ppa::Quat P(const Q& q) { return {q.x, q.y, q.z, q.w}; }
Q         G(const ppa::Quat& q) { return glm::normalize(Q(q.w, q.x, q.y, q.z)); }

// The library's frame (x right, y forward, z up) in ours (x right, y up, z back): a quarter turn
// about x takes its up (z) to our up (y) and its forward (y) to our forward (-z).
const Q kZup = glm::angleAxis(-glm::half_pi<float>(), V(1.0f, 0.0f, 0.0f));

// The shortest turn taking unit `from` to unit `to`.
Q MinRot(const V& from, const V& to) {
    const float d = glm::dot(from, to);
    if (d < -0.9999f) {
        V axis = std::abs(from.x) < 0.9f ? glm::cross(from, V(1.0f, 0.0f, 0.0f)) : glm::cross(from, V(0.0f, 1.0f, 0.0f));
        return glm::angleAxis(glm::pi<float>(), glm::normalize(axis));
    }
    const V c = glm::cross(from, to);
    return glm::normalize(Q(1.0f + d, c.x, c.y, c.z));
}

float Wrap(float a) {
    while (a > glm::pi<float>()) a -= glm::two_pi<float>();
    while (a < -glm::pi<float>()) a += glm::two_pi<float>();
    return a;
}

V Unit(const V& v, const V& fallback) {
    const float l = glm::length(v);
    return l > 1e-6f ? v / l : fallback;
}

// A joint, in the library's terms. Its zero frame sits on the parent with z along the child's
// bone; the limit cone is centred on the mid angles. The angles the library reads are the mid
// plus the turn from the mid frame to the child's zero frame (swing-twist about z, the library's
// QuatToDriveTwistSwing), so its IK, its limit ellipse and our joint cone all agree.
struct JointMap {
    int   parent = 0, child = 1;
    bool  hinge  = false;
    V     anchor{0.0f};                  // rest, relative to the pelvis
    Q     zero{1.0f, 0.0f, 0.0f, 0.0f};  // zero frame in the part frame (every part rests unturned)
    Q     qMid{1.0f, 0.0f, 0.0f, 0.0f};  // mid frame in the zero frame
    V     mid{0.0f};                     // mid angles (twist, lean1, lean2), physical
    bool  rev1 = false, rev2 = false, revTw = false;
    Pose  frameA, frameB;                // joint frames in the parent's and the child's part frames
    int   joint = -1;
    // Readback: logical angles last tick, for the speeds.
    float l1 = 0, l2 = 0, tw = 0;
    bool  hasLast = false;
};

// The ball joint measures twist about its frame's x and the cone about y and z; the library's
// frame has the bone on z, lean1 about y and lean2 about -x. This turn takes ours onto theirs.
const Q kJointAxes = glm::angleAxis(-glm::half_pi<float>(), V(0.0f, 1.0f, 0.0f));

// Turn from the mid frame for physical angles (twist, lean1, lean2).
Q FromMid(const JointMap& m, float l1, float l2, float tw) { return G(ppa::DriveTwistSwingToQuat({tw - m.mid.x, l1 - m.mid.y, l2 - m.mid.z})); }

const char* const kPartNames[BalanceBody::kParts] = {"pelvis",     "thigh_l",    "shin_l",    "foot_l",     "thigh_r",    "shin_r",  "foot_r",
                                                     "spine0",     "spine1",     "spine2",    "spine3",     "clavicle_l", "upperarm_l", "forearm_l",
                                                     "hand_l",     "clavicle_r", "upperarm_r", "forearm_r", "hand_r",     "neck",    "head"};

}  // namespace

struct BalanceBody::Impl : public ppa::IPhysicsAdapter {
    BalanceWorld*                             world = nullptr;
    Settings                                  settings;
    Pose                                      place;
    Q                                         W{1.0f, 0.0f, 0.0f, 0.0f};  // the library's world frame in ours (rotation)
    ppa::RigDefinition                        rig;
    std::unique_ptr<ppa::ProceduralCharacter> ctl;

    struct Part {
        int                 body = -1;
        V                   rest{0.0f};                        // rest position, library frame, relative to the pelvis
        Q                   shapeRot{1.0f, 0.0f, 0.0f, 0.0f};  // rigid body frame in the part frame
        BalanceWorld::Shape shape;
        V                   bone{0.0f, 0.0f, 1.0f};
        // State as the library reads it (library world frame).
        V     pos{0.0f}, vel{0.0f}, spin{0.0f};
        Q     rot{1.0f, 0.0f, 0.0f, 0.0f};
        float mass = 1.0f;
        V     inertia{0.0f};
        bool  touching = false, ground = false, isFoot = false;
        V     contactPoint{0.0f}, contactNormal{0.0f, 0.0f, 1.0f};
    };
    Part            parts[kParts];
    JointMap        joints[kJoints];
    ppa::JointState state[kJoints];
    float           lastDt  = 1.0f / 60.0f;
    bool            relaxed = false;
    float           gravityTorque = 0.0f;

    // The library ticks at kTick whatever the frame rate; between its ticks the bodies keep the
    // torques of the last one, as at 60 Hz the physics holds them over all the substeps of a frame.
    static constexpr float                 kTick = 1.0f / 60.0f;
    float                                  clock = kTick, sinceTick = 0.0f;
    int                                    ticks = 0;
    std::vector<std::pair<int, glm::vec3>> held;

    // --- Frames ------------------------------------------------------------------------------
    V ToWorld(const V& p) const { return place.pos + W * p; }
    V ToWorldVec(const V& v) const { return W * v; }
    V FromWorld(const V& p) const { return glm::conjugate(W) * (p - place.pos); }
    V FromWorldVec(const V& v) const { return glm::conjugate(W) * v; }

    void Torque(int body, const glm::vec3& t) {
        world->ApplyTorque(body, t);
        held.emplace_back(body, t);
    }

    // --- Build -------------------------------------------------------------------------------
    void Build() {
        rig = ppa::HumanoidRigPreset::CreateStandardAdult();
        // The child joint that gives each part its bone (the first joint below it on its chain).
        int boneJoint[kParts];
        std::fill(std::begin(boneJoint), std::end(boneJoint), -1);
        for (int j = 0; j < kJoints; ++j) {
            const ppa::JointSpec& js = rig.joints[j];
            // Spine3 holds the clavicles and the neck: its bone goes up the neck.
            if (js.parentPartIndex == static_cast<int>(ppa::BodyPartId::Spine3) && js.id != ppa::JointId::LowerNeck) continue;
            if (js.parentPartIndex == static_cast<int>(ppa::BodyPartId::Pelvis) && js.id != ppa::JointId::Spine0) continue;
            if (boneJoint[js.parentPartIndex] < 0) boneJoint[js.parentPartIndex] = j;
        }
        int parentJoint[kParts];
        std::fill(std::begin(parentJoint), std::end(parentJoint), -1);
        for (int j = 0; j < kJoints; ++j) parentJoint[rig.joints[j].childPartIndex] = j;

        for (int i = 0; i < kParts; ++i) {
            const ppa::BodyPartSpec& ps = rig.parts[i];
            Part&                    p  = parts[i];
            p.rest                      = G(ps.restOffsetFromPelvis);
            const V from = parentJoint[i] >= 0 ? G(rig.joints[parentJoint[i]].restAnchorFromPelvis) : p.rest;
            const V to   = boneJoint[i] >= 0 ? G(rig.joints[boneJoint[i]].restAnchorFromPelvis) : p.rest + (p.rest - from);
            float   len  = glm::distance(from, to);
            if (i == Pelvis) {
                p.bone = V(1.0f, 0.0f, 0.0f);  // across the hips
                len    = 0.125f + 2.0f * ps.capsuleRadius;
            } else {
                p.bone = Unit(to - from, V(0.0f, 0.0f, 1.0f));
            }
            p.shape = {};
            if (ps.isBoxFoot) {
                p.shape.box  = true;
                p.shape.half = V(rig.footHalfWidth, rig.footHalfLength, 0.045f);
                p.shapeRot   = Q(1.0f, 0.0f, 0.0f, 0.0f);
            } else {
                p.shape.radius = std::min(ps.capsuleRadius, 0.5f * std::max(len, 0.05f));
                p.shape.height = std::max(0.02f, len - 2.0f * p.shape.radius);
                p.shapeRot     = MinRot(V(0.0f, 1.0f, 0.0f), p.bone);  // the capsule's Y along the bone
            }
        }

        // Standing on the ground: the soles at place.pos.
        const float sole = -(parts[FootL].rest.z - 0.045f);
        const V     pelvisAt(0.0f, 0.0f, sole + 0.003f);
        for (int i = 0; i < kParts; ++i) {
            Part&                    p  = parts[i];
            const ppa::BodyPartSpec& ps = rig.parts[i];
            BalanceWorld::Part       def;
            def.index           = i;
            def.shape           = p.shape;
            def.pose            = {ToWorld(pelvisAt + p.rest), glm::normalize(W * p.shapeRot)};
            def.mass            = ps.mass;
            def.friction        = ps.isBoxFoot ? settings.footFriction : settings.bodyFriction;
            def.restitution     = ps.isBoxFoot ? 0.0f : 0.05f;
            def.torsionFriction = ps.isBoxFoot ? 0.06f : 0.0f;
            def.foot            = ps.isBoxFoot;
            p.body              = world->AddPart(def);
            p.isFoot            = ps.isBoxFoot;
            p.inertia           = world->LocalInertia(p.body);
        }
        // The parts never collide with each other (the library's own Bullet body has no self
        // collision either: its capsules overlap at the trunk).
        for (int i = 0; i < kParts; ++i)
            for (int k = i + 1; k < kParts; ++k) world->IgnorePair(parts[i].body, parts[k].body);

        for (int j = 0; j < kJoints; ++j) BuildJoint(j);
    }

    void BuildJoint(int j) {
        const ppa::JointSpec& js = rig.joints[j];
        JointMap&             m  = joints[j];
        m                        = JointMap{};
        m.parent                 = js.parentPartIndex;
        m.child                  = js.childPartIndex;
        m.hinge                  = js.dofType == ppa::JointDofType::OneDof;
        m.anchor                 = G(js.restAnchorFromPelvis);
        m.rev1                   = js.reverseLean1;
        m.rev2                   = js.reverseLean2;
        m.revTw                  = js.reverseTwist;
        const Part& pp           = parts[m.parent];
        const Part& cp           = parts[m.child];

        if (m.hinge) {
            // Knees and elbows turn about the parent's x (the library's hingeAxisLocal), which is
            // the hinge frame's z. Negative bends a knee back, positive an elbow forward.
            const V X(0.0f, 0.0f, -1.0f), Z(1.0f, 0.0f, 0.0f);
            const Q qH = glm::quat_cast(glm::mat3(X, glm::cross(Z, X), Z));
            m.frameA   = {m.anchor - pp.rest, qH};
            m.frameB   = {m.anchor - cp.rest, qH};
            BalanceWorld::Joint d;
            d.hinge = true;
            d.lo    = js.minLean1;
            d.hi    = js.maxLean1;
            m.joint = world->AddJoint(pp.body, cp.body, BodyFrame(m.parent, m.frameA), BodyFrame(m.child, m.frameB), d);
            return;
        }

        // The zero frame as the library builds it (SynthesizeFallbackJointFrames): z along the
        // child's rest bone (hips straight down, spine and neck straight up), x forward.
        using ppa::JointId;
        const JointId id   = js.id;
        V             bone = Unit(cp.rest - m.anchor, V(0.0f, 0.0f, -1.0f));
        if (id == JointId::LeftHip || id == JointId::RightHip) bone = V(0.0f, 0.0f, -1.0f);
        if ((id >= JointId::Spine0 && id <= JointId::Spine3) || id == JointId::LowerNeck || id == JointId::UpperNeck) bone = V(0.0f, 0.0f, 1.0f);
        V hint(0.0f, 1.0f, 0.0f);
        if (std::abs(glm::dot(bone, hint)) > 0.95f) hint = V(0.0f, 0.0f, 1.0f);
        const V r0 = Unit(hint - bone * glm::dot(hint, bone), V(0.0f, 1.0f, 0.0f));
        const V f0 = Unit(glm::cross(bone, r0), V(1.0f, 0.0f, 0.0f));
        m.zero     = glm::normalize(glm::quat_cast(glm::mat3(r0, f0, bone)));
        m.mid      = V(js.MidTwist(), js.MidLean1(), js.MidLean2());
        m.qMid     = G(ppa::DriveTwistSwingToQuat(P(m.mid)));
        m.frameA   = {m.anchor - pp.rest, glm::normalize(m.zero * m.qMid * kJointAxes)};
        m.frameB   = {m.anchor - cp.rest, glm::normalize(m.zero * kJointAxes)};

        BalanceWorld::Joint d;
        d.swingY  = std::max(0.02f, js.ExtentLean1());
        d.swingZ  = std::max(0.02f, js.ExtentLean2());
        d.twistLo = -std::max(0.02f, js.ExtentTwist());
        d.twistHi = -d.twistLo;
        m.joint   = world->AddJoint(pp.body, cp.body, BodyFrame(m.parent, m.frameA), BodyFrame(m.child, m.frameB), d);
    }

    // A frame given in a part's frame, in its rigid body's.
    Pose BodyFrame(int part, const Pose& f) const {
        const Q inv = glm::conjugate(parts[part].shapeRot);
        return {inv * f.pos, glm::normalize(inv * f.rot)};
    }

    int PartOf(int body) const {
        for (int i = 0; i < kParts; ++i)
            if (parts[i].body == body) return i;
        return -1;
    }

    // --- Reading the bodies ------------------------------------------------------------------
    void Sync(float dt) {
        lastDt = std::clamp(dt, 1e-4f, 0.05f);
        for (Part& p : parts) {
            const Pose pose = world->GetPose(p.body);
            p.pos           = FromWorld(pose.pos);
            p.rot           = glm::normalize(glm::conjugate(W) * pose.rot * glm::conjugate(p.shapeRot));
            p.vel           = FromWorldVec(world->LinearVelocity(p.body));
            p.spin          = FromWorldVec(world->AngularVelocity(p.body));
            p.mass          = world->Mass(p.body);
            p.touching = p.ground = false;
        }
        world->ForEachContact([&](int bodyA, int bodyB, const glm::vec3& point, const glm::vec3& normal) {
            const int a = PartOf(bodyA), b = PartOf(bodyB);
            if ((a >= 0) == (b >= 0)) return;  // ours against ours, or neither
            Part&   p = parts[a >= 0 ? a : b];
            const V n = FromWorldVec(a >= 0 ? normal : -normal);  // towards the part
            p.touching      = true;
            p.contactPoint  = FromWorld(point);
            p.contactNormal = n;
            if (n.z >= 0.35f) p.ground = true;
        });
        // A sole within 2.5 cm of the ground stands on it (contact events come from the last substep
        // only, and none before the first step).
        for (int foot : {static_cast<int>(FootL), static_cast<int>(FootR)}) {
            Part& p = parts[foot];
            if (p.ground) continue;
            const V up = p.rot * V(0.0f, 0.0f, 1.0f);
            if (up.z < 0.6f) continue;
            float lowest = 1e9f;
            for (int c = 0; c < 4; ++c) {
                const V corner(c & 1 ? rig.footHalfWidth : -rig.footHalfWidth, c & 2 ? rig.footHalfLength : -rig.footHalfLength, -0.045f);
                lowest = std::min(lowest, (p.pos + p.rot * corner).z);
            }
            BalanceWorld::Hit hit;
            const V           from = ToWorld(p.pos + V(0.0f, 0.0f, 0.3f)), to = ToWorld(p.pos - V(0.0f, 0.0f, 0.6f));
            if (world->Raycast(from, to, hit) && lowest - FromWorld(hit.point).z < 0.025f) {
                p.ground = p.touching = true;
                p.contactPoint        = FromWorld(hit.point);
                p.contactNormal       = FromWorldVec(hit.normal);
            }
        }
        for (int j = 0; j < kJoints; ++j) {
            JointMap&   m   = joints[j];
            const Part& pp  = parts[m.parent];
            const Part& cp  = parts[m.child];
            const Q     rel = glm::normalize(glm::conjugate(pp.rot) * cp.rot);
            float       l1 = 0, l2 = 0, tw = 0;
            if (m.hinge) {
                l1 = Wrap(2.0f * std::atan2(rel.x, rel.w));  // turn about the parent's x
            } else {
                const Q fromMid = glm::normalize(glm::conjugate(m.zero * m.qMid) * rel * m.zero);
                const V a       = G(ppa::QuatToDriveTwistSwing(P(fromMid)));  // (twist, lean1, lean2)
                tw              = Wrap(m.mid.x + a.x);
                l1              = m.mid.y + a.y;
                l2              = m.mid.z + a.z;
                if (m.rev1) l1 = -l1;
                if (m.rev2) l2 = -l2;
                if (m.revTw) tw = -tw;
            }
            if (!m.hasLast) m.l1 = l1, m.l2 = l2, m.tw = tw;
            state[j].lean1          = l1;
            state[j].lean2          = l2;
            state[j].twist          = tw;
            state[j].lean1Vel       = Wrap(l1 - m.l1) / lastDt;
            state[j].lean2Vel       = Wrap(l2 - m.l2) / lastDt;
            state[j].twistVel       = Wrap(tw - m.tw) / lastDt;
            m.l1 = l1, m.l2 = l2, m.tw = tw, m.hasLast = true;
            state[j].worldAnchor    = P(pp.pos + pp.rot * (m.anchor - pp.rest));
            state[j].worldHingeAxis = P(pp.rot * V(1.0f, 0.0f, 0.0f));
        }
    }

    // --- ppa::IPhysicsAdapter ------------------------------------------------------------------
    ppa::BodyPartState GetPartState(int i) const override {
        ppa::BodyPartState s;
        if (i < 0 || i >= kParts) return s;
        const Part& p       = parts[i];
        s.worldTransform    = ppa::Mat34::FromQuatPos(P(p.rot), P(p.pos));
        s.linearVelocity    = P(p.vel);
        s.angularVelocity   = P(p.spin);
        s.mass              = p.mass;
        s.angularInertia    = P(p.inertia);
        s.isColliding       = p.touching;
        s.isGroundContact   = p.ground;
        s.isExternalContact = p.touching;
        s.lastContactPoint  = P(p.contactPoint);
        s.lastContactNormal = P(p.contactNormal);
        return s;
    }
    ppa::JointState GetJointState(int j) const override { return j >= 0 && j < kJoints ? state[j] : ppa::JointState{}; }

    // The library's muscle (omega^2, 2 zeta omega, N m cap) on a drive.
    void Muscle(BalanceWorld::Drive& d, float strength, float damping, float cap, float internal) const {
        if (settings.servoRate > 0.0f && !settings.accelDrives) {
            d.servoRate = settings.servoRate * std::clamp(internal, 0.02f, 0.95f);
            d.servoKeep = 0.15f;
            d.maxTorque = settings.driveGain * cap;
            return;
        }
        if (settings.accelDrives) {
            d.acceleration = true;
            d.stiffness    = settings.driveGain * strength;
            d.damping      = settings.driveGain * damping;
            d.maxTorque    = 0.0f;
            return;
        }
        d.stiffness = settings.driveGain * strength;
        d.damping   = settings.driveGain * damping;
        d.maxTorque = cap;
    }

    void ApplyJointDrive3Dof(int j, const ppa::JointDriveCommand3Dof& cmd) override {
        if (j < 0 || j >= kJoints) return;
        const JointMap&     m = joints[j];
        BalanceWorld::Drive d;
        if (cmd.driveEnabled) {
            // The command is physical already (the library applied the reverse flags).
            d.target = glm::normalize(glm::conjugate(kJointAxes) * FromMid(m, cmd.targetLean1, cmd.targetLean2, cmd.targetTwist) * kJointAxes);
            Muscle(d, cmd.muscleStrength, cmd.muscleDamping, std::max(cmd.rawLeanForceCap, cmd.rawTwistForceCap), cmd.internalStiffness);
            if (!d.acceleration && d.maxTorque > 0.0f)
                d.axisShare = V(cmd.rawTwistForceCap / std::max(1e-3f, d.maxTorque), cmd.rawLeanForceCap / std::max(1e-3f, d.maxTorque),
                                cmd.rawLeanForceCap / std::max(1e-3f, d.maxTorque));
        } else {
            // Relaxed: only a little damping, so a limp limb does not swing on for ever.
            d.target    = glm::normalize(glm::conjugate(m.frameA.rot) * glm::conjugate(parts[m.parent].rot) * parts[m.child].rot * m.frameB.rot);
            d.damping   = settings.driveGain * cmd.muscleDamping;
            d.maxTorque = 5.0f;
        }
        world->SetDrive(m.joint, d);
    }
    void ApplyJointDrive1Dof(int j, const ppa::JointDriveCommand1Dof& cmd) override {
        if (j < 0 || j >= kJoints) return;
        const JointMap&     m = joints[j];
        BalanceWorld::Drive d;
        const float         angle = cmd.driveEnabled ? cmd.targetAngle : state[j].lean1;
        d.target                  = glm::normalize(glm::conjugate(m.frameA.rot) * glm::angleAxis(angle, V(1.0f, 0.0f, 0.0f)) * m.frameB.rot);
        if (cmd.driveEnabled) {
            Muscle(d, cmd.muscleStrength, cmd.muscleDamping, cmd.rawForceCap, cmd.internalStiffness);
        } else {
            d.damping   = settings.driveGain * cmd.muscleDamping;
            d.maxTorque = 5.0f;
        }
        world->SetDrive(m.joint, d);
    }
    void ApplyJointTorque3Dof(int j, const ppa::Vec3& torque) override {
        if (j < 0 || j >= kJoints) return;
        const V t = ToWorldVec(G(torque));
        // A foot standing on something passes its share straight into the ground. Given to the
        // foot as a free torque it makes the box creep on its contacts, and the stance foot slides
        // from under the body within a few steps.
        const Part& child = parts[joints[j].child];
        if (!(child.isFoot && child.touching)) Torque(child.body, t);
        Torque(parts[joints[j].parent].body, -t);
        gravityTorque += glm::length(t);
    }
    void ApplyJointTorque1Dof(int j, float torque) override {
        if (j < 0 || j >= kJoints) return;
        const V axis = parts[joints[j].parent].rot * V(1.0f, 0.0f, 0.0f);
        ApplyJointTorque3Dof(j, P(axis * torque));
    }
    void ApplyPartTorque(int i, const ppa::Vec3& torque) override {
        if (i >= 0 && i < kParts) Torque(parts[i].body, ToWorldVec(G(torque)) * settings.partTorqueScale);
    }
    void ApplyPartImpulse(int i, const ppa::Vec3& impulse, const ppa::Vec3& at) override {
        if (i >= 0 && i < kParts) world->ApplyImpulse(parts[i].body, ToWorldVec(G(impulse)), ToWorld(G(at)));
    }
    // A force over the coming frame: its impulse now.
    void ApplyPartForce(int i, const ppa::Vec3& force) override {
        if (i >= 0 && i < kParts) world->ApplyCentralImpulse(parts[i].body, ToWorldVec(G(force)) * lastDt);
    }
    ppa::RayProbeHit CastEnvironmentRay(const ppa::Vec3& from, const ppa::Vec3& to) const override {
        ppa::RayProbeHit  out;
        BalanceWorld::Hit hit;
        if (!world->Raycast(ToWorld(G(from)), ToWorld(G(to)), hit)) return out;
        out.hit         = true;
        out.hitPosition = P(FromWorld(hit.point));
        out.hitNormal   = P(FromWorldVec(hit.normal));
        out.distance    = glm::distance(FromWorld(hit.point), G(from));
        if (hit.body >= 0) out.hitVelocity = P(FromWorldVec(world->PointVelocity(hit.body, hit.point)));
        return out;
    }
    ppa::Vec3 GetGravity() const override { return {0.0f, 0.0f, world->Gravity()}; }
};

BalanceBody::BalanceBody() : impl_(std::make_unique<Impl>()) {}
BalanceBody::~BalanceBody() { Destroy(); }

bool BalanceBody::Build(BalanceWorld* world, const Pose& place, const Settings& settings) {
    Destroy();
    if (!world) return false;
    Impl& m     = *impl_;
    m.world     = world;
    m.settings  = settings;
    m.place     = place;
    m.clock     = Impl::kTick;  // the first Tick runs the library
    m.sinceTick = 0.0f;
    m.ticks     = 0;
    m.held.clear();
    m.W = glm::normalize(place.rot * kZup);
    m.Build();
    m.ctl                      = std::make_unique<ppa::ProceduralCharacter>(m.rig);
    ppa::PostureConfig posture = m.ctl->GetPostureConfig();
    posture.enabled            = settings.gravityComp;
    m.ctl->SetPostureConfig(posture);
    m.ctl->SetSoftLimitsEnabled(settings.softLimits);
    Balance();
    return true;
}

void BalanceBody::Destroy() {
    Impl& m = *impl_;
    if (!m.world) return;
    for (auto& j : m.joints)
        if (j.joint >= 0) m.world->RemoveJoint(j.joint), j.joint = -1, j.hasLast = false;
    for (auto& p : m.parts)
        if (p.body >= 0) m.world->RemoveBody(p.body), p.body = -1;
    m.ctl.reset();
    m.held.clear();
    m.world = nullptr;
}

bool BalanceBody::Built() const { return impl_->world != nullptr; }

void BalanceBody::Tick(float dt) {
    Impl& m = *impl_;
    if (!m.world || !m.ctl) return;
    m.clock += dt;
    m.sinceTick += dt;
    if (m.clock + 1e-5f < Impl::kTick) {
        for (const auto& h : m.held) m.world->ApplyTorque(h.first, h.second);
        return;
    }
    m.clock     = std::clamp(m.clock - Impl::kTick, 0.0f, Impl::kTick);
    dt          = m.sinceTick;  // what has passed since the last tick (1/60 on average)
    m.sinceTick = 0.0f;
    m.held.clear();
    ++m.ticks;
    m.gravityTorque = 0.0f;
    m.Sync(dt);
    if (m.settings.holdRest > 0.0f) {
        for (const JointMap& j : m.joints) {
            BalanceWorld::Drive d;
            d.target    = glm::normalize(glm::conjugate(j.frameA.rot) * j.frameB.rot);
            d.stiffness = m.settings.holdRest;
            d.damping   = 2.0f * std::sqrt(m.settings.holdRest);
            d.maxTorque = 600.0f;
            m.world->SetDrive(j.joint, d);
        }
        return;
    }
    m.ctl->Step(m, std::clamp(dt, 1e-4f, 0.05f));
}

std::string BalanceBody::MappingReport() const {
    const Impl& m = *impl_;
    if (!m.world || !m.ctl) return {};
    float       worstFrames = 0.0f, worstDrive = 0.0f;
    const char *atFrames = "", *atDrive = "";
    for (int j = 0; j < kJoints; ++j) {
        const JointMap&        jm   = m.joints[j];
        const ppa::JointState& mine = m.state[j];
        const auto             id   = static_cast<ppa::JointId>(j);
        float                  l1 = mine.lean1, l2 = mine.lean2, tw = mine.twist;
        if (jm.rev1) l1 = -l1;
        if (jm.rev2) l2 = -l2;
        if (jm.revTw) tw = -tw;
        Q target;
        if (jm.hinge) {
            target = glm::normalize(glm::conjugate(jm.frameA.rot) * glm::angleAxis(l1, V(1.0f, 0.0f, 0.0f)) * jm.frameB.rot);
        } else {
            target                     = glm::normalize(glm::conjugate(kJointAxes) * FromMid(jm, l1, l2, tw) * kJointAxes);
            const ppa::JointState& lib = m.ctl->GetJointState(id);
            const Q                qP = G(lib.jointFrameParent.ToQuat()), qC = G(lib.jointFrameChild.ToQuat());
            const V                a = G(ppa::QuatToDriveTwistSwing(P(glm::normalize(glm::conjugate(qP) * qC))));
            const float            e = std::max({std::abs(Wrap(jm.mid.x + a.x - tw)), std::abs(jm.mid.y + a.y - l1), std::abs(jm.mid.z + a.z - l2)});
            if (e > worstFrames) worstFrames = e, atFrames = m.rig.joints[j].name;
        }
        const Q     actual = m.world->JointRelative(jm.joint);
        const Q     diff   = glm::normalize(glm::conjugate(target) * actual);
        const float e      = 2.0f * std::acos(std::min(1.0f, std::abs(diff.w)));
        if (e > worstDrive) worstDrive = e, atDrive = m.rig.joints[j].name;
    }
    char line[160];
    std::snprintf(line, sizeof line, "frames %.4f (%s)  drive %.4f (%s)", worstFrames, atFrames, worstDrive, atDrive);
    return line;
}

void BalanceBody::Relax() {
    if (!impl_->ctl) return;
    ppa::RelaxAllParams relax;
    impl_->ctl->Configure(relax);
    impl_->relaxed = true;
}

void BalanceBody::Balance() {
    if (!impl_->ctl) return;
    impl_->ctl->StopAllBehaviors();
    ppa::BodyBalanceParams balance;
    balance.start = true;
    impl_->ctl->Configure(balance);  // starts the dynamic balancer too, also one that had failed
    impl_->relaxed = false;
}

void BalanceBody::Push(int part, const glm::vec3& impulse) {
    if (!impl_->world || part < 0 || part >= kParts) return;
    const int body = impl_->parts[part].body;
    impl_->world->ApplyImpulse(body, impulse, impl_->world->GetPose(body).pos);
}

void BalanceBody::SetVelocity(const glm::vec3& linear) {
    if (!impl_->world) return;
    for (const auto& p : impl_->parts) impl_->world->SetVelocity(p.body, linear, glm::vec3(0.0f));
}

Pose BalanceBody::PartPose(int part) const {
    const Impl& m = *impl_;
    if (!m.world || part < 0 || part >= kParts) return {};
    const Pose b = m.world->GetPose(m.parts[part].body);
    return {b.pos, glm::normalize(b.rot * glm::conjugate(m.parts[part].shapeRot))};
}
Pose BalanceBody::PartDrawPose(int part) const {
    const Impl& m = *impl_;
    if (!m.world || part < 0 || part >= kParts) return {};
    const Pose b = m.world->DrawPose(m.parts[part].body);
    return {b.pos, glm::normalize(b.rot * glm::conjugate(m.parts[part].shapeRot))};
}
int BalanceBody::PartBody(int part) const { return part >= 0 && part < kParts ? impl_->parts[part].body : -1; }
int BalanceBody::PartOfBody(int body) const { return impl_->world && body >= 0 ? impl_->PartOf(body) : -1; }
const BalanceWorld::Shape& BalanceBody::PartShape(int part) const { return impl_->parts[std::clamp(part, 0, kParts - 1)].shape; }
glm::quat BalanceBody::ShapeFrame(int part) const { return impl_->parts[std::clamp(part, 0, kParts - 1)].shapeRot; }
const char* BalanceBody::PartName(int part) { return part >= 0 && part < kParts ? kPartNames[part] : ""; }
int         BalanceBody::Parent(int part) {
    static const ppa::RigDefinition rig = ppa::HumanoidRigPreset::CreateStandardAdult();
    return part >= 0 && part < kParts ? rig.parts[part].parentPartIndex : -1;
}

glm::vec3 BalanceBody::CentreOfMass() const {
    const Impl& m = *impl_;
    if (!m.world) return glm::vec3(0.0f);
    glm::vec3 sum(0.0f);
    float     mass = 0.0f;
    for (const auto& p : m.parts) {
        const float w = m.world->Mass(p.body);
        sum += m.world->GetPose(p.body).pos * w;
        mass += w;
    }
    return mass > 0.0f ? sum / mass : sum;
}
glm::vec3 BalanceBody::ComVelocity() const {
    const Impl& m = *impl_;
    if (!m.world) return glm::vec3(0.0f);
    glm::vec3 sum(0.0f);
    float     mass = 0.0f;
    for (const auto& p : m.parts) {
        const float w = m.world->Mass(p.body);
        sum += m.world->LinearVelocity(p.body) * w;
        mass += w;
    }
    return mass > 0.0f ? sum / mass : sum;
}
float BalanceBody::PelvisHeight() const { return impl_->ctl ? impl_->ctl->GetMetrics().pelvisHeightAboveGround : 0.0f; }
float BalanceBody::HeadHeight() const { return impl_->ctl ? impl_->ctl->GetMetrics().headHeightAboveGround : 0.0f; }
float BalanceBody::Upright() const { return impl_->ctl ? impl_->ctl->GetMetrics().uprightDot : 0.0f; }
int   BalanceBody::Steps() const { return impl_->ctl ? impl_->ctl->GetDiagnostics().totalStepsTaken : 0; }
int   BalanceBody::Ticks() const { return impl_->ticks; }
bool  BalanceBody::Failed() const { return impl_->ctl && impl_->ctl->GetDiagnostics().stepPhase == ppa::BalanceStepPhase::Failed; }
bool  BalanceBody::Relaxed() const { return impl_->relaxed; }
const char* BalanceBody::FailReason() const {
    if (!impl_->ctl) return "none";
    switch (impl_->ctl->GetDiagnostics().failReason) {
        case ppa::BalanceFailReason::MaxStepsExceeded: return "max_steps";
        case ppa::BalanceFailReason::PelvisTooLow: return "pelvis_low";
        case ppa::BalanceFailReason::ExcessiveLean: return "lean";
        case ppa::BalanceFailReason::AirborneTimeout: return "airborne";
        default: return "none";
    }
}
const char* BalanceBody::Phase() const {
    if (!impl_->ctl) return "none";
    if (impl_->relaxed) return "relaxed";
    switch (impl_->ctl->GetDiagnostics().stepPhase) {
        case ppa::BalanceStepPhase::Standing: return "standing";
        case ppa::BalanceStepPhase::SteppingLeft: return "stepping_left";
        case ppa::BalanceStepPhase::SteppingRight: return "stepping_right";
        default: return "failed";
    }
}
bool  BalanceBody::FootDown(int side) const { return impl_->parts[side == 0 ? FootL : FootR].ground; }
float BalanceBody::GravityTorque() const { return impl_->gravityTorque; }
ppa::ProceduralCharacter& BalanceBody::Controller() { return *impl_->ctl; }
const BalanceBody::Settings& BalanceBody::GetSettings() const { return impl_->settings; }
Pose                         BalanceBody::Place() const { return impl_->place; }

}  // namespace se
