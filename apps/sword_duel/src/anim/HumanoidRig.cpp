#include "HumanoidRig.h"

#include <cctype>
#include <deque>
#include <limits>

#include <gtx/matrix_decompose.hpp>

#include "engine/Log.h"
#include "engine/animation/Animator.h"
#include "engine/animation/advanced/Pose.h"
#include "engine/resources/ModelData.h"

namespace SwordDuel {

namespace {

std::string NormalizeBoneName(const std::string& raw) {
    std::string name = raw;
    auto        colon = name.find_last_of(':');
    if (colon != std::string::npos) name = name.substr(colon + 1);
    std::string out;
    out.reserve(name.size());
    for (char c : name) {
        if (std::isalnum(static_cast<unsigned char>(c))) out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

// Splits a similarity transform (rotation + uniform scale + translation).
void DecomposeSimilarity(const glm::mat4& m, glm::vec3& pos, glm::quat& rot, float& scale) {
    pos          = glm::vec3(m[3]);
    glm::vec3 c0 = glm::vec3(m[0]), c1 = glm::vec3(m[1]), c2 = glm::vec3(m[2]);
    float     sx = glm::length(c0), sy = glm::length(c1), sz = glm::length(c2);
    scale        = (sx + sy + sz) / 3.0f;
    glm::mat3 r(c0 / sx, c1 / sy, c2 / sz);
    if (glm::determinant(r) < 0.0f) r[2] = -r[2];
    rot = glm::normalize(glm::quat_cast(r));
}

glm::mat4 ComposeSimilarity(const glm::vec3& pos, const glm::quat& rot, float scale) {
    glm::mat4 m = glm::toMat4(rot);
    m[0] *= scale;
    m[1] *= scale;
    m[2] *= scale;
    m[3] = glm::vec4(pos, 1.0f);
    return m;
}

}  // namespace

int HumanoidRig::FindBone(std::initializer_list<const char*> names) const {
    for (const char* candidate : names) {
        std::string wanted = NormalizeBoneName(candidate);
        for (size_t i = 0; i < bones_.size(); ++i) {
            if (NormalizeBoneName(bones_[i].name) == wanted) return static_cast<int>(i);
        }
    }
    return -1;
}

bool HumanoidRig::Build(const se::SkinnedModelData& data, float targetHeight) {
    valid_       = false;
    const size_t n = data.Bones.size();
    if (n == 0) {
        SE_LOG_ERROR("[HumanoidRig] '{}' has no skeleton", data.Name);
        return false;
    }

    bones_.assign(n, Bone{});
    std::vector<glm::mat4> meshBind(n);
    for (size_t i = 0; i < n; ++i) {
        bones_[i].name   = data.Bones[i].Name;
        bones_[i].parent = data.Bones[i].ParentIndex;
        meshBind[i]      = glm::inverse(data.Bones[i].OffsetMatrix);
    }
    invGlobalInverse_ = glm::inverse(data.GlobalInverseTransform);

    // --- Semantic joints ------------------------------------------------------
    j_.pelvis = FindBone({"pelvis", "hips"});
    j_.head   = FindBone({"head"});
    const char* sideWord[2]   = {"left", "right"};
    const char* sideSuffix[2] = {"l", "r"};
    for (int s = 0; s < 2; ++s) {
        auto find2 = [&](const std::string& ue, const std::string& mixamo) {
            std::string a = ue + sideSuffix[s];
            std::string b = std::string(sideWord[s]) + mixamo;
            return FindBone({a.c_str(), b.c_str()});
        };
        j_.clavicle[s] = find2("clavicle", "shoulder");
        j_.upperArm[s] = find2("upperarm", "arm");
        j_.lowerArm[s] = find2("lowerarm", "forearm");
        j_.hand[s]     = find2("hand", "hand");
        j_.thigh[s]    = find2("thigh", "upleg");
        j_.calf[s]     = find2("calf", "leg");
        j_.foot[s]     = find2("foot", "foot");
        j_.ball[s]     = find2("ball", "toebase");
    }

    for (int s = 0; s < 2; ++s) {
        if (j_.upperArm[s] < 0 || j_.lowerArm[s] < 0 || j_.hand[s] < 0 || j_.thigh[s] < 0 || j_.calf[s] < 0 ||
            j_.foot[s] < 0) {
            SE_LOG_ERROR("[HumanoidRig] '{}' is missing limb bones", data.Name);
            return false;
        }
        if (j_.clavicle[s] < 0) j_.clavicle[s] = bones_[j_.upperArm[s]].parent;
    }
    if (j_.pelvis < 0 || j_.head < 0 || j_.clavicle[kRightSide] < 0) {
        SE_LOG_ERROR("[HumanoidRig] '{}' is missing pelvis/head/shoulder bones", data.Name);
        return false;
    }
    j_.chest = bones_[j_.clavicle[kRightSide]].parent;
    if (j_.chest < 0) j_.chest = j_.clavicle[kRightSide];

    // --- Mesh space -> character space -------------------------------------------
    auto meshPos = [&](int b) { return glm::vec3(meshBind[b][3]); };
    glm::vec3 feet  = (meshPos(j_.foot[kLeftSide]) + meshPos(j_.foot[kRightSide])) * 0.5f;
    glm::vec3 up    = glm::normalize(meshPos(j_.head) - feet);
    glm::vec3 right = (meshPos(j_.upperArm[kRightSide]) - meshPos(j_.upperArm[kLeftSide])) +
                      (meshPos(j_.thigh[kRightSide]) - meshPos(j_.thigh[kLeftSide]));
    right           = glm::normalize(right - up * glm::dot(right, up));
    glm::vec3 fwd   = glm::cross(up, right);

    float minUp = std::numeric_limits<float>::max(), maxUp = std::numeric_limits<float>::lowest();
    for (const auto& sub : data.SubMeshes) {
        for (const auto& v : sub.Vertices) {
            float h = glm::dot(v.Position - feet, up);
            minUp   = std::min(minUp, h);
            maxUp   = std::max(maxUp, h);
        }
    }
    if (maxUp <= minUp) {
        minUp = glm::dot(meshPos(j_.foot[kLeftSide]) - feet, up) - 0.08f;
        maxUp = glm::dot(meshPos(j_.head) - feet, up) * 1.12f;
    }
    float     scale  = targetHeight / (maxUp - minUp);
    glm::vec3 origin = meshPos(j_.pelvis) - up * (glm::dot(meshPos(j_.pelvis) - feet, up) - minUp);

    glm::mat3 rot   = glm::mat3(kRight, kUp, kFwd) * glm::transpose(glm::mat3(right, up, fwd));
    glm::mat4 toChar = glm::scale(glm::mat4(1.0f), glm::vec3(scale)) * glm::mat4(rot) *
                       glm::translate(glm::mat4(1.0f), -origin);

    if (j_.ball[kLeftSide] >= 0 && glm::dot(meshPos(j_.ball[kLeftSide]) - meshPos(j_.foot[kLeftSide]), fwd) < 0.0f) {
        SE_LOG_WARN("[HumanoidRig] '{}': toes point backwards, check left/right bone names", data.Name);
    }

    for (size_t i = 0; i < n; ++i) {
        DecomposeSimilarity(toChar * meshBind[i], bones_[i].bindPos, bones_[i].bindRot, bones_[i].bindScale);
    }
    for (size_t i = 0; i < n; ++i) {
        Bone& b = bones_[i];
        if (b.parent < 0) continue;
        const Bone& p = bones_[b.parent];
        glm::quat   invP = glm::inverse(p.bindRot);
        b.localPos       = invP * (b.bindPos - p.bindPos) / p.bindScale;
        b.localRot       = glm::normalize(invP * b.bindRot);
        b.localScale     = b.bindScale / p.bindScale;
    }

    // Parent-first evaluation order.
    order_.clear();
    std::vector<std::vector<int>> children(n);
    std::deque<int>               queue;
    for (size_t i = 0; i < n; ++i) {
        if (bones_[i].parent >= 0) children[bones_[i].parent].push_back(static_cast<int>(i));
        else queue.push_back(static_cast<int>(i));
    }
    while (!queue.empty()) {
        int b = queue.front();
        queue.pop_front();
        order_.push_back(b);
        for (int c : children[b]) queue.push_back(c);
    }

    // Spine: chest up to (excluding) pelvis, stored bottom -> top.
    spineChain_.clear();
    for (int b = j_.chest; b >= 0 && b != j_.pelvis; b = bones_[b].parent) spineChain_.insert(spineChain_.begin(), b);
    neckChain_.clear();
    for (int b = bones_[j_.head].parent; b >= 0 && b != j_.chest; b = bones_[b].parent)
        neckChain_.insert(neckChain_.begin(), b);

    // --- Limbs -----------------------------------------------------------------------
    auto bindLimb = [&](int a, int b, int c, const glm::vec3& bendDir, LimbBind& out, float& l1, float& l2) {
        glm::vec3 pa = bones_[a].bindPos, pb = bones_[b].bindPos, pc = bones_[c].bindPos;
        out.upperDir     = glm::normalize(pb - pa);
        out.lowerDir     = glm::normalize(pc - pb);
        glm::vec3 expect = glm::normalize(glm::cross(out.upperDir, bendDir));
        glm::vec3 actual = glm::cross(out.upperDir, out.lowerDir);
        bool      bent   = glm::length(actual) > 0.08f && glm::dot(glm::normalize(actual), expect) > 0.0f;
        out.hinge        = bent ? glm::normalize(actual) : expect;
        out.lowerAxisLocal = glm::inverse(bones_[b].bindRot) * out.lowerDir;
        l1               = glm::length(pb - pa);
        l2               = glm::length(pc - pb);
    };
    for (int s = 0; s < 2; ++s) {
        bindLimb(j_.upperArm[s], j_.lowerArm[s], j_.hand[s], kFwd, arm_[s], armUpperLen_[s], armLowerLen_[s]);
        bindLimb(j_.thigh[s], j_.calf[s], j_.foot[s], -kFwd, leg_[s], legUpperLen_[s], legLowerLen_[s]);
        ragdollHinge_[s]     = arm_[s].hinge;
        ragdollHinge_[2 + s] = leg_[s].hinge;
    }

    // --- Feet ------------------------------------------------------------------------
    for (int s = 0; s < 2; ++s) {
        glm::vec3 ankle = bones_[j_.foot[s]].bindPos;
        glm::vec3 ball  = j_.ball[s] >= 0 ? bones_[j_.ball[s]].bindPos : ankle + kFwd * 0.14f;
        footToe_[s]     = SafeNormalize(Flatten(ball - ankle), kFwd);
        footUp_[s]      = kUp;
        ankleHeight_[s] = ankle.y;
        ballForward_[s] = glm::length(Flatten(ball - ankle));
        if (j_.ball[s] >= 0) {
            toeBendAxisLocal_[s] =
                glm::inverse(bones_[j_.ball[s]].bindRot) * glm::normalize(glm::cross(footToe_[s], kUp));
        }
    }

    // --- Hands -------------------------------------------------------------------------
    const char* fingerNames[4] = {"index", "middle", "ring", "pinky"};
    const float fingerAngles[4][3] = {{58, 82, 48}, {68, 90, 52}, {74, 92, 52}, {80, 95, 55}};
    for (int s = 0; s < 2; ++s) {
        HandBind& hb    = handBind_[s];
        int       hand  = j_.hand[s];
        auto      finger = [&](const char* f, int k) {
            std::string ue = std::string(f) + "0" + std::to_string(k) + sideSuffix[s];
            std::string mx = std::string(sideWord[s]) + "hand" + f + std::to_string(k);
            return FindBone({ue.c_str(), mx.c_str()});
        };
        int index1 = finger("index", 1), middle1 = finger("middle", 1), ring1 = finger("ring", 1),
            pinky1 = finger("pinky", 1), thumb1 = finger("thumb", 1), thumb2 = finger("thumb", 2);

        glm::vec3 handPos = bones_[hand].bindPos;
        glm::vec3 lowerDir = arm_[s].lowerDir;
        int       knuckle  = middle1 >= 0 ? middle1 : index1;
        glm::vec3 knucklePos = knuckle >= 0 ? bones_[knuckle].bindPos : handPos + lowerDir * 0.09f;
        hb.fingers           = SafeNormalize(knucklePos - handPos, lowerDir);

        int       outer = pinky1 >= 0 ? pinky1 : (ring1 >= 0 ? ring1 : -1);
        glm::vec3 across;
        if (index1 >= 0 && outer >= 0) across = bones_[index1].bindPos - bones_[outer].bindPos;
        else across = s == kLeftSide ? -arm_[s].hinge : arm_[s].hinge;
        across    = across - hb.fingers * glm::dot(across, hb.fingers);
        hb.across = SafeNormalize(across, kFwd);
        hb.palm   = s == kLeftSide ? glm::normalize(glm::cross(hb.fingers, hb.across))
                               : glm::normalize(glm::cross(hb.across, hb.fingers));

        float     handLen = glm::length(knucklePos - handPos);
        glm::vec3 grip    = handPos + hb.fingers * (0.62f * handLen) + hb.palm * 0.032f;
        hb.gripLocal      = glm::inverse(bones_[hand].bindRot) * (grip - handPos) / bones_[hand].bindScale;

        hb.curlAxis = hb.across;
        glm::vec3 probe = glm::angleAxis(0.3f, hb.curlAxis) * hb.fingers;
        if (glm::dot(probe - hb.fingers, hb.palm) < 0.0f) hb.curlAxis = -hb.curlAxis;

        hb.fingerBones.clear();
        hb.fingerAngle.clear();
        hb.fingerAxisLocal.clear();
        for (int f = 0; f < 4; ++f) {
            for (int k = 1; k <= 3; ++k) {
                int b = finger(fingerNames[f], k);
                if (b < 0) continue;
                hb.fingerBones.push_back(b);
                hb.fingerAngle.push_back(Radians(fingerAngles[f][k - 1]));
                hb.fingerAxisLocal.push_back(glm::inverse(bones_[b].bindRot) * hb.curlAxis);
            }
        }

        hb.thumbBones.clear();
        hb.thumbAxisLocal.clear();
        if (thumb1 >= 0 && thumb2 >= 0) {
            glm::vec3 thumbDir = glm::normalize(bones_[thumb2].bindPos - bones_[thumb1].bindPos);
            hb.thumbAxis       = SafeNormalize(glm::cross(thumbDir, hb.palm), hb.curlAxis);
            for (int k = 1; k <= 3; ++k) {
                int b = finger("thumb", k);
                if (b < 0) continue;
                hb.thumbBones.push_back(b);
                hb.thumbAxisLocal.push_back(glm::inverse(bones_[b].bindRot) * hb.thumbAxis);
            }
        }
    }

    // Working buffers.
    pos_.assign(n, glm::vec3(0.0f));
    rot_.assign(n, glm::quat(1, 0, 0, 0));
    scl_.assign(n, 1.0f);
    hasRot_.assign(n, 0);
    hasPos_.assign(n, 0);
    rotOverride_.assign(n, glm::quat(1, 0, 0, 0));
    posOverride_.assign(n, glm::vec3(0.0f));
    localMul_.assign(n, glm::quat(1, 0, 0, 0));
    ResetOverrides();
    ForwardKinematics();

    SE_LOG_INFO("[HumanoidRig] '{}': {} bones, spine {}, neck {}, scale {:.4f}, pelvis {:.2f}m, arm {:.2f}m, leg {:.2f}m",
                data.Name, n, spineChain_.size(), neckChain_.size(), scale, PelvisHeight(), ArmLength(kRightSide),
                LegLength(kRightSide));
    valid_ = true;
    return true;
}

void HumanoidRig::ResetOverrides() {
    std::fill(hasRot_.begin(), hasRot_.end(), 0);
    std::fill(hasPos_.begin(), hasPos_.end(), 0);
    std::fill(localMul_.begin(), localMul_.end(), glm::quat(1, 0, 0, 0));
}

void HumanoidRig::ForwardKinematics() {
    for (int i : order_) {
        const Bone& b = bones_[i];
        if (b.parent < 0) {
            pos_[i] = b.bindPos;
            rot_[i] = b.bindRot * localMul_[i];
            scl_[i] = b.bindScale;
        } else {
            const glm::quat& pr = rot_[b.parent];
            pos_[i]             = pos_[b.parent] + pr * (b.localPos * scl_[b.parent]);
            rot_[i]             = pr * b.localRot * localMul_[i];
            scl_[i]             = scl_[b.parent] * b.localScale;
        }
        if (hasPos_[i]) pos_[i] = posOverride_[i];
        if (hasRot_[i]) rot_[i] = rotOverride_[i];
    }
}

void HumanoidRig::SetSpineChain(const glm::quat& pelvisDelta, const glm::quat& chestDelta) {
    const size_t count = spineChain_.size();
    for (size_t k = 0; k < count; ++k) {
        int   b        = spineChain_[k];
        float frac     = float(k + 1) / float(count);
        hasRot_[b]     = 1;
        rotOverride_[b] = glm::normalize(glm::slerp(pelvisDelta, chestDelta, frac) * bones_[b].bindRot);
    }
}

void HumanoidRig::SetLimbFromPoints(int upper, int lower, const LimbBind& bind, const glm::vec3& a,
                                    const glm::vec3& b, const glm::vec3& c, glm::vec3& lastHinge) {
    glm::vec3 du    = SafeNormalize(b - a, bind.upperDir);
    glm::vec3 dl    = SafeNormalize(c - b, bind.lowerDir);
    glm::vec3 hinge = glm::cross(du, dl);
    if (glm::length2(hinge) < 1e-6f) hinge = lastHinge;
    hinge     = glm::normalize(hinge);
    lastHinge = hinge;

    hasRot_[upper]      = 1;
    rotOverride_[upper] = FrameDelta(bind.upperDir, bind.hinge, du, hinge) * bones_[upper].bindRot;
    hasRot_[lower]      = 1;
    rotOverride_[lower] = FrameDelta(bind.lowerDir, bind.hinge, dl, hinge) * bones_[lower].bindRot;
}

void HumanoidRig::SolveLimb(int upper, int lower, int end, const LimbBind& bind, const glm::vec3& targetEnd,
                            const glm::vec3& pole, float l1, float l2) {
    (void)end;
    glm::vec3 a   = pos_[upper];
    glm::vec3 toT = targetEnd - a;
    float     d   = glm::length(toT);
    glm::vec3 dir = d > 1e-5f ? toT / d : bind.upperDir;
    d             = std::clamp(d, std::abs(l1 - l2) * 1.02f + 1e-3f, (l1 + l2) * 0.9995f);

    float cosA = std::clamp((l1 * l1 + d * d - l2 * l2) / (2.0f * l1 * d), -1.0f, 1.0f);
    float sinA = std::sqrt(std::max(0.0f, 1.0f - cosA * cosA));

    glm::vec3 perp = pole - dir * glm::dot(pole, dir);
    if (glm::length2(perp) < 1e-6f) perp = glm::cross(bind.hinge, dir);
    perp = glm::normalize(perp);

    glm::vec3 elbow = a + dir * (l1 * cosA) + perp * (l1 * sinA);
    glm::vec3 wrist = a + dir * d;
    glm::vec3 hinge = glm::normalize(glm::cross(perp, dir));
    SetLimbFromPoints(upper, lower, bind, a, elbow, wrist, hinge);
}

void HumanoidRig::ApplyFingerCurl(Side side, float curl) {
    const HandBind& hb = handBind_[side];
    for (size_t i = 0; i < hb.fingerBones.size(); ++i) {
        localMul_[hb.fingerBones[i]] = glm::angleAxis(hb.fingerAngle[i] * curl, hb.fingerAxisLocal[i]);
    }
    const float thumbAngles[3] = {Radians(18.0f), Radians(28.0f), Radians(32.0f)};
    for (size_t i = 0; i < hb.thumbBones.size() && i < 3; ++i) {
        localMul_[hb.thumbBones[i]] = glm::angleAxis(thumbAngles[i] * curl, hb.thumbAxisLocal[i]);
    }
}

void HumanoidRig::Solve(const RigPose& pose) {
    if (!valid_) return;
    ResetOverrides();

    const int pelvis     = j_.pelvis;
    hasPos_[pelvis]      = 1;
    posOverride_[pelvis] = bones_[pelvis].bindPos + pose.pelvisOffset;
    hasRot_[pelvis]      = 1;
    rotOverride_[pelvis] = glm::normalize(pose.pelvisRot * bones_[pelvis].bindRot);

    glm::quat chestDelta = glm::normalize(pose.pelvisRot * pose.spineRot);
    SetSpineChain(pose.pelvisRot, chestDelta);

    const size_t neckCount = neckChain_.size();
    for (size_t k = 0; k < neckCount; ++k) {
        int   b          = neckChain_[k];
        float frac       = float(k + 1) / float(neckCount + 1);
        hasRot_[b]       = 1;
        rotOverride_[b]  = glm::normalize(chestDelta * glm::slerp(glm::quat(1, 0, 0, 0), pose.neckRot, frac) *
                                         bones_[b].bindRot);
    }
    hasRot_[j_.head]      = 1;
    rotOverride_[j_.head] = glm::normalize(chestDelta * pose.neckRot * bones_[j_.head].bindRot);

    for (int s = 0; s < 2; ++s) {
        int c = j_.clavicle[s];
        if (c == j_.chest) continue;
        hasRot_[c]      = 1;
        rotOverride_[c] = glm::normalize(chestDelta * pose.clavicleRot[s] * bones_[c].bindRot);
    }

    ForwardKinematics();

    for (int s = 0; s < 2; ++s) {
        const HandTarget& ht   = pose.hands[s];
        const HandBind&   hb   = handBind_[s];
        int               hand = j_.hand[s];
        glm::quat handRot = FrameDelta(hb.across, hb.fingers, ht.across, ht.knuckles) * bones_[hand].bindRot;
        glm::vec3 wrist   = ht.grip - handRot * (hb.gripLocal * bones_[hand].bindScale);

        SolveLimb(j_.upperArm[s], j_.lowerArm[s], hand, arm_[s], wrist, ht.pole, armUpperLen_[s], armLowerLen_[s]);

        // Spread half of the hand roll into the forearm so the wrist does not candy-wrap.
        int       lower  = j_.lowerArm[s];
        glm::quat relNow = glm::inverse(rotOverride_[lower]) * handRot;
        glm::quat relBind = glm::inverse(bones_[lower].bindRot) * bones_[hand].bindRot;
        float     twist   = TwistAngle(glm::normalize(relNow * glm::inverse(relBind)), arm_[s].lowerAxisLocal);
        rotOverride_[lower] = glm::normalize(rotOverride_[lower] * glm::angleAxis(twist * 0.5f, arm_[s].lowerAxisLocal));

        hasRot_[hand]      = 1;
        rotOverride_[hand] = glm::normalize(handRot);
        ApplyFingerCurl(static_cast<Side>(s), ht.curl);
    }

    for (int s = 0; s < 2; ++s) {
        const FootTarget& ft   = pose.feet[s];
        int               foot = j_.foot[s];
        glm::quat footRot = FrameDelta(footToe_[s], footUp_[s], ft.toeDir, ft.up) * bones_[foot].bindRot;
        SolveLimb(j_.thigh[s], j_.calf[s], foot, leg_[s], ft.ankle, ft.pole, legUpperLen_[s], legLowerLen_[s]);
        hasRot_[foot]      = 1;
        rotOverride_[foot] = glm::normalize(footRot);
        if (j_.ball[s] >= 0) localMul_[j_.ball[s]] = glm::angleAxis(Radians(ft.toeBend), toeBendAxisLocal_[s]);
    }

    ForwardKinematics();
}

void HumanoidRig::SolveFromRagdoll(const RagdollPoints& p, float handCurl) {
    if (!valid_) return;
    ResetOverrides();
    RagdollPoints b = BindRagdollPoints();

    glm::vec3 up0 = b[kRjChest] - b[kRjPelvis], up1 = p[kRjChest] - p[kRjPelvis];
    glm::quat pelvisDelta =
        FrameDelta(up0, b[kRjHipR] - b[kRjHipL], up1, p[kRjHipR] - p[kRjHipL]);
    glm::quat chestDelta =
        FrameDelta(up0, b[kRjShoulderR] - b[kRjShoulderL], up1, p[kRjShoulderR] - p[kRjShoulderL]);
    glm::quat headDelta = FrameDelta(b[kRjHead] - b[kRjChest], b[kRjShoulderR] - b[kRjShoulderL],
                                     p[kRjHead] - p[kRjChest], p[kRjShoulderR] - p[kRjShoulderL]);

    const int pelvis     = j_.pelvis;
    hasPos_[pelvis]      = 1;
    posOverride_[pelvis] = p[kRjPelvis];
    hasRot_[pelvis]      = 1;
    rotOverride_[pelvis] = glm::normalize(pelvisDelta * bones_[pelvis].bindRot);
    SetSpineChain(pelvisDelta, chestDelta);

    const size_t neckCount = neckChain_.size();
    for (size_t k = 0; k < neckCount; ++k) {
        int   bone      = neckChain_[k];
        float frac      = float(k + 1) / float(neckCount + 1);
        hasRot_[bone]   = 1;
        rotOverride_[bone] = glm::normalize(glm::slerp(chestDelta, headDelta, frac) * bones_[bone].bindRot);
    }
    hasRot_[j_.head]      = 1;
    rotOverride_[j_.head] = glm::normalize(headDelta * bones_[j_.head].bindRot);
    for (int s = 0; s < 2; ++s) {
        int c = j_.clavicle[s];
        if (c == j_.chest) continue;
        hasRot_[c]      = 1;
        rotOverride_[c] = glm::normalize(chestDelta * bones_[c].bindRot);
    }
    ForwardKinematics();

    const int elbow[2] = {kRjElbowL, kRjElbowR}, wrist[2] = {kRjWristL, kRjWristR};
    const int knee[2] = {kRjKneeL, kRjKneeR}, ankle[2] = {kRjAnkleL, kRjAnkleR}, toe[2] = {kRjToeL, kRjToeR};
    for (int s = 0; s < 2; ++s) {
        SetLimbFromPoints(j_.upperArm[s], j_.lowerArm[s], arm_[s], pos_[j_.upperArm[s]], p[elbow[s]], p[wrist[s]],
                          ragdollHinge_[s]);
        SetLimbFromPoints(j_.thigh[s], j_.calf[s], leg_[s], pos_[j_.thigh[s]], p[knee[s]], p[ankle[s]],
                          ragdollHinge_[2 + s]);
        int foot      = j_.foot[s];
        hasRot_[foot] = 1;
        rotOverride_[foot] = FrameDelta(b[toe[s]] - b[ankle[s]], leg_[s].hinge, p[toe[s]] - p[ankle[s]],
                                        ragdollHinge_[2 + s]) *
                             bones_[foot].bindRot;
        ApplyFingerCurl(static_cast<Side>(s), handCurl);
    }
    ForwardKinematics();
}

RagdollPoints HumanoidRig::CurrentRagdollPoints() const {
    RagdollPoints p;
    p[kRjPelvis] = pos_[j_.pelvis];
    p[kRjChest]  = pos_[j_.chest];
    p[kRjHead]   = pos_[j_.head];
    for (int s = 0; s < 2; ++s) {
        p[kRjShoulderL + s] = pos_[j_.upperArm[s]];
        p[kRjElbowL + s]    = pos_[j_.lowerArm[s]];
        p[kRjWristL + s]    = pos_[j_.hand[s]];
        p[kRjHipL + s]      = pos_[j_.thigh[s]];
        p[kRjKneeL + s]     = pos_[j_.calf[s]];
        p[kRjAnkleL + s]    = pos_[j_.foot[s]];
        p[kRjToeL + s] = j_.ball[s] >= 0 ? pos_[j_.ball[s]] : pos_[j_.foot[s]] + rot_[j_.foot[s]] * footToe_[s] * 0.14f;
    }
    return p;
}

RagdollPoints HumanoidRig::BindRagdollPoints() const {
    RagdollPoints p;
    p[kRjPelvis] = bones_[j_.pelvis].bindPos;
    p[kRjChest]  = bones_[j_.chest].bindPos;
    p[kRjHead]   = bones_[j_.head].bindPos;
    for (int s = 0; s < 2; ++s) {
        p[kRjShoulderL + s] = bones_[j_.upperArm[s]].bindPos;
        p[kRjElbowL + s]    = bones_[j_.lowerArm[s]].bindPos;
        p[kRjWristL + s]    = bones_[j_.hand[s]].bindPos;
        p[kRjHipL + s]      = bones_[j_.thigh[s]].bindPos;
        p[kRjKneeL + s]     = bones_[j_.calf[s]].bindPos;
        p[kRjAnkleL + s]    = bones_[j_.foot[s]].bindPos;
        p[kRjToeL + s] = j_.ball[s] >= 0 ? bones_[j_.ball[s]].bindPos : bones_[j_.foot[s]].bindPos + footToe_[s] * 0.14f;
    }
    return p;
}

glm::vec3 HumanoidRig::GripPoint(Side side) const {
    int hand = j_.hand[side];
    return pos_[hand] + rot_[hand] * (handBind_[side].gripLocal * scl_[hand]);
}

glm::mat4 HumanoidRig::SwordMatrix(Side side) const {
    int       hand  = j_.hand[side];
    glm::quat delta = rot_[hand] * glm::inverse(bones_[hand].bindRot);
    glm::vec3 y     = glm::normalize(delta * handBind_[side].across);
    glm::vec3 z     = delta * handBind_[side].fingers;
    z               = glm::normalize(z - y * glm::dot(z, y));
    glm::vec3 x     = glm::cross(y, z);
    glm::mat4 m(1.0f);
    m[0] = glm::vec4(x, 0.0f);
    m[1] = glm::vec4(y, 0.0f);
    m[2] = glm::vec4(z, 0.0f);
    m[3] = glm::vec4(GripPoint(side), 1.0f);
    return m;
}

void HumanoidRig::WriteTo(se::Animator& animator) const {
    if (!valid_) return;
    se::anim::Pose pose(bones_.size());
    for (size_t i = 0; i < bones_.size(); ++i) {
        const Bone&             b = bones_[i];
        se::anim::BoneTransform t;
        if (b.parent < 0) {
            glm::mat4 local = invGlobalInverse_ * ComposeSimilarity(pos_[i], rot_[i], scl_[i]);
            glm::vec3 skew;
            glm::vec4 persp;
            glm::decompose(local, t.scale, t.rotation, t.position, skew, persp);
        } else {
            glm::quat invP = glm::inverse(rot_[b.parent]);
            t.position     = invP * (pos_[i] - pos_[b.parent]) / scl_[b.parent];
            t.rotation     = glm::normalize(invP * rot_[i]);
            t.scale        = glm::vec3(scl_[i] / scl_[b.parent]);
        }
        pose[i] = t;
    }
    animator.ApplyPose(pose);
}

}  // namespace SwordDuel
