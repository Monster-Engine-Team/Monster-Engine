#include "engine/animation/SkeletonRetarget.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <deque>
#include <gtx/matrix_decompose.hpp>
#include <limits>

#include "engine/animation/SkinFit.h"
#include "engine/animation/advanced/Pose.h"
#include "engine/resources/ModelData.h"

namespace se::anim {

namespace {

const glm::vec3 kUp{0.0f, 1.0f, 0.0f};
const glm::quat kNoTurn{1.0f, 0.0f, 0.0f, 0.0f};
constexpr float kSameWay   = 0.6f;   // rad: a goal this far off the source limb's own way starts to be let go
constexpr float kLetGo     = 0.15f;  // of the limb's length past its reach, over which a goal is let go
constexpr float kSoftReach = 0.06f;  // the last share of a limb's length, taken up slowly

// "mixamorig:LeftUpLeg" -> "leftupleg"
std::string Plain(const std::string& name) {
    const size_t colon = name.find_last_of(':');
    std::string  out   = colon == std::string::npos ? name : name.substr(colon + 1);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

glm::vec3 Unit(const glm::vec3& v, const glm::vec3& otherwise) {
    const float l = glm::length(v);
    return l > 1e-6f ? v / l : otherwise;
}

// The shortest turn from one direction to another.
glm::quat Swing(const glm::vec3& from, const glm::vec3& to) {
    const glm::vec3 a = Unit(from, kUp), b = Unit(to, kUp);
    const float     d = glm::dot(a, b);
    if (d < -0.999999f) {
        const glm::vec3 side = glm::cross(a, std::abs(a.x) < 0.9f ? glm::vec3(1.0f, 0.0f, 0.0f) : kUp);
        return glm::angleAxis(3.14159265f, glm::normalize(side));
    }
    const glm::vec3 c = glm::cross(a, b);
    return glm::normalize(glm::quat(1.0f + d, c.x, c.y, c.z));
}

// The turn from the frame (along, side) to another such frame.
glm::quat FrameTurn(const glm::vec3& along, const glm::vec3& side, const glm::vec3& toAlong, const glm::vec3& toSide) {
    const auto frame = [](const glm::vec3& a, const glm::vec3& s) {
        const glm::vec3 x = glm::normalize(a), z = glm::normalize(glm::cross(x, s));
        return glm::mat3(x, glm::cross(z, x), z);
    };
    return glm::normalize(glm::quat_cast(frame(toAlong, toSide) * glm::transpose(frame(along, side))));
}

float Ease(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

bool Within(const std::vector<int>& parents, int bone, int ancestor) {
    for (; bone >= 0; bone = parents[static_cast<size_t>(bone)])
        if (bone == ancestor) return true;
    return false;
}

// The palm's middle, from the wrist, in rest space.
glm::vec3 Palm(const RetargetBody& b, const std::vector<Joint>& at, int side) {
    const std::vector<int>& middle = b.map.finger[side][2];
    const glm::vec3         wrist  = at[static_cast<size_t>(b.map.hand[side])].pos;
    return middle.empty() ? glm::vec3(0.0f) : 0.5f * (at[static_cast<size_t>(middle[0])].pos - wrist);
}

// Along the sole and to its left.
void SoleFrame(const RetargetBody& b, int side, glm::vec3& along, glm::vec3& left) {
    const RetargetBody::Sole s = b.SoleOf(side);
    along                      = Unit(s.ball - s.heel, glm::vec3(0.0f, 0.0f, 1.0f));
    left                       = Unit(glm::cross(kUp, along), glm::vec3(1.0f, 0.0f, 0.0f));
}

}  // namespace

bool HumanoidJoints::Find(const std::vector<std::string>& names, const std::vector<int>& parents) {
    *this = HumanoidJoints{};
    std::vector<std::string> plain;
    for (const std::string& n : names) plain.push_back(Plain(n));
    const auto find = [&](std::initializer_list<std::string> any) {
        for (const std::string& n : any)
            for (size_t i = 0; i < plain.size(); ++i)
                if (plain[i] == n) return static_cast<int>(i);
        return -1;
    };
    hips = find({"hips", "pelvis"});
    head = find({"head"});
    if (hips < 0 || head < 0) return false;
    const char* fingers[5] = {"thumb", "index", "middle", "ring", "pinky"};
    for (int s = 0; s < 2; ++s) {
        const std::string word = s == 0 ? "left" : "right", tail = s == 0 ? "_l" : "_r";
        const auto        both = [&](const char* mixamo, const char* unreal) { return find({word + mixamo, unreal + tail}); };
        clavicle[s] = both("shoulder", "clavicle");
        upperArm[s] = both("arm", "upperarm");
        lowerArm[s] = both("forearm", "lowerarm");
        hand[s]     = both("hand", "hand");
        thigh[s]    = both("upleg", "thigh");
        calf[s]     = both("leg", "calf");
        foot[s]     = both("foot", "foot");
        toe[s]      = both("toebase", "ball");
        for (int b : {upperArm[s], lowerArm[s], hand[s], thigh[s], calf[s], foot[s]})
            if (b < 0) return false;
        // (Each below the one before it: names alone could belong to a prop or a second body.)
        if (!Within(parents, lowerArm[s], upperArm[s]) || !Within(parents, hand[s], lowerArm[s]) || !Within(parents, calf[s], thigh[s]) || !Within(parents, foot[s], calf[s])) return false;
        if (clavicle[s] < 0) clavicle[s] = parents[static_cast<size_t>(upperArm[s])];
        for (int f = 0; f < 5; ++f) {
            for (int k = 1; k <= 4; ++k) {
                const std::string num = std::to_string(k);
                const int         b   = find({word + "hand" + fingers[f] + num, std::string(fingers[f]) + "_0" + num + tail});
                if (b >= 0) finger[s][f].push_back(b);
            }
        }
    }
    chest = clavicle[1] >= 0 ? parents[static_cast<size_t>(clavicle[1])] : -1;
    if (chest < 0 || !Within(parents, chest, hips) || !Within(parents, head, chest)) return false;
    for (int b = chest; b >= 0 && b != hips; b = parents[static_cast<size_t>(b)]) spine.insert(spine.begin(), b);
    for (int b = head; b >= 0 && b != chest; b = parents[static_cast<size_t>(b)]) neck.insert(neck.begin(), b);
    return true;
}

int RetargetBody::Find(const std::string& name) const {
    const std::string n = Plain(name);
    for (size_t i = 0; i < names.size(); ++i)
        if (Plain(names[i]) == n) return static_cast<int>(i);
    return -1;
}

RetargetBody::Sole RetargetBody::SoleOf(int side) const {
    if (sole[side].known) return sole[side];
    Sole            s;
    const glm::vec3 ankle = rest[static_cast<size_t>(map.foot[side])].pos;
    const glm::vec3 toe   = map.toe[side] >= 0 ? rest[static_cast<size_t>(map.toe[side])].pos - ankle : glm::vec3(0.0f, 0.0f, 0.1f);
    s.heel                = {0.0f, -ankle.y, 0.0f};
    s.ball                = {toe.x, -ankle.y, toe.z};
    return s;
}

void RetargetBody::ReadSoles(const SkinnedModelData& data) {
    for (int side = 0; side < 2; ++side) {
        sole[side] = {};
        if (map.toe[side] < 0) continue;
        const glm::vec3 ankle = rest[static_cast<size_t>(map.foot[side])].pos;
        const glm::vec3 toe   = rest[static_cast<size_t>(map.toe[side])].pos - ankle;
        const float     flat  = std::hypot(toe.x, toe.z);
        if (flat < 1e-4f) continue;
        const glm::vec3        way(toe.x / flat, 0.0f, toe.z / flat);
        std::vector<glm::vec2> skin;  // along the foot, up
        for (const auto& mesh : data.SubMeshes)
            for (const SkinnedVertex& v : mesh.Vertices) {
                float on = 0.0f;
                for (int k = 0; k < MAX_BONE_INFLUENCE; ++k)
                    if (v.BoneIds[k] >= 0 && Within(parents, v.BoneIds[k], map.foot[side])) on += v.BoneWeights[k];
                if (on < 0.5f) continue;
                const glm::vec3 p = glm::vec3(toBody * glm::vec4(v.Position, 1.0f)) - ankle;
                skin.push_back({glm::dot(p, way), p.y});
            }
        if (skin.size() < 16) continue;
        float back = 1e9f, front = -1e9f;
        for (const glm::vec2& p : skin) back = std::min(back, p.x), front = std::max(front, p.x);
        const float wide = front - back;
        // The lowest at each end, seen square to the line they make: a tilted foot too.
        glm::vec2 heel(0.0f), ball(0.0f);
        float     slope = 0.0f;
        for (int i = 0; i < 4; ++i) {
            float a = 1e9f, b = 1e9f;
            for (const glm::vec2& p : skin) {
                const float h = p.y - slope * p.x;
                if (p.x < back + 0.3f * wide && h < a) a = h, heel = p;
                if (std::abs(p.x - flat) < 0.15f * wide && h < b) b = h, ball = p;
            }
            if (ball.x - heel.x < 0.2f * wide) break;
            slope = (ball.y - heel.y) / (ball.x - heel.x);
        }
        if (ball.x - heel.x < 0.2f * wide || std::abs(slope) > 1.0f) continue;
        // (The ball's point right under its joint, on that line.)
        sole[side].heel  = way * heel.x + kUp * heel.y;
        sole[side].ball  = way * flat + kUp * (heel.y + slope * (flat - heel.x));
        sole[side].known = true;
    }
}

bool RetargetBody::Finish() {
    order.clear();
    const size_t n = names.size();
    if (n == 0 || parents.size() != n || rest.size() != n) return false;
    std::vector<std::vector<int>> children(n);
    std::deque<int>               queue;
    for (size_t i = 0; i < n; ++i) {
        const int p = parents[i];
        if (p >= static_cast<int>(n)) return false;
        if (p < 0) queue.push_back(static_cast<int>(i));
        else children[static_cast<size_t>(p)].push_back(static_cast<int>(i));
    }
    while (!queue.empty()) {
        const int b = queue.front();
        queue.pop_front();
        order.push_back(b);
        for (int c : children[static_cast<size_t>(b)]) queue.push_back(c);
    }
    if (boneScale.size() != n) boneScale.assign(n, 1.0f);
    return order.size() == n && map.Find(names, parents);
}

bool RetargetBody::FromModel(const SkinnedModelData& data, float height, RetargetBody& out) {
    const size_t n = data.Bones.size();
    out.names.assign(n, {});
    out.parents.assign(n, -1);
    out.rest.assign(n, Joint{});
    out.boneScale.assign(n, 1.0f);
    std::vector<glm::mat4> bind(n);
    for (size_t i = 0; i < n; ++i) {
        out.names[i]   = data.Bones[i].Name;
        out.parents[i] = data.Bones[i].ParentIndex;
        bind[i]        = glm::inverse(data.Bones[i].OffsetMatrix);
    }
    if (!out.Finish()) return false;

    const HumanoidJoints& m  = out.map;
    const auto            at = [&](int b) { return glm::vec3(bind[static_cast<size_t>(b)][3]); };
    // A direction measured on a bind pose is a little off the file's axes; within 10 degrees of one it
    // is that axis.
    const auto snap = [](const glm::vec3& d) {
        int k = 0;
        for (int i = 1; i < 3; ++i)
            if (std::abs(d[i]) > std::abs(d[k])) k = i;
        glm::vec3 axis(0.0f);
        axis[k] = d[k] > 0.0f ? 1.0f : -1.0f;
        return glm::dot(axis, d) > 0.985f ? axis : d;
    };
    const glm::vec3 feet  = 0.5f * (at(m.foot[0]) + at(m.foot[1]));
    const glm::vec3 up    = snap(glm::normalize(at(m.head) - feet));
    glm::vec3       right = (at(m.upperArm[1]) - at(m.upperArm[0])) + (at(m.thigh[1]) - at(m.thigh[0]));
    right                 = snap(glm::normalize(right - up * glm::dot(right, up)));
    right                 = glm::normalize(right - up * glm::dot(right, up));

    // How low and how high the skin goes (what a triangle uses: a file may hold loose points).
    float low = std::numeric_limits<float>::max(), high = std::numeric_limits<float>::lowest();
    for (const auto& mesh : data.SubMeshes) {
        for (uint32_t i : mesh.Indices) {
            if (i >= mesh.Vertices.size()) continue;
            const float h = glm::dot(mesh.Vertices[i].Position - feet, up);
            low = std::min(low, h), high = std::max(high, h);
        }
    }
    if (high <= low) low = -0.06f * glm::dot(at(m.head) - feet, up), high = 1.1f * glm::dot(at(m.head) - feet, up);
    if (height > 0.0f) out.scale = height / (high - low);
    const glm::vec3 origin = at(m.hips) - up * (glm::dot(at(m.hips) - feet, up) - low);
    const glm::mat3 turn   = glm::mat3(glm::vec3(-1.0f, 0.0f, 0.0f), kUp, glm::vec3(0.0f, 0.0f, 1.0f)) * glm::transpose(glm::mat3(right, up, glm::cross(up, right)));
    out.toScene            = glm::inverse(data.GlobalInverseTransform);
    out.toBody             = glm::scale(glm::mat4(1.0f), glm::vec3(out.scale)) * glm::mat4(turn) * glm::translate(glm::mat4(1.0f), -origin);

    for (size_t i = 0; i < n; ++i) {
        const glm::mat4 g = out.toBody * bind[i];
        const glm::vec3 x(g[0]), y(g[1]), z(g[2]);
        out.rest[i].pos  = glm::vec3(g[3]);
        out.rest[i].rot  = glm::normalize(glm::quat_cast(glm::mat3(glm::normalize(x), glm::normalize(y), glm::normalize(z))));
        out.boneScale[i] = (glm::length(x) + glm::length(y) + glm::length(z)) / 3.0f;
    }
    out.ReadSoles(data);
    return true;
}

// ------------------------------------------------------------------------------------------ build

void SkeletonRetarget::AlignRest() {
    const HumanoidJoints&  t = target_.map;
    const HumanoidJoints&  s = source_.map;
    const size_t           n = target_.rest.size();
    std::vector<glm::quat> turn(n, kNoTurn);
    std::vector<int>       next(n, -1), sBone(n, -1), sNext(n, -1);  // a bone lined up by where the next one is
    std::vector<glm::quat> fixed(n, kNoTurn);
    std::vector<char>      isFixed(n, 0);

    const auto along = [&](int b, int e, int sb, int se) {
        if (b < 0 || e < 0 || sb < 0 || se < 0) return;
        next[static_cast<size_t>(b)] = e, sBone[static_cast<size_t>(b)] = sb, sNext[static_cast<size_t>(b)] = se;
    };
    const auto set = [&](int b, const glm::quat& q) {
        if (b >= 0) fixed[static_cast<size_t>(b)] = q, isFixed[static_cast<size_t>(b)] = 1;
    };
    // Both stand upright in their bind poses: trunk, neck and head are lined up as they are, with the
    // posture the model was made with.
    set(t.hips, kNoTurn);
    for (int b : t.spine) set(b, kNoTurn);
    for (int b : t.neck) set(b, kNoTurn);
    for (int i = 0; i < 2; ++i) {
        set(t.clavicle[i], kNoTurn);
        along(t.upperArm[i], t.lowerArm[i], s.upperArm[i], s.lowerArm[i]);
        along(t.lowerArm[i], t.hand[i], s.lowerArm[i], s.hand[i]);
        along(t.thigh[i], t.calf[i], s.thigh[i], s.calf[i]);
        along(t.calf[i], t.foot[i], s.calf[i], s.foot[i]);
        const auto from = [](const RetargetBody& b, int x, int y) { return b.rest[static_cast<size_t>(y)].pos - b.rest[static_cast<size_t>(x)].pos; };
        // The hand by its palm: wrist to middle knuckle, little finger to index.
        const std::vector<int>*tf = t.finger[i], *sf = s.finger[i];
        if (!tf[1].empty() && !tf[2].empty() && !tf[4].empty() && !sf[1].empty() && !sf[2].empty() && !sf[4].empty())
            set(t.hand[i], FrameTurn(from(target_, t.hand[i], tf[2][0]), from(target_, tf[4][0], tf[1][0]), from(source_, s.hand[i], sf[2][0]), from(source_, sf[4][0], sf[1][0])));
        for (int f = 0; f < 5; ++f)
            for (size_t k = 0; k + 1 < std::min(tf[f].size(), sf[f].size()); ++k) along(tf[f][k], tf[f][k + 1], sf[f][k], sf[f][k + 1]);
        // The foot by its sole, on the same ground and pointing the same way.
        glm::quat stand = kNoTurn;
        if (t.toe[i] >= 0 && s.toe[i] >= 0) {
            glm::vec3 a, aLeft, b, bLeft;
            SoleFrame(target_, i, a, aLeft), SoleFrame(source_, i, b, bLeft);
            stand = FrameTurn(a, aLeft, b, bLeft);
        }
        set(t.foot[i], stand);
        set(t.toe[i], stand);
    }

    aligned_.assign(n, Joint{});
    for (int b : target_.order) {
        const size_t i = static_cast<size_t>(b);
        const int    p = target_.parents[i];
        glm::quat    q = p >= 0 ? turn[static_cast<size_t>(p)] : kNoTurn;
        if (isFixed[i]) q = fixed[i];
        else if (next[i] >= 0) {
            const glm::vec3 have = q * (target_.rest[static_cast<size_t>(next[i])].pos - target_.rest[i].pos);
            const glm::vec3 want = source_.rest[static_cast<size_t>(sNext[i])].pos - source_.rest[static_cast<size_t>(sBone[i])].pos;
            if (glm::length(have) > 1e-5f && glm::length(want) > 1e-5f) q = glm::normalize(Swing(have, want) * q);
        }
        turn[i]         = q;
        aligned_[i].rot = glm::normalize(q * target_.rest[i].rot);
        aligned_[i].pos = p < 0 ? target_.rest[i].pos : aligned_[static_cast<size_t>(p)].pos + turn[static_cast<size_t>(p)] * (target_.rest[i].pos - target_.rest[static_cast<size_t>(p)].pos);
    }
}

void SkeletonRetarget::AddLimb(int start, int mid, int end, int sStart, int sMid, int sEnd, const glm::vec3& hinge) {
    Limb l;
    l.start = start, l.mid = mid, l.end = end, l.sStart = sStart, l.sMid = sMid, l.sEnd = sEnd;
    for (int b : target_.order) {
        if (Within(target_.parents, b, end)) l.tip.push_back(b);
        else if (Within(target_.parents, b, mid)) l.lower.push_back(b);
        else if (Within(target_.parents, b, start)) l.upper.push_back(b);
    }
    const auto length = [](const std::vector<Joint>& at, int a, int b) { return glm::distance(at[static_cast<size_t>(a)].pos, at[static_cast<size_t>(b)].pos); };
    l.upperLength     = length(aligned_, start, mid);
    l.lowerLength     = length(aligned_, mid, end);
    l.sourceLength    = length(source_.rest, sStart, sMid) + length(source_.rest, sMid, sEnd);
    const glm::vec3 way = Unit(aligned_[static_cast<size_t>(mid)].pos - aligned_[static_cast<size_t>(start)].pos, -kUp);
    l.hinge             = glm::conjugate(aligned_[static_cast<size_t>(start)].rot) * Unit(hinge - way * glm::dot(hinge, way), hinge);
    (end == target_.map.foot[0] || end == target_.map.foot[1] ? legs_ : arms_).push_back(l);
}

bool TwistShare(const RetargetBody& body, int bone, int& driver, int& tip, float& share) {
    if (bone < 0 || bone >= body.Count() || Plain(body.names[static_cast<size_t>(bone)]).find("twist") == std::string::npos) return false;
    const int             limb = body.parents[static_cast<size_t>(bone)];
    const HumanoidJoints& m    = body.map;
    for (int s = 0; s < 2 && limb >= 0; ++s) {
        const bool upper = limb == m.upperArm[s] || limb == m.thigh[s];
        if (!upper && limb != m.lowerArm[s] && limb != m.calf[s]) continue;
        tip = limb == m.upperArm[s] ? m.lowerArm[s] : limb == m.thigh[s] ? m.calf[s] : limb == m.lowerArm[s] ? m.hand[s] : m.foot[s];
        const glm::vec3 a = body.rest[static_cast<size_t>(limb)].pos, along = body.rest[static_cast<size_t>(tip)].pos - a;
        const float     at = std::clamp(glm::dot(body.rest[static_cast<size_t>(bone)].pos - a, along) / std::max(glm::dot(along, along), 1e-8f), 0.0f, 1.0f);
        // The forearm and the calf turn more and more towards the hand and the foot; the upper arm and
        // the thigh undo their own turn, less and less away from the trunk.
        driver = upper ? limb : tip;
        share  = upper ? at - 1.0f : at;
        return true;
    }
    return false;
}

void SkeletonRetarget::AddTwists() {
    for (int b = 0; b < target_.Count(); ++b) {
        Twist t;
        int   tip = -1;
        if (!TwistShare(target_, b, t.driver, tip, t.share)) continue;
        t.bone                = b;
        const int       limb  = target_.parents[static_cast<size_t>(b)];
        const glm::vec3 way   = Unit(target_.rest[static_cast<size_t>(tip)].pos - target_.rest[static_cast<size_t>(limb)].pos, kUp);
        t.axis                = glm::conjugate(target_.rest[static_cast<size_t>(t.driver)].rot) * way;
        t.inBone              = glm::conjugate(target_.rest[static_cast<size_t>(b)].rot) * way;
        const int s           = source_.Find(target_.names[static_cast<size_t>(b)]);
        int       sDriver = -1, sTip = -1;
        float     sShare = 0.0f;
        if (s >= 0 && TwistShare(source_, s, sDriver, sTip, sShare)) {
            const glm::vec3 sWay = Unit(source_.rest[static_cast<size_t>(sTip)].pos - source_.rest[static_cast<size_t>(source_.parents[static_cast<size_t>(s)])].pos, kUp);
            t.matched            = true;
            t.sDriver            = sDriver;
            t.sAxis              = glm::conjugate(source_.rest[static_cast<size_t>(sDriver)].rot) * sWay;
        }
        twists_.push_back(t);
    }
}

bool SkeletonRetarget::Build(const RetargetBody& source, const RetargetBody& target, const RetargetOptions& options) {
    bones_.clear(), legs_.clear(), arms_.clear(), twists_.clear(), aligned_.clear(), offsets_.clear();
    source_ = source, target_ = target, options_ = options;
    if (!source_.Finish() || !target_.Finish()) return false;
    AlignRest();

    const HumanoidJoints& t = target_.map;
    const HumanoidJoints& s = source_.map;
    std::vector<Bone>     bones(target_.rest.size());
    for (int b = 0; b < target_.Count(); ++b) {
        const size_t i = static_cast<size_t>(b);
        const int    p = target_.parents[i];
        bones[i].local = aligned_[i];
        if (p >= 0) {
            const Joint&    q = aligned_[static_cast<size_t>(p)];
            const glm::quat u = glm::conjugate(q.rot);
            bones[i].local    = {u * (aligned_[i].pos - q.pos), glm::normalize(u * aligned_[i].rot)};
        }
        // Whatever both have by the same name (a palm bone, a helper).
        bones[i].from = source_.Find(target_.names[i]);
    }
    const auto pair = [&](int b, int from) {
        if (b >= 0) bones[static_cast<size_t>(b)].from = from;
    };
    // A chain on another: bone by bone with as many in both, else by how far along it each one is.
    const auto chain = [&](const std::vector<int>& ours, const std::vector<int>& theirs) {
        if (theirs.empty()) return;
        const auto shares = [](const std::vector<Joint>& at, const std::vector<int>& c) {
            std::vector<float> d(c.size(), 0.0f);
            for (size_t i = 1; i < c.size(); ++i) d[i] = d[i - 1] + glm::distance(at[static_cast<size_t>(c[i])].pos, at[static_cast<size_t>(c[i - 1])].pos);
            for (float& x : d) x = d.back() > 1e-6f ? x / d.back() : 1.0f;
            return d;
        };
        const std::vector<float> a = shares(target_.rest, ours), b = shares(source_.rest, theirs);
        for (size_t i = 0; i < ours.size(); ++i) {
            Bone& o = bones[static_cast<size_t>(ours[i])];
            o.next = -1, o.between = 0.0f;
            if (ours.size() == theirs.size()) {
                o.from = theirs[i];
                continue;
            }
            size_t k = 0;
            while (k + 1 < b.size() && b[k + 1] < a[i] - 1e-5f) ++k;
            o.from = theirs[k];
            if (k + 1 < b.size()) o.next = theirs[k + 1], o.between = std::clamp((a[i] - b[k]) / std::max(b[k + 1] - b[k], 1e-6f), 0.0f, 1.0f);
        }
    };
    pair(t.hips, s.hips);
    chain(t.spine, s.spine);
    chain(t.neck, s.neck);
    for (int i = 0; i < 2; ++i) {
        pair(t.clavicle[i], s.clavicle[i]);
        pair(t.upperArm[i], s.upperArm[i]), pair(t.lowerArm[i], s.lowerArm[i]), pair(t.hand[i], s.hand[i]);
        pair(t.thigh[i], s.thigh[i]), pair(t.calf[i], s.calf[i]), pair(t.foot[i], s.foot[i]), pair(t.toe[i], s.toe[i]);
        for (int f = 0; f < 5; ++f) {
            // (A finger the source has not got: it stays as the model has it.)
            for (size_t k = 0; k < t.finger[i][f].size(); ++k) pair(t.finger[i][f][k], k < s.finger[i][f].size() ? s.finger[i][f][k] : -1);
        }
        AddLimb(t.thigh[i], t.calf[i], t.foot[i], s.thigh[i], s.calf[i], s.foot[i], glm::vec3(1.0f, 0.0f, 0.0f));
        AddLimb(t.upperArm[i], t.lowerArm[i], t.hand[i], s.upperArm[i], s.lowerArm[i], s.hand[i], glm::vec3(0.0f, i == 0 ? -1.0f : 1.0f, 0.0f));
        const auto in = [](const Joint& frame, const glm::vec3& v) { return glm::conjugate(frame.rot) * v; };
        legs_[static_cast<size_t>(i)].touch  = in(target_.rest[static_cast<size_t>(t.foot[i])], target_.SoleOf(i).ball);
        legs_[static_cast<size_t>(i)].sTouch = in(source_.rest[static_cast<size_t>(s.foot[i])], source_.SoleOf(i).ball);
        arms_[static_cast<size_t>(i)].touch  = in(aligned_[static_cast<size_t>(t.hand[i])], Palm(target_, aligned_, i));
        arms_[static_cast<size_t>(i)].sTouch = in(source_.rest[static_cast<size_t>(s.hand[i])], Palm(source_, source_.rest, i));
    }
    bones_ = std::move(bones);
    AddTwists();
    return true;
}

// ------------------------------------------------------------------------------------------ solve

float SkeletonRetarget::TwistOf(const std::vector<Joint>& rest, const std::vector<int>& parents, const std::vector<Joint>& now, int driver, const glm::vec3& axis) const {
    const size_t d = static_cast<size_t>(driver);
    const int    p = parents[d];
    if (p < 0) return 0.0f;
    const glm::quat was = glm::conjugate(rest[static_cast<size_t>(p)].rot) * rest[d].rot, is = glm::conjugate(now[static_cast<size_t>(p)].rot) * now[d].rot;
    glm::quat       q = glm::conjugate(was) * is;
    if (q.w < 0.0f) q = -q;
    return 2.0f * std::atan2(glm::dot(glm::vec3(q.x, q.y, q.z), axis), q.w);
}

// Bends and swings a limb until its end is at `goal`. The end keeps the way it faces, and the elbow or
// knee the side it was on.
//
// The last of a limb's reach is used up slowly: straightening at an even pace, the joint would turn
// faster and faster and stop dead. What that leaves missing is drawn out, as far as `stretch` lets it.
// `straight`: how near to straight the source's own limb is; up to there nothing is held back.
void SkeletonRetarget::Reach(const Limb& l, const glm::vec3& goal, float straight, std::vector<Joint>& out) const {
    const glm::vec3 a = out[static_cast<size_t>(l.start)].pos;
    glm::vec3       u = out[static_cast<size_t>(l.mid)].pos - a, v = out[static_cast<size_t>(l.end)].pos - out[static_cast<size_t>(l.mid)].pos;
    const glm::vec3 to    = goal - a;
    const float     full  = l.upperLength + l.lowerLength;
    const float     away   = glm::length(to);
    const float     reach = away / full, free = std::clamp(straight, 1.0f - kSoftReach, 1.0f), soft = 1.0f - free;
    const float     used  = reach <= free ? reach : soft > 1e-4f ? free + soft * (1.0f - std::exp((free - reach) / soft)) : std::min(reach, 1.0f);
    const float     drawn = std::clamp(reach / std::max(used, 1e-4f), 1.0f, 1.0f + options_.stretch);
    // (Past what it may be drawn out it ends short of the goal, bent as little as it was.)
    const float     bent  = std::min(away, used * full * drawn);
    u *= drawn, v *= drawn;
    const float     lu = l.upperLength * drawn, lv = l.lowerLength * drawn;
    const glm::vec3 hinge = out[static_cast<size_t>(l.start)].rot * l.hinge;
    const float     want  = std::acos(std::clamp((bent * bent - lu * lu - lv * lv) / (2.0f * lu * lv), -1.0f, 1.0f));
    glm::quat       bend  = kNoTurn;
    for (int i = 0; i < 8; ++i) {
        // Nearly straight, the limb says little of its own plane: the hinge of the joint does.
        const glm::vec3 cross = glm::cross(u, v) / (lu * lv);
        const glm::vec3 axis  = Unit(cross + 0.08f * hinge, hinge);
        const float     is    = std::atan2(glm::length(cross), glm::dot(u, v) / (lu * lv));
        // A knee a little past straight stays so where the length allows it.
        const bool  past = glm::dot(cross, axis) < 0.0f;
        const float next = past ? glm::mix(-want, want, Ease((want - is) / 0.07f)) : want;
        const float turn = next - (past ? -is : is);
        if (std::abs(turn) < 1e-5f) break;
        const glm::quat q = glm::angleAxis(turn, axis);
        v                 = q * v;
        bend              = q * bend;
    }
    const glm::quat swing = away > 1e-4f && glm::length(u + v) > 1e-4f ? Swing(u + v, to) : kNoTurn;
    bend                  = glm::normalize(swing * bend);
    const auto place      = [&](int b, float k) {
        const size_t i = static_cast<size_t>(b), p = static_cast<size_t>(target_.parents[i]);
        out[i].pos     = out[p].pos + out[p].rot * (bones_[i].local.pos * k);
    };
    for (int b : l.upper) {
        out[static_cast<size_t>(b)].rot = glm::normalize(swing * out[static_cast<size_t>(b)].rot);
        if (b != l.start) place(b, drawn);
    }
    for (int b : l.lower) {
        out[static_cast<size_t>(b)].rot = glm::normalize(bend * out[static_cast<size_t>(b)].rot);
        place(b, drawn);
    }
    for (int b : l.tip) place(b, b == l.end ? drawn : 1.0f);
}

glm::vec3 SkeletonRetarget::PalmShift(const std::vector<Joint>& source, const std::vector<Joint>& target, int side) const {
    if (arms_.size() != 2 || source.size() != source_.rest.size() || target.size() != bones_.size()) return glm::vec3(0.0f);
    const Limb&  l = arms_[static_cast<size_t>(side)];
    const Joint &a = source[static_cast<size_t>(l.sEnd)], &b = target[static_cast<size_t>(l.end)];
    return b.pos + b.rot * l.touch - a.pos - a.rot * l.sTouch;
}

void SkeletonRetarget::Solve(const std::vector<Joint>& source, std::vector<Joint>& out, const RetargetTouch& touch) const {
    if (bones_.empty() || source.size() != source_.rest.size()) return;
    out.resize(bones_.size());
    const auto turned = [&](int b) { return source[static_cast<size_t>(b)].rot * glm::conjugate(source_.rest[static_cast<size_t>(b)].rot); };

    // The pelvis: as high in its own body as the source's is in it. Below standing height it is measured
    // from the seat, not from the joint, so that a body sitting or lying is as thick as it is; above it
    // and under the seat the way it goes is the source's.
    const int   hips = target_.map.hips, sHips = source_.map.hips;
    const float tall = target_.rest[static_cast<size_t>(hips)].pos.y, sTall = source_.rest[static_cast<size_t>(sHips)].pos.y;
    const float seat = 0.12f * tall, sSeat = 0.12f * sTall;
    glm::vec3   pelvis = source[static_cast<size_t>(sHips)].pos;
    if (pelvis.y > sTall) pelvis.y += tall - sTall;
    else if (pelvis.y < sSeat) pelvis.y += seat - sSeat;
    else pelvis.y = seat + (pelvis.y - sSeat) * (tall - seat) / (sTall - sSeat);

    for (int b : target_.order) {
        const size_t i = static_cast<size_t>(b);
        const Bone&  k = bones_[i];
        const int    p = target_.parents[i];
        if (k.from >= 0) {
            glm::quat q = turned(k.from);
            if (k.next >= 0) q = glm::slerp(q, turned(k.next), k.between);
            out[i].rot = glm::normalize(q * aligned_[i].rot);
        } else out[i].rot = p < 0 ? k.local.rot : glm::normalize(out[static_cast<size_t>(p)].rot * k.local.rot);
        if (b == hips) out[i].pos = pelvis;
        else if (p >= 0) out[i].pos = out[static_cast<size_t>(p)].pos + out[static_cast<size_t>(p)].rot * k.local.pos;
        else out[i].pos = k.local.pos + (k.from >= 0 ? source[static_cast<size_t>(k.from)].pos - source_.rest[static_cast<size_t>(k.from)].pos : glm::vec3(0.0f));
    }

    // Where each end goes: what it touches with (the ball of the foot, the palm) at the same place.
    const auto goal = [&](const Limb& l, float toSource, const glm::vec3& aside = glm::vec3(0.0f)) {
        const Joint&    end = source[static_cast<size_t>(l.sEnd)];
        const glm::vec3 there = end.pos + end.rot * l.sTouch - out[static_cast<size_t>(l.end)].rot * l.touch + aside;
        const glm::vec3 from  = out[static_cast<size_t>(l.start)].pos;
        const glm::vec3 own   = (end.pos - source[static_cast<size_t>(l.sStart)].pos) * ((l.upperLength + l.lowerLength) / l.sourceLength);
        // A body of another size with its legs drawn up in the air has the source's feet beside or above
        // its own hips: there the leg goes as the source's goes, not to where that foot is.
        const float     apart = std::acos(std::clamp(glm::dot(Unit(own, kUp), Unit(there - from, kUp)), -1.0f, 1.0f));
        // And what is well out of reach is not reached for: the arm would be held straight at it.
        const float     past  = glm::length(there - from) / (l.upperLength + l.lowerLength) - 1.0f - options_.stretch;
        const float     share = std::clamp(toSource, 0.0f, 1.0f) * (1.0f - Ease((apart - kSameWay) / kSameWay)) * (1.0f - Ease(past / kLetGo));
        return share >= 1.0f ? there : glm::mix(from + own, there, share);
    };
    const auto straight = [&](const Limb& l) { return glm::distance(source[static_cast<size_t>(l.sStart)].pos, source[static_cast<size_t>(l.sEnd)].pos) / l.sourceLength; };
    float drop = 0.0f;
    for (size_t i = 0; i < legs_.size(); ++i) {
        const Limb&     l = legs_[i];
        const glm::vec3 g = goal(l, options_.feetToSource * touch.foot[i]), a = out[static_cast<size_t>(l.start)].pos;
        const float     reach = l.upperLength + l.lowerLength, flat = std::hypot(g.x - a.x, g.z - a.z);
        if (a.y > g.y) drop = std::max(drop, a.y - g.y - std::sqrt(std::max(reach * reach - flat * flat, 0.0f)));
    }
    drop = std::min(drop, options_.drop * tall);
    if (drop > 0.0f)
        for (size_t i = 0; i < out.size(); ++i)
            if (Within(target_.parents, static_cast<int>(i), hips)) out[i].pos.y -= drop;
    for (size_t i = 0; i < legs_.size(); ++i) Reach(legs_[i], goal(legs_[i], options_.feetToSource * touch.foot[i]), straight(legs_[i]), out);
    Reach(arms_[1], goal(arms_[1], options_.handsToSource * touch.hand[1]), straight(arms_[1]), out);
    const glm::vec3 aside = touch.together > 0.0f ? touch.together * PalmShift(source, out, 1) : glm::vec3(0.0f);
    Reach(arms_[0], goal(arms_[0], options_.handsToSource * touch.hand[0], aside), straight(arms_[0]), out);

    for (const Twist& t : twists_) {
        // (From the bind pose the skin was made in, not the lined up one: a hand the lining up turned
        // is a turn the forearm shares too.)
        float turn = TwistOf(target_.rest, target_.parents, out, t.driver, t.axis);
        if (t.matched) turn = std::remainder(turn - TwistOf(source_.rest, source_.parents, source, t.sDriver, t.sAxis), 6.28318531f);
        Joint& j = out[static_cast<size_t>(t.bone)];
        j.rot    = glm::normalize(j.rot * glm::angleAxis(t.share * turn, t.inBone));
    }
    ApplyOffsets(out);
}

void SkeletonRetarget::SetOffsets(const std::vector<BoneOffset>& offsets) {
    offsets_.clear();
    for (int b : target_.order)
        for (const BoneOffset& o : offsets)
            if (target_.Find(o.bone) == b && (o.move != glm::vec3(0.0f) || o.turn != kNoTurn)) offsets_.push_back({b, o});
}

void SkeletonRetarget::ApplyOffsets(std::vector<Joint>& out) const {
    for (const Offset& o : offsets_) {
        const size_t    b     = static_cast<size_t>(o.bone);
        const glm::quat since = out[b].rot * glm::conjugate(target_.rest[b].rot);
        const glm::quat turn  = glm::normalize(since * o.by.turn * glm::conjugate(since));
        const glm::vec3 joint = out[b].pos, there = joint + since * o.by.move;
        for (int i : target_.order) {
            if (!Within(target_.parents, i, o.bone)) continue;
            Joint& j = out[static_cast<size_t>(i)];
            j.pos    = there + turn * (j.pos - joint);
            j.rot    = glm::normalize(turn * j.rot);
        }
    }
}

void SkeletonRetarget::ToPose(const std::vector<Joint>& joints, Pose& out) const {
    const size_t n = bones_.size();
    if (joints.size() != n) return;
    out.Resize(n);
    for (size_t i = 0; i < n; ++i) {
        const int      p = target_.parents[i];
        BoneTransform& t = out[i];
        if (p < 0) {
            glm::mat4 m = glm::mat4_cast(joints[i].rot);
            m[3]        = glm::vec4(joints[i].pos, 1.0f);
            glm::vec3 skew;
            glm::vec4 view;
            glm::decompose(target_.toScene * glm::scale(m, glm::vec3(target_.boneScale[i])), t.scale, t.rotation, t.position, skew, view);
            continue;
        }
        const Joint&    q = joints[static_cast<size_t>(p)];
        const float     s = target_.boneScale[static_cast<size_t>(p)];
        const glm::quat u = glm::conjugate(q.rot);
        t.position        = u * (joints[i].pos - q.pos) / s;
        t.rotation        = glm::normalize(u * joints[i].rot);
        t.scale           = glm::vec3(target_.boneScale[i] / s);
    }
}

}  // namespace se::anim
