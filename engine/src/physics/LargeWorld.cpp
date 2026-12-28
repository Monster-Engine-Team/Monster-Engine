#include "engine/physics/LargeWorld.h"

#include <BulletCollision/CollisionDispatch/btSimulationIslandManager.h>
#include <LinearMath/btTransformUtil.h>
#include <emmintrin.h>

namespace se {

namespace {

// m: how far before the bounds of its body a hit may be told (the bounds are 2 cm wider than the body already).
constexpr float kBoundsSlack = 0.02f;

// How a line goes through bounds: btRayAabb2's distances, the three axes at once.
struct Line {
    __m128 from, inverse, boxMin, boxMax;
    float  length;

    Line(const BodyTree::Search& s, const btBroadphaseRayCallback& met)
        : from(_mm_loadu_ps(s.from)), inverse(_mm_loadu_ps(met.m_rayDirectionInverse)), boxMin(_mm_loadu_ps(s.boxMin)), boxMax(_mm_loadu_ps(s.boxMax)), length(met.m_lambda_max) {}

    bool Meets(const btDbvtVolume& bounds, float& enter) const {
        const __m128 a  = _mm_mul_ps(_mm_sub_ps(_mm_sub_ps(_mm_loadu_ps(bounds.Mins()), boxMax), from), inverse);
        const __m128 b  = _mm_mul_ps(_mm_sub_ps(_mm_sub_ps(_mm_loadu_ps(bounds.Maxs()), boxMin), from), inverse);
        const __m128 in = _mm_min_ps(a, b), out = _mm_max_ps(a, b);
        const auto   y = [](__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 1, 1, 1)); };
        const auto   z = [](__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(2, 2, 2, 2)); };
        enter             = _mm_cvtss_f32(_mm_max_ss(_mm_max_ss(in, y(in)), z(in)));
        const float leave = _mm_cvtss_f32(_mm_min_ss(_mm_min_ss(out, y(out)), z(out)));
        return enter <= leave && enter < length && leave > 0.0f;
    }
};

// In the order Bullet goes through the tree: of two hits as near, the first asked about counts.
void WalkTree(const btDbvtNode* root, const Line& line, const btScalar* closest, btBroadphaseRayCallback& met) {
    if (!root) return;
    thread_local std::vector<const btDbvtNode*> waiting(128);
    size_t                                      count = 0;
    waiting[count++]                                  = root;
    while (count > 0) {
        const btDbvtNode* node  = waiting[--count];
        float             enter = 0.0f;
        if (!line.Meets(node->volume, enter)) continue;
        if (closest && enter > *closest * line.length + kBoundsSlack) continue;
        if (node->isleaf()) {
            met.process(static_cast<const btDbvtProxy*>(node->data));
            continue;
        }
        if (count + 2 > waiting.size()) waiting.resize(waiting.size() * 2);
        waiting[count++] = node->childs[0];
        waiting[count++] = node->childs[1];
    }
}

// What btCollisionWorld's rays and sweeps hand to the tree.
struct AlongLine : btBroadphaseRayCallback {
    AlongLine(const btVector3& from, const btVector3& to) {
        const btVector3 way  = to - from;
        const btVector3 unit = way.fuzzyZero() ? btVector3(0, 0, 0) : way.normalized();
        for (int i = 0; i < 3; ++i) {
            m_rayDirectionInverse[i] = unit[i] == btScalar(0.0) ? btScalar(BT_LARGE_FLOAT) : btScalar(1.0) / unit[i];
            m_signs[i]               = m_rayDirectionInverse[i] < 0.0;
        }
        m_lambda_max = unit.dot(way);
    }
};

struct RayMet : AlongLine {
    btTransform                          from, to;
    btCollisionWorld::RayResultCallback& result;

    RayMet(const btVector3& a, const btVector3& b, btCollisionWorld::RayResultCallback& r)
        : AlongLine(a, b), from(btQuaternion::getIdentity(), a), to(btQuaternion::getIdentity(), b), result(r) {}
    bool process(const btBroadphaseProxy* proxy) override {
        if (result.m_closestHitFraction == btScalar(0.0)) return false;
        auto* object = static_cast<btCollisionObject*>(proxy->m_clientObject);
        if (result.needsCollision(object->getBroadphaseHandle()))
            btCollisionWorld::rayTestSingle(from, to, object, object->getCollisionShape(), object->getWorldTransform(), result);
        return true;
    }
};

struct SweepMet : AlongLine {
    const btConvexShape&                    shape;
    const btTransform &                     from, &to;
    btCollisionWorld::ConvexResultCallback& result;

    SweepMet(const btConvexShape& s, const btTransform& a, const btTransform& b, btCollisionWorld::ConvexResultCallback& r)
        : AlongLine(a.getOrigin(), b.getOrigin()), shape(s), from(a), to(b), result(r) {}
    bool process(const btBroadphaseProxy* proxy) override {
        if (result.m_closestHitFraction == btScalar(0.0)) return false;
        auto* object = static_cast<btCollisionObject*>(proxy->m_clientObject);
        if (result.needsCollision(object->getBroadphaseHandle()))
            btCollisionWorld::objectQuerySingle(&shape, from, to, object, object->getCollisionShape(), object->getWorldTransform(), result, 0.0f);
        return true;
    }
};

}  // namespace

bool MovedPairs::needBroadphaseCollision(btBroadphaseProxy* a, btBroadphaseProxy* b) const {
    if ((a->m_collisionFilterGroup & b->m_collisionFilterMask) == 0 || (b->m_collisionFilterGroup & a->m_collisionFilterMask) == 0) return false;
    return !static_cast<const btCollisionObject*>(a->m_clientObject)->isStaticOrKinematicObject() ||
           !static_cast<const btCollisionObject*>(b->m_clientObject)->isStaticOrKinematicObject();
}

void BodyTree::rayTest(const btVector3& from, const btVector3& to, btBroadphaseRayCallback& met, const btVector3& boxMin, const btVector3& boxMax) {
    Walk({.from = from, .to = to, .boxMin = boxMin, .boxMax = boxMax}, met);
}

// Cut short at the nearest hit only among what lies still (the second tree): the bounds of what moves are those of the
// substep's start, and it may be a little nearer than they say.
void BodyTree::Walk(const Search& search, btBroadphaseRayCallback& met) const {
    const Line line(search, met);
    WalkTree(m_sets[0].m_root, line, nullptr, met);
    WalkTree(m_sets[1].m_root, line, late_ ? nullptr : search.closest, met);
}

void BodyTree::BoundsLate(const btCollisionObject& body) {
    const auto* proxy = static_cast<const btDbvtProxy*>(body.getBroadphaseHandle());
    if (proxy && proxy->stage == STAGECOUNT) late_ = true;  // (in the second tree)
}

LargeWorld::LargeWorld(btDispatcher* dispatcher, BodyTree* tree, btConstraintSolver* solver, btCollisionConfiguration* config)
    : btDiscreteDynamicsWorld(dispatcher, tree, solver, config), tree_(tree) {}

void LargeWorld::Wake(btRigidBody& body) {
    body.activate(true);
    Stirs(body);
}

void LargeWorld::KeepAwake(btRigidBody& body, bool awake) {
    body.setActivationState(awake ? DISABLE_DEACTIVATION : ACTIVE_TAG);
    Stirs(body);
}

void LargeWorld::rayTest(const btVector3& from, const btVector3& to, RayResultCallback& met) const {
    if ((to - from).length2() == btScalar(0.0)) return;  // (no way to look along)
    RayMet asked(from, to, met);
    tree_->Walk({.from = from, .to = to, .closest = &met.m_closestHitFraction}, asked);
}

void LargeWorld::Sweep(const btConvexShape& shape, const btTransform& from, const btTransform& to, ConvexResultCallback& met) const {
    btVector3 linear, angular;
    btTransformUtil::calculateVelocity(from, to, 1.0f, linear, angular);
    const btTransform turned(from.getRotation(), btVector3(0, 0, 0));
    BodyTree::Search  search{.from = from.getOrigin(), .to = to.getOrigin(), .closest = &met.m_closestHitFraction};
    shape.calculateTemporalAabb(turned, btVector3(0, 0, 0), angular, 1.0f, search.boxMin, search.boxMax);
    SweepMet asked(shape, from, to, met);
    tree_->Walk(search, asked);
}

void LargeWorld::addCollisionObject(btCollisionObject* object, int group, int mask) {
    btDiscreteDynamicsWorld::addCollisionObject(object, group, mask);
    const bool stirs = !object->isStaticObject() || object->isActive();
    stirs_.push_back(stirs ? 1 : 0);
    if (stirs) listed_ = false;
    else object->setIslandTag(-1), object->setCompanionId(-2);  // (what the islands say of a fixed one)
}

void LargeWorld::removeRigidBody(btRigidBody* body) {
    const int place = body->getWorldArrayIndex();
    btDiscreteDynamicsWorld::removeRigidBody(body);
    Forget(place);
}

void LargeWorld::removeCollisionObject(btCollisionObject* object) {
    if (btRigidBody* body = btRigidBody::upcast(object)) return removeRigidBody(body);
    const int place = object->getWorldArrayIndex();
    btCollisionWorld::removeCollisionObject(object);
    Forget(place);
}

// Bullet puts the last body in the place of the one taken out.
void LargeWorld::Forget(int place) {
    if (place < 0 || place >= static_cast<int>(stirs_.size())) return;
    stirs_[static_cast<size_t>(place)] = stirs_.back();
    stirs_.pop_back();
    listed_ = false;
}

void LargeWorld::Stirs(const btCollisionObject& object) {
    const int place = object.getWorldArrayIndex();
    if (place < 0 || stirs_[static_cast<size_t>(place)]) return;
    stirs_[static_cast<size_t>(place)] = 1;
    listed_                            = false;
}

const std::vector<int>& LargeWorld::Stirring() {
    if (listed_) return stirring_;
    stirring_.clear();
    for (size_t i = 0; i < stirs_.size(); ++i)
        if (stirs_[i]) stirring_.push_back(static_cast<int>(i));
    listed_ = true;
    return stirring_;
}

void LargeWorld::updateAabbs() {
    if (getForceUpdateAllAabbs()) return btDiscreteDynamicsWorld::updateAabbs();
    for (const int i : Stirring())
        if (m_collisionObjects[i]->isActive()) updateSingleAabb(m_collisionObjects[i]);
    tree_->BoundsRight();
}

void LargeWorld::saveKinematicState(btScalar timeStep) {
    for (const int i : Stirring()) {
        btRigidBody* body = btRigidBody::upcast(m_collisionObjects[i]);
        if (body && body->getActivationState() != ISLAND_SLEEPING && body->isKinematicObject()) body->saveKinematicState(timeStep);
    }
}

void LargeWorld::UniteAcross(const btCollisionObject* a, const btCollisionObject* b) {
    if (a && b && !a->isStaticOrKinematicObject() && !b->isStaticOrKinematicObject()) getSimulationIslandManager()->getUnionFind().unite(a->getIslandTag(), b->getIslandTag());
}

// btDiscreteDynamicsWorld's, and the two loops of btSimulationIslandManager it calls, over the bodies that stir.
void LargeWorld::calculateSimulationIslands() {
    btSimulationIslandManager* islands = getSimulationIslandManager();
    const std::vector<int>&    all     = Stirring();
    int                        count   = 0;
    for (const int i : all) {
        btCollisionObject* object = m_collisionObjects[i];
        if (!object->isStaticOrKinematicObject()) object->setIslandTag(count++);
        object->setCompanionId(-1);
        object->setHitFraction(btScalar(1.0));
    }
    islands->initUnionFind(count);
    islands->findUnions(getDispatcher(), this);
    for (int i = 0; i < m_predictiveManifolds.size(); ++i) UniteAcross(m_predictiveManifolds[i]->getBody0(), m_predictiveManifolds[i]->getBody1());
    for (int i = 0; i < m_constraints.size(); ++i)
        if (m_constraints[i]->isEnabled()) UniteAcross(&m_constraints[i]->getRigidBodyA(), &m_constraints[i]->getRigidBodyB());
    count = 0;
    for (const int i : all) {
        btCollisionObject* object = m_collisionObjects[i];
        const bool         fixed  = object->isStaticOrKinematicObject();
        object->setIslandTag(fixed ? -1 : islands->getUnionFind().find(count));
        object->setCompanionId(fixed ? -2 : -1);
        if (!fixed) islands->getUnionFind().getElement(count++).m_sz = i;
    }
}

}  // namespace se
