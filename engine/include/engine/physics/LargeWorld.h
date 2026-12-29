#pragma once

#include <btBulletDynamicsCommon.h>
#include <vector>

namespace se {

// Which bounds that overlap become a pair: the layers, as Bullet has it, and one of the two free to
// move. Two that are placed by hand or fixed push nothing.
// (A body that changes between the two is taken out of the world and put back.)
struct MovedPairs : btOverlapFilterCallback {
    bool needBroadphaseCollision(btBroadphaseProxy* a, btBroadphaseProxy* b) const override;
};

// Bullet's tree of bodies, its rays tried against the three axes of a box at once.
class BodyTree : public btDbvtBroadphase {
   public:
    BodyTree() { getOverlappingPairCache()->setOverlapFilterCallback(&moved_); }

    // What is looked for along a line, by a point or by a box carried along it.
    struct Search {
        btVector3       from, to;
        btVector3       boxMin{0, 0, 0}, boxMax{0, 0, 0};
        const btScalar* closest = nullptr;  // the nearest hit so far, of the line's length: nothing past it is asked about
    };

    void rayTest(const btVector3& from, const btVector3& to, btBroadphaseRayCallback& met, const btVector3& boxMin = btVector3(0, 0, 0),
                 const btVector3& boxMax = btVector3(0, 0, 0)) override;
    void Walk(const Search& search, btBroadphaseRayCallback& met) const;

    // `body` was put somewhere else and its bounds are still those of where it was, till the next step.
    void BoundsLate(const btCollisionObject& body);
    void BoundsRight() { late_ = false; }

   private:
    MovedPairs moved_;
    bool       late_ = false;
};

// A Bullet world for a level of tens of thousands of fixed bodies and a few hundred that move: to the bit what
// btDiscreteDynamicsWorld gives, without going through the fixed ones several times a substep.
//
// Bodies are woken with Wake and KeepAwake, not on the body: a fixed one that is awake is gone through as well.
class LargeWorld : public btDiscreteDynamicsWorld {
   public:
    LargeWorld(btDispatcher* dispatcher, BodyTree* tree, btConstraintSolver* solver, btCollisionConfiguration* config);

    void Wake(btRigidBody& body);
    void KeepAwake(btRigidBody& body, bool awake);
    void Sweep(const btConvexShape& shape, const btTransform& from, const btTransform& to, ConvexResultCallback& met) const;

    void rayTest(const btVector3& from, const btVector3& to, RayResultCallback& met) const override;
    void addCollisionObject(btCollisionObject* object, int group, int mask) override;
    void removeCollisionObject(btCollisionObject* object) override;
    void removeRigidBody(btRigidBody* body) override;
    void updateAabbs() override;

   protected:
    void saveKinematicState(btScalar timeStep) override;
    void calculateSimulationIslands() override;

   private:
    const std::vector<int>& Stirring();  // places in the array of bodies, in order, of all but the fixed ones asleep
    void                    Stirs(const btCollisionObject& object);
    void                    Forget(int place);
    void                    UniteAcross(const btCollisionObject* a, const btCollisionObject* b);

    BodyTree*         tree_;
    std::vector<char> stirs_;  // by place in the array of bodies
    std::vector<int>  stirring_;
    bool              listed_ = false;
};

}  // namespace se
