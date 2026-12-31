// Checks PlantBones on a model: the bones form one tree from the ground up, every vertex follows
// some, and bending them all neither tears the wood nor pulls a leaf apart.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <glm.hpp>
#include <gtc/matrix_transform.hpp>
#include <vector>

#include "engine/renderer/PlantBones.h"
#include "engine/renderer/Wind.h"
#include "engine/resources/AssimpModelLoader.h"
#include "engine/resources/ModelData.h"

namespace {

int  failed = 0;
void Check(bool ok, const char* what) {
    if (!ok) ++failed;
    std::printf("  %-4s %s\n", ok ? "ok" : "FAIL", what);
}

void CheckTree(const se::PlantBones& plant) {
    bool             ordered = true, less = true;
    int              deepest = 0;
    float            apart   = 0.0f;
    std::vector<int> depth;
    for (size_t b = 0; b < plant.Bones.size(); ++b) {
        const se::PlantBone& bone = plant.Bones[b];
        ordered                   = ordered && (b == 0 ? bone.Parent < 0
                                                       : bone.Parent >= 0 && bone.Parent < static_cast<int>(b));
        depth.push_back(bone.Parent < 0 || !ordered ? 0 : depth[bone.Parent] + 1);
        deepest = std::max(deepest, depth.back());
        if (bone.Parent >= 0)
            less = less && bone.Carries <= plant.Bones[bone.Parent].Carries * 1.001f;
        if (b < 12 || b % 16 == 0)
            std::printf(
                "  bone %2zu of %2d: from %6.2f %6.2f %6.2f, %5.2f m long, %5.1f cm thick, carries "
                "%6.2f m2, front %6.2f m2\n",
                b, bone.Parent, bone.From.x, bone.From.y, bone.From.z,
                glm::length(bone.To - bone.From), 200.0f * bone.Radius, bone.Carries, bone.Front);
    }
    std::printf("  %zu bones, %d deep\n", plant.Bones.size(), deepest);
    Check(ordered, "one tree, each bone after the one it grows from");
    Check(less, "no branch carries more than what it grows from");
    Check(plant.Bones.size() >= 8 && deepest >= 3, "the branches have bones of their own");
}

// Every bone turned by `angle` about an axis across it.
std::vector<glm::mat4> Bend(const se::PlantBones& plant, float angle) {
    std::vector<glm::mat4> pose;
    for (const se::PlantBone& b : plant.Bones) {
        const glm::mat4 turn = glm::translate(glm::mat4(1.0f), b.From) *
                               glm::rotate(glm::mat4(1.0f), angle, glm::vec3(0.8f, 0.0f, 0.6f)) *
                               glm::translate(glm::mat4(1.0f), -b.From);
        pose.push_back(b.Parent < 0 ? glm::mat4(1.0f) : pose[b.Parent] * turn);
    }
    return pose;
}

void CheckBend(const std::vector<se::LeafVoxelPart>& parts, const se::PlantBones& plant) {
    std::vector<int> depth;
    for (const se::PlantBone& b : plant.Bones)
        depth.push_back(b.Parent < 0 ? 0 : depth[b.Parent] + 1);
    // (The same bend from foot to tip however many bones share it: 12 degrees.)
    const float each = 0.21f / static_cast<float>(*std::max_element(depth.begin(), depth.end()));
    const std::vector<glm::mat4> pose = Bend(plant, each);
    for (size_t p = 0; p < parts.size(); ++p) {
        std::vector<glm::vec3> bent;
        float                  furthest = 0.0f;
        for (size_t v = 0; v < parts[p].Vertices->size(); ++v) {
            const uint32_t  s = plant.Skin[p][v];
            const float     w = se::PlantBones::WeightOf(s);
            const glm::vec4 at((*parts[p].Vertices)[v].Position, 1.0f);
            bent.push_back(glm::vec3(w * (pose[se::PlantBones::BoneOf(s)] * at) +
                                     (1.0f - w) * (pose[se::PlantBones::ParentOf(s)] * at)));
            furthest = std::max(furthest, glm::length(bent.back() - glm::vec3(at)));
        }
        const std::vector<uint32_t>& ix    = *parts[p].Indices;
        size_t                       torn  = 0;
        float                        worst = 0.0f;
        for (size_t i = 0; i < ix.size(); i += 3)
            for (int k = 0; k < 3; ++k) {
                const uint32_t a = ix[i + k], b = ix[i + (k + 1) % 3];
                const float    more = std::abs(glm::length(bent[a] - bent[b]) -
                                               glm::length((*parts[p].Vertices)[a].Position -
                                                           (*parts[p].Vertices)[b].Position));
                worst               = std::max(worst, more), torn += more > 0.02f;
            }
        std::printf(
            "  part %zu, bent 12 degrees: moved up to %.2f m; %.3f %% of the edges longer or "
            "shorter by 2 cm, at most %.3f m\n",
            p, furthest, 100.0 * static_cast<double>(torn) / static_cast<double>(ix.size()), worst);
        Check(torn * 1000 < ix.size(), "less than one edge in a thousand is pulled");
    }
}

// In the wind: still without any, further in more, never past the reach told, smooth from frame to
// frame.
void CheckWind(const se::PlantBones& plant) {
    se::PlantSway          sway(plant.Bones);
    std::vector<glm::mat4> pose, was;
    size_t                 top = 0;
    for (size_t b = 1; b < plant.Bones.size(); ++b)
        if (plant.Bones[b].To.y > plant.Bones[top].To.y) top = b;
    float before = 0.0f;
    bool  more = true, within = true, bound = true, smooth = true;
    for (float speed : {0.0f, 2.0f, 4.0f, 8.0f, 16.0f, 30.0f}) {
        se::Wind::Speed() = speed;
        const float reaches = sway.Reach();
        float     most = 0.0f, told = 0.0f, jump = 0.0f;
        glm::vec3 mean(0.0f), last(0.0f);
        int       turns = 0;
        float     slope = 0.0f;
        for (int frame = 0; frame < 3600; ++frame) {
            const float     reach = sway.Pose(glm::mat4(1.0f), frame / 60.0, pose);
            const glm::vec3 at    = plant.Bones[top].To,
                            now   = glm::vec3(pose[top] * glm::vec4(at, 1.0f)) - at;
            most = std::max(most, glm::length(now)), told = std::max(told, reach),
            within = within && glm::length(now) <= reach + 1e-4f, bound = bound && reach <= reaches + 1e-4f;
            if (frame > 0) {
                const float step = glm::dot(now - last, se::Wind::Direction());
                jump  = std::max(jump, glm::length(now - last)), turns += step * slope < 0.0f,
                slope = step;
            }
            last = now, mean += now / 3600.0f;
        }
        std::printf(
            "  wind of %4.1f m/s: the top %.3f m off on the mean, %.3f m at most, comes back %.2f "
            "times a second; reach told %.2f m, %.2f m whenever; fastest %.2f m/s\n",
            speed, glm::length(mean), most, turns / 120.0f, told, reaches, jump * 60.0f);
        more   = more && (speed == 0.0f ? most == 0.0f : most > before),
        smooth = smooth && (speed == 0.0f || jump * 60.0f < speed);
        before = most;
    }
    se::Wind::Speed() = se::Wind::kBreeze;
    const auto from   = std::chrono::steady_clock::now();
    for (int plantAt = 0; plantAt < 800; ++plantAt)
        sway.Pose(glm::translate(glm::mat4(1.0f), glm::vec3(plantAt, 0.0f, 0.0f)), 1.0, pose);
    std::printf(
        "  a forest of 800 posed in %.1f ms\n",
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count());
    for (size_t b = 1; b < std::min<size_t>(sway.Bones(), 4); ++b)
        std::printf("  bone %zu: %.4f rad in the breeze, %.2f times a second\n", b,
                    sway.Beams()[b].bend, sway.Beams()[b].frequency);
    Check(more, "still without wind, and further off its place in more");
    Check(within, "never further than the reach told");
    Check(bound, "never further than the reach told for any time");
    Check(smooth, "the top never goes faster than the wind");
}

// The gusts take the top no further than the swing told from where the steady wind holds it, but for one frame in ten.
void CheckSwing(const se::PlantBones& plant) {
    se::PlantSway          sway(plant.Bones);
    std::vector<glm::mat4> pose;
    size_t                 top = 0;
    for (size_t b = 1; b < plant.Bones.size(); ++b)
        if (plant.Bones[b].To.y > plant.Bones[top].To.y) top = b;
    bool less = true, holds = true;
    for (float speed : {2.0f, 4.0f, 8.0f, 16.0f}) {
        se::Wind::Speed() = speed;
        const float            swing = sway.Swing();
        std::vector<glm::vec3> at;
        glm::vec3              mean(0.0f);
        for (int frame = 0; frame < 3600; ++frame) {
            sway.Pose(glm::mat4(1.0f), frame / 60.0, pose);
            at.push_back(glm::vec3(pose[top] * glm::vec4(plant.Bones[top].To, 1.0f)));
            mean += at.back() / 3600.0f;
        }
        const auto past = std::count_if(at.begin(), at.end(), [&](const glm::vec3& p) { return glm::length(p - mean) > swing; });
        std::printf("  wind of %4.1f m/s: swing told %.3f m of a reach of %.2f m; the top past it in %.1f %% of the frames\n", speed, swing, sway.Reach(), past / 36.0);
        less = less && swing > 0.0f && swing <= sway.Reach(), holds = holds && past <= 360;
    }
    se::Wind::Speed() = se::Wind::kBreeze;
    Check(less, "the swing told is some of the reach, never more");
    Check(holds, "the top is within the swing told of its mean place nine frames in ten");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return std::printf("plant_bones_check <model>\n"), 2;
    const auto model = se::AssimpModelLoader().Load(argv[1]);
    if (!model) return std::printf("cannot read %s\n", argv[1]), 2;
    std::vector<se::LeafVoxelPart> parts;
    for (const se::SubMeshData& sub : model->SubMeshes) {
        parts.push_back({&sub.Vertices, &sub.Indices});
        std::printf("part of %zu triangles: %s\n", sub.Indices.size() / 3,
                    se::LeafVoxels::Suits(se::ClusterInputOf(parts.back())) ? "leaves" : "wood");
    }
    const auto           t0    = std::chrono::steady_clock::now();
    const se::PlantBones plant = se::PlantBones::Build(parts);
    std::printf(
        "found in %.0f ms\n",
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    Check(!plant.Bones.empty(), "the plant has bones");
    if (!plant.Bones.empty()) CheckTree(plant), CheckBend(parts, plant), CheckWind(plant), CheckSwing(plant);
    std::printf("%s\n", failed ? "FAILED" : "all passed");
    return failed ? 1 : 0;
}
