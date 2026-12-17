#include "ppa/LimbArbitrator.h"

#include <algorithm>
#include <array>

namespace ppa
{

void LimbArbitrator::BeginTick()
{
    requestCount_ = 0;
    limbOwnerBehavior_.fill(-1);
    jointOwnerBehavior_.fill(-1);
}

bool LimbArbitrator::Submit(const LimbRequest& request)
{
    if (requestCount_ >= kMaxRequestsPerTick || request.mask == 0)
        return false;
    requests_[requestCount_++] = request;
    return true;
}

void LimbArbitrator::Resolve(const RigDefinition& rig, EffectorController& effectors)
{
    // Sort submitted indices by ascending priority (stable order preserves submission sequence)
    std::array<int, kMaxRequestsPerTick> order{};
    for (int i = 0; i < requestCount_; ++i)
        order[i] = i;

    auto effectivePriority = [&](int idx) -> int {
        return static_cast<int>(requests_[idx].priority) * 16 + requests_[idx].subPriority;
    };

    std::stable_sort(order.begin(), order.begin() + requestCount_, [&](int a, int b) {
        return effectivePriority(a) < effectivePriority(b);
    });

    std::array<int, kLimbCount> limbTopPriority{};
    limbTopPriority.fill(-100000);

    for (int k = 0; k < requestCount_; ++k)
    {
        const LimbRequest& req = requests_[order[k]];
        const float w = Clamp(req.blendWeight, 0.0f, 1.0f);
        if (w <= kEpsilon)
            continue;

        for (int j = 0; j < kJointCount; ++j)
        {
            if ((req.mask & (1u << static_cast<uint32_t>(j))) == 0)
                continue;

            const JointGoal& g = req.goals[j];
            const JointSpec& spec = rig.joints[j];
            JointActuatorState& act = effectors.ActuatorByIndex(j);

            if (g.setActive)
            {
                act.active = g.active;
            }
            if (g.setAngles)
            {
                act.desiredLean1 = Lerp(act.desiredLean1, g.lean1, w);
                act.desiredLean2 = Lerp(act.desiredLean2, g.lean2, w);
                act.desiredTwist = Lerp(act.desiredTwist, g.twist, w);
            }
            else
            {
                if (g.setLean1)
                    act.desiredLean1 = Lerp(act.desiredLean1, g.lean1, w);
                if (g.setLean2)
                    act.desiredLean2 = Lerp(act.desiredLean2, g.lean2, w);
                if (g.setTwist)
                    act.desiredTwist = Lerp(act.desiredTwist, g.twist, w);
            }
            if (g.setVelocities)
            {
                act.desiredLean1Vel = Lerp(act.desiredLean1Vel, g.lean1Vel, w);
                act.desiredLean2Vel = Lerp(act.desiredLean2Vel, g.lean2Vel, w);
                act.desiredTwistVel = Lerp(act.desiredTwistVel, g.twistVel, w);
            }
            if (g.setMuscle)
            {
                act.muscleStrength = Lerp(act.muscleStrength, std::max(0.01f, g.muscleStrength), w);
                act.muscleDamping = Lerp(act.muscleDamping, std::max(spec.minMuscleDamping, g.muscleDamping), w);
                if (g.muscleStiffness > 0.0f)
                    act.muscleStiffness = Lerp(act.muscleStiffness, g.muscleStiffness, w);
            }
            else if (g.setStiffness)
            {
                const float omega = std::max(0.1f, g.naturalFreq);
                const float targetStrength = omega * omega;
                const float targetDamping = std::max(spec.minMuscleDamping, 2.0f * omega * std::max(0.05f, g.dampingRatio));
                act.muscleStrength = Lerp(act.muscleStrength, targetStrength, w);
                act.muscleDamping = Lerp(act.muscleDamping, targetDamping, w);
                if (g.muscleStiffness > 0.0f)
                    act.muscleStiffness = Lerp(act.muscleStiffness, g.muscleStiffness, w);
            }
            if (g.setMuscleStrengthOnly)
            {
                act.muscleStrength = Lerp(act.muscleStrength, std::max(0.01f, g.muscleStrength), w);
            }
            if (g.setMuscleDampingOnly)
            {
                act.muscleDamping = Lerp(act.muscleDamping, std::max(spec.minMuscleDamping, g.muscleDamping), w);
            }
            if (g.setMuscleStiffnessOnly && g.muscleStiffness > 0.0f)
            {
                act.muscleStiffness = Lerp(act.muscleStiffness, g.muscleStiffness, w);
            }
            if (g.setStiffnessScaling)
            {
                act.strengthScale = Lerp(act.strengthScale, g.strengthScale, w);
                act.dampingScale = Lerp(act.dampingScale, g.dampingScale, w);
                act.muscleStiffnessScale = Lerp(act.muscleStiffnessScale, g.muscleStiffnessScale, w);
            }
            if (g.setForceCaps)
            {
                act.leanForceCap = Lerp(act.leanForceCap, g.leanForceCap, w);
                act.twistForceCap = Lerp(act.twistForceCap, g.twistForceCap, w);
            }
            if (g.setOpposeGravity)
            {
                act.opposeGravity = Lerp(act.opposeGravity, g.opposeGravity, w);
            }

            jointOwnerBehavior_[j] = req.behaviorId;

            const int limbIdx = static_cast<int>(spec.limb);
            const int prio = effectivePriority(order[k]);
            if (prio >= limbTopPriority[limbIdx])
            {
                limbTopPriority[limbIdx] = prio;
                limbOwnerBehavior_[limbIdx] = req.behaviorId;
            }
        }
    }
}

} // namespace ppa
