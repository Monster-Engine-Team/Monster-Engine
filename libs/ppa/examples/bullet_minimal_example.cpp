// =============================================================================
// bullet_minimal_example.cpp
// =============================================================================
// Reference integration template showing how to connect Procedural Physics
// Animation (ppa) to a Bullet Physics 3 btMultiBodyDynamicsWorld and record
// frame-by-frame diagnostic telemetry for A/B benchmarking.
//
// Compile in your Bullet project with:
//   - Include paths: procedural_physics_lib/include, <bullet>/src
//   - Link libs:     procedural_physics_anim.lib, BulletDynamics, BulletCollision, LinearMath
// =============================================================================

#include <btBulletDynamicsCommon.h>
#include <BulletDynamics/Featherstone/btMultiBodyConstraintSolver.h>
#include <BulletDynamics/Featherstone/btMultiBodyDynamicsWorld.h>

#include "ppa/ProceduralPhysicsAnim.h"
#include "ppa/adapters/BulletMultiBodyAdapter.hpp"

#include <fstream>
#include <iostream>

struct SimulationContext
{
    ppa::BulletMultiBodyAdapter* adapter = nullptr;
    ppa::ProceduralCharacter* character = nullptr;
    std::ofstream* csvLog = nullptr;
    int substepCount = 0;
};

// Bullet internal pre-tick callback: guarantees motors, 3-stage balancer, ZMP
// gravity compensation, and 1-DOF soft limits run at the exact physics substep rate.
static void BulletPreTickCallback(btDynamicsWorld* world, btScalar timeStep)
{
    auto* ctx = static_cast<SimulationContext*>(world->getWorldUserInfo());
    if (!ctx || !ctx->adapter || !ctx->character)
        return;

    const float dt = static_cast<float>(timeStep);
    ctx->adapter->SyncFromWorld(dt);

    // Optional A/B test stimulus: 108 N*s forward chest push at substep 10
    if (ctx->substepCount == 10)
    {
        const ppa::Vec3 chestPos = ctx->character->GetPartState(ppa::BodyPartId::Spine2).worldTransform.pos;
        ctx->adapter->ApplyPartImpulse(static_cast<int>(ppa::BodyPartId::Spine2), {0.0f, 108.0f, 0.0f}, chestPos);
    }

    ctx->character->Step(*ctx->adapter, dt);

    if (ctx->csvLog && ctx->csvLog->is_open())
    {
        (*ctx->csvLog) << ctx->character->GetDiagnostics().ToCsvRow() << "\n";
    }
    ++ctx->substepCount;
}

int main()
{
    // 1. Standard Bullet Featherstone world setup (Y-up)
    auto* config = new btDefaultCollisionConfiguration();
    auto* dispatcher = new btCollisionDispatcher(config);
    auto* broadphase = new btDbvtBroadphase();
    auto* solver = new btMultiBodyConstraintSolver();
    auto* world = new btMultiBodyDynamicsWorld(dispatcher, broadphase, solver, config);
    world->setGravity(btVector3(0.0f, -9.81f, 0.0f));

    // 2. Ground plane with matching high friction
    auto* groundShape = new btStaticPlaneShape(btVector3(0.0f, 1.0f, 0.0f), 0.0f);
    auto* groundMotion = new btDefaultMotionState(btTransform::getIdentity());
    btRigidBody::btRigidBodyConstructionInfo groundInfo(0.0f, groundMotion, groundShape);
    auto* groundBody = new btRigidBody(groundInfo);
    groundBody->setFriction(1.15f);
    world->addRigidBody(groundBody);

    // 3. Build 21-part / 20-joint articulated humanoid via BulletMultiBodyAdapter
    const ppa::RigDefinition rig = ppa::HumanoidRigPreset::CreateStandardAdult();
    ppa::BulletAdapterConfig adapterCfg{};
    adapterCfg.worldUp = ppa::BulletWorldUpAxis::YUp;
    adapterCfg.footFriction = 1.15f;

    ppa::BulletMultiBodyAdapter adapter(world, rig, adapterCfg);
    adapter.BuildHumanoidMultiBody({0.0f, 0.0f, rig.standingPelvisHeight});

    // 4. Configure ProceduralCharacter with BodyBalance + DynamicBalancer
    ppa::ProceduralCharacter character(rig);
    character.SetEventCallback([](const ppa::BehaviorEvent& ev) {
        if (ev.type == ppa::BehaviorEventType::StepTaken)
            std::cout << "[Event] StepTaken #" << ev.intPayload << "\n";
        else if (ev.type == ppa::BehaviorEventType::BalanceFailed)
            std::cout << "[Event] BalanceFailed reason=" << ev.intPayload << "\n";
    });

    ppa::BodyBalanceParams balance{};
    balance.start = true;
    character.Configure(balance);

    // 5. Step 2.0 seconds at 60 Hz and export diagnostic CSV
    std::ofstream csv("bullet_balance_diagnostics.csv");
    csv << ppa::DiagnosticSnapshot::CsvHeader() << "\n";

    SimulationContext ctx{&adapter, &character, &csv, 0};
    world->setInternalTickCallback(BulletPreTickCallback, &ctx, /*isPreTick=*/true);

    constexpr float kFixedDt = 1.0f / 60.0f;
    for (int i = 0; i < 120; ++i)
    {
        world->stepSimulation(kFixedDt, 1, kFixedDt);
    }

    // Cleanup
    world->removeRigidBody(groundBody);
    delete groundBody;
    delete groundMotion;
    delete groundShape;
    delete world;
    delete solver;
    delete broadphase;
    delete dispatcher;
    delete config;
    return 0;
}
