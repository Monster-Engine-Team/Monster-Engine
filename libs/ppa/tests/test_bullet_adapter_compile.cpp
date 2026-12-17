// Compile and API-contract verification test for BulletMultiBodyAdapter.hpp.
// Uses minimal exact-signature Bullet Physics 3 Featherstone stubs so CI and local builds
// verify zero syntax/type/warning issues even without Bullet installed on the build machine.

#define PPA_BULLET_HEADERS_INCLUDED

#include <cmath>
#include <iostream>
#include <vector>

using btScalar = float;

struct btVector3
{
    btScalar m_x = 0, m_y = 0, m_z = 0;
    btVector3() = default;
    btVector3(btScalar x, btScalar y, btScalar z) : m_x(x), m_y(y), m_z(z) {}
    btScalar x() const { return m_x; }
    btScalar y() const { return m_y; }
    btScalar z() const { return m_z; }
    btVector3 operator-() const { return {-m_x, -m_y, -m_z}; }
};

struct btQuaternion
{
    btScalar m_x = 0, m_y = 0, m_z = 0, m_w = 1;
    btQuaternion() = default;
    btQuaternion(btScalar x, btScalar y, btScalar z, btScalar w) : m_x(x), m_y(y), m_z(z), m_w(w) {}
    btScalar x() const { return m_x; }
    btScalar y() const { return m_y; }
    btScalar z() const { return m_z; }
    btScalar w() const { return m_w; }
    btQuaternion inverse() const { return {-m_x, -m_y, -m_z, m_w}; }
};

struct btTransform
{
    btQuaternion m_rot{0, 0, 0, 1};
    btVector3 m_origin{0, 0, 0};
    void setIdentity() { m_rot = {0, 0, 0, 1}; m_origin = {0, 0, 0}; }
    void setOrigin(const btVector3& o) { m_origin = o; }
    const btVector3& getOrigin() const { return m_origin; }
    btQuaternion getRotation() const { return m_rot; }
};

struct btCollisionShape
{
    virtual ~btCollisionShape() = default;
    virtual void calculateLocalInertia(btScalar mass, btVector3& inertia) const
    {
        inertia = btVector3(mass * 0.05f, mass * 0.05f, mass * 0.05f);
    }
};

struct btBoxShape : public btCollisionShape
{
    btVector3 halfExtents;
    explicit btBoxShape(const btVector3& he) : halfExtents(he) {}
};

struct btCapsuleShapeZ : public btCollisionShape
{
    btScalar radius = 0, height = 0;
    btCapsuleShapeZ(btScalar r, btScalar h) : radius(r), height(h) {}
};

struct btBroadphaseProxy
{
    void* m_clientObject = nullptr;
};

struct btCollisionObject
{
    virtual ~btCollisionObject() = default;
    btCollisionShape* m_shape = nullptr;
    btTransform m_worldTr{};
    btScalar m_friction = 0.5f;
    void setCollisionShape(btCollisionShape* s) { m_shape = s; }
    void setWorldTransform(const btTransform& tr) { m_worldTr = tr; }
    void setFriction(btScalar f) { m_friction = f; }
    btScalar getFriction() const { return m_friction; }
};

struct btMultiBody;

struct btMultiBodyLinkCollider : public btCollisionObject
{
    btMultiBody* m_multiBody = nullptr;
    int m_link = -1;
    btMultiBodyLinkCollider(btMultiBody* mb, int link) : m_multiBody(mb), m_link(link) {}
    static const btMultiBodyLinkCollider* upcast(const btCollisionObject* col)
    {
        return dynamic_cast<const btMultiBodyLinkCollider*>(col);
    }
};

struct btMultiBodyLink
{
    btTransform m_cachedWorldTransform{};
    btMultiBodyLinkCollider* m_collider = nullptr;
    btScalar m_mass = 1.0f;
    int m_parent = -1;
};

struct btMultiBody
{
    int m_numLinks = 0;
    btScalar m_baseMass = 10.0f;
    btTransform m_baseTr{};
    btVector3 m_baseVel{0, 0, 0};
    btVector3 m_baseOmega{0, 0, 0};
    btMultiBodyLinkCollider* m_baseCollider = nullptr;
    std::vector<btMultiBodyLink> m_links;
    std::vector<btScalar> m_jointPos;
    std::vector<btScalar> m_jointVel;
    int torque3Calls = 0;
    int torque1Calls = 0;

    btMultiBody(int nLinks, btScalar mass, const btVector3&, bool, bool)
        : m_numLinks(nLinks), m_baseMass(mass), m_links(static_cast<size_t>(nLinks)),
          m_jointPos(static_cast<size_t>(nLinks * 4), 0.0f),
          m_jointVel(static_cast<size_t>(nLinks * 3), 0.0f)
    {
        for (int i = 0; i < nLinks; ++i)
            m_jointPos[static_cast<size_t>(i * 4 + 3)] = 1.0f; // identity quat w
    }

    int getNumLinks() const { return m_numLinks; }
    void setBasePos(const btVector3& p) { m_baseTr.setOrigin(p); }
    void setWorldToBaseRot(const btQuaternion& q) { m_baseTr.m_rot = q.inverse(); }
    void setCanSleep(bool) {}
    void setHasSelfCollision(bool) {}
    void setLinearDamping(btScalar) {}
    void setAngularDamping(btScalar) {}
    void useGlobalVelocities(bool) {}
    void setBaseCollider(btMultiBodyLinkCollider* c) { m_baseCollider = c; }
    void finalizeMultiDof() {}

    void setupSpherical(int i, btScalar mass, const btVector3&, int parent,
                        const btQuaternion&, const btVector3&, const btVector3&, bool)
    {
        m_links[static_cast<size_t>(i)].m_mass = mass;
        m_links[static_cast<size_t>(i)].m_parent = parent;
    }

    void setupRevolute(int i, btScalar mass, const btVector3&, int parent,
                       const btQuaternion&, const btVector3&, const btVector3&, const btVector3&, bool)
    {
        m_links[static_cast<size_t>(i)].m_mass = mass;
        m_links[static_cast<size_t>(i)].m_parent = parent;
    }

    const btTransform& getBaseWorldTransform() const { return m_baseTr; }
    const btVector3& getBaseVel() const { return m_baseVel; }
    const btVector3& getBaseOmega() const { return m_baseOmega; }
    btScalar getBaseMass() const { return m_baseMass; }

    btMultiBodyLink& getLink(int i) { return m_links[static_cast<size_t>(i)]; }
    const btMultiBodyLink& getLink(int i) const { return m_links[static_cast<size_t>(i)]; }

    const btScalar* getJointPosMultiDof(int i) const { return &m_jointPos[static_cast<size_t>(i * 4)]; }
    const btScalar* getJointVelMultiDof(int i) const { return &m_jointVel[static_cast<size_t>(i * 3)]; }

    void addJointTorqueMultiDof(int, const btScalar*) { ++torque3Calls; }
    void addJointTorque(int, btScalar) { ++torque1Calls; }
    void addBaseTorque(const btVector3&) {}
    void addLinkTorque(int, const btVector3&) {}
    void addBaseForce(const btVector3&) {}
    void addLinkForce(int, const btVector3&) {}
};

struct btMultiBodyConstraint
{
    virtual ~btMultiBodyConstraint() = default;
};

struct btMultiBodyJointMotor : public btMultiBodyConstraint
{
    btScalar lastTarget = 0, lastKp = 0, lastMaxImp = 0;
    btMultiBodyJointMotor(btMultiBody*, int, btScalar, btScalar maxImp) : lastMaxImp(maxImp) {}
    void setPositionTarget(btScalar target, btScalar kp = 1.0f) { lastTarget = target; lastKp = kp; }
    void setVelocityTarget(btScalar, btScalar = 1.0f) {}
    void setMaxAppliedImpulse(btScalar maxImp) { lastMaxImp = maxImp; }
};

struct btMultiBodySphericalJointMotor : public btMultiBodyConstraint
{
    btQuaternion lastTarget{0, 0, 0, 1};
    btScalar lastKp = 0, lastMaxImp = 0, lastErp = 0;
    btMultiBodySphericalJointMotor(btMultiBody*, int, btScalar maxImp) : lastMaxImp(maxImp) {}
    void setPositionTarget(const btQuaternion& target, btScalar kp = 1.0f) { lastTarget = target; lastKp = kp; }
    void setVelocityTarget(const btVector3&, btScalar = 1.0f) {}
    void setMaxAppliedImpulse(btScalar maxImp) { lastMaxImp = maxImp; }
    void setErp(btScalar erp) { lastErp = erp; }
};

struct btMultiBodyJointLimitConstraint : public btMultiBodyConstraint
{
    btMultiBodyJointLimitConstraint(btMultiBody*, int, btScalar, btScalar) {}
};

struct btMultiBodySphericalJointLimit : public btMultiBodyConstraint
{
    btMultiBodySphericalJointLimit(btMultiBody*, int, btScalar, btScalar, btScalar, btScalar) {}
};

struct btManifoldPoint
{
    btScalar m_dist = 0.0f;
    btVector3 m_normalWorldOnB{0, 1, 0};
    btVector3 m_posA{0, 0, 0}, m_posB{0, 0, 0};
    btScalar getDistance() const { return m_dist; }
    const btVector3& getPositionWorldOnA() const { return m_posA; }
    const btVector3& getPositionWorldOnB() const { return m_posB; }
};

struct btPersistentManifold
{
    const btCollisionObject* m_body0 = nullptr;
    const btCollisionObject* m_body1 = nullptr;
    std::vector<btManifoldPoint> m_pts;
    int getNumContacts() const { return static_cast<int>(m_pts.size()); }
    const btCollisionObject* getBody0() const { return m_body0; }
    const btCollisionObject* getBody1() const { return m_body1; }
    const btManifoldPoint& getContactPoint(int i) const { return m_pts[static_cast<size_t>(i)]; }
};

struct btDispatcher
{
    std::vector<btPersistentManifold> manifolds;
    int getNumManifolds() const { return static_cast<int>(manifolds.size()); }
    btPersistentManifold* getManifoldByIndexInternal(int i) { return &manifolds[static_cast<size_t>(i)]; }
};

struct btCollisionWorld
{
    struct ClosestRayResultCallback
    {
        btVector3 m_from, m_to;
        bool m_hit = false;
        btVector3 m_hitPointWorld{0, 0, 0};
        btVector3 m_hitNormalWorld{0, 1, 0};
        ClosestRayResultCallback(const btVector3& f, const btVector3& t) : m_from(f), m_to(t) {}
        virtual ~ClosestRayResultCallback() = default;
        virtual bool needsCollision(btBroadphaseProxy*) const { return true; }
        bool hasHit() const { return m_hit; }
    };
};

struct btMultiBodyDynamicsWorld
{
    btVector3 m_gravity{0, -9.81f, 0};
    btDispatcher m_dispatcher{};
    int addedMultiBodies = 0;
    int addedConstraints = 0;
    int addedColliders = 0;

    void addMultiBody(btMultiBody*) { ++addedMultiBodies; }
    void removeMultiBody(btMultiBody*) {}
    void addMultiBodyConstraint(btMultiBodyConstraint*) { ++addedConstraints; }
    void removeMultiBodyConstraint(btMultiBodyConstraint*) {}
    void addCollisionObject(btCollisionObject*) { ++addedColliders; }
    void removeCollisionObject(btCollisionObject*) {}
    btDispatcher* getDispatcher() { return &m_dispatcher; }
    const btVector3& getGravity() const { return m_gravity; }

    void rayTest(const btVector3& from, const btVector3&, btCollisionWorld::ClosestRayResultCallback& cb) const
    {
        cb.m_hit = true;
        cb.m_hitPointWorld = btVector3(from.x(), 0.0f, from.z());
        cb.m_hitNormalWorld = btVector3(0.0f, 1.0f, 0.0f);
    }
};

#include "ppa/ProceduralPhysicsAnim.h"
#include "ppa/adapters/BulletMultiBodyAdapter.hpp"

int main()
{
    const ppa::RigDefinition rig = ppa::HumanoidRigPreset::CreateStandardAdult();
    btMultiBodyDynamicsWorld world;

    ppa::BulletAdapterConfig cfg{};
    cfg.worldUp = ppa::BulletWorldUpAxis::YUp;
    cfg.footFriction = 1.15f;

    ppa::BulletMultiBodyAdapter adapter(&world, rig, cfg);
    btMultiBody* mb = adapter.BuildHumanoidMultiBody({0.0f, 0.0f, rig.standingPelvisHeight});
    if (!mb)
    {
        std::cerr << "[FAIL] BuildHumanoidMultiBody returned null\n";
        return 1;
    }

    // Verify 1 multiBody, 21 colliders, 40 constraints (20 motors + 20 limits)
    if (world.addedMultiBodies != 1 || world.addedColliders != 21 || world.addedConstraints != 40)
    {
        std::cerr << "[FAIL] Unexpected Bullet resource counts: mb=" << world.addedMultiBodies
                  << " col=" << world.addedColliders << " con=" << world.addedConstraints << "\n";
        return 1;
    }

    // Verify foot friction >= 1.15 on both LeftFoot (link 2) and RightFoot (link 5)
    if (mb->getLink(2).m_collider->getFriction() < 1.1f || mb->getLink(5).m_collider->getFriction() < 1.1f)
    {
        std::cerr << "[FAIL] Foot friction not configured properly\n";
        return 1;
    }

    // Inject mock floor contact on LeftFoot & RightFoot and step ProceduralCharacter
    btCollisionObject floorObj;
    btPersistentManifold mfLeft{mb->getLink(2).m_collider, &floorObj, {btManifoldPoint{}}};
    btPersistentManifold mfRight{mb->getLink(5).m_collider, &floorObj, {btManifoldPoint{}}};
    world.m_dispatcher.manifolds.push_back(mfLeft);
    world.m_dispatcher.manifolds.push_back(mfRight);

    // Sync cached transforms to standing pose
    for (int j = 0; j < ppa::kJointCount; ++j)
    {
        const ppa::Vec3 pos = ppa::Vec3{0.0f, 0.0f, rig.standingPelvisHeight} + rig.parts[j + 1].restOffsetFromPelvis;
        mb->getLink(j).m_cachedWorldTransform.setOrigin(adapter.ToBulletVec(pos));
    }

    ppa::ProceduralCharacter character(rig);
    ppa::BodyBalanceParams bb{};
    bb.start = true;
    character.Configure(bb);

    adapter.SyncFromWorld(1.0f / 60.0f);
    character.Step(adapter, 1.0f / 60.0f);

    const ppa::DiagnosticSnapshot& diag = character.GetDiagnostics();
    if (!diag.leftFootGrounded || !diag.rightFootGrounded || mb->torque3Calls == 0)
    {
        std::cerr << "[FAIL] Bullet adapter ground contacts or ZMP torques did not fire\n";
        return 1;
    }

    // Verify Y-up <-> Z-up roundtrip
    const ppa::Vec3 sample{1.2f, -3.4f, 5.6f};
    const ppa::Vec3 back = adapter.FromBulletVec(adapter.ToBulletVec(sample));
    if (std::fabs(back.x - sample.x) > 1e-5f || std::fabs(back.y - sample.y) > 1e-5f || std::fabs(back.z - sample.z) > 1e-5f)
    {
        std::cerr << "[FAIL] Y-Up <-> Z-Up coordinate mapping mismatch\n";
        return 1;
    }

    std::cout << "[PASS] BulletMultiBodyAdapter compile & contract verification succeeded ("
              << mb->torque3Calls << " 3-DOF torques, " << mb->torque1Calls << " 1-DOF torques).\n";
    return 0;
}
