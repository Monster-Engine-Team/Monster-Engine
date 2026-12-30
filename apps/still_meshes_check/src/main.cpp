// still_meshes_check: what stands still goes into the voxels once it has for kStill frames, and stays there while its level
// of detail or its turn among the copies changes; what moves leaves them, and one as big as a door is a box to the rays.
#include <algorithm>
#include <cstdio>
#include <vector>

#include <gtc/matrix_transform.hpp>

#include "engine/renderer/gi/StillMeshes.h"

namespace {

using se::gi::StillMeshes;

int failed = 0;

void Check(bool good, const char* what) {
    std::printf("%s %s\n", good ? "ok  " : "FAIL", what);
    failed += good ? 0 : 1;
}

struct Copy {
    const StillMeshes::Shape* shape;
    glm::mat4                 world;
    StillMeshes::Look         look{};
};

glm::mat4 At(float x, float y = 0.0f) { return glm::translate(glm::mat4(1.0f), glm::vec3(x, y, 0.0f)); }

StillMeshes::Shape Box(const void* of, const glm::vec3& half) {
    StillMeshes::Shape s;
    s.Of = of, s.Bounded = true, s.Lo = -half, s.Hi = half;
    return s;
}

void Frame(StillMeshes& still, const std::vector<Copy>& copies, int times = 1) {
    std::vector<se::gi::VoxelLighting::Mover> none;
    for (; times > 0; --times) {
        still.Begin(glm::vec3(0.0f), none);
        for (const Copy& c : copies) still.Add(*c.shape, c.look, c.world, glm::vec4(0.0f, 0.0f, 0.0f, -1.0f));
        still.End();
    }
}

const int                name[3] = {};
const StillMeshes::Shape crate = Box(&name[0], glm::vec3(0.5f)), coarser = Box(&name[1], glm::vec3(0.5f)), door = Box(&name[2], {0.5f, 1.0f, 0.02f});

// A scene of one far crate, seen for a while: what comes after is judged as it comes.
StillMeshes Running(std::vector<Copy>& copies) {
    StillMeshes still;
    copies = {{&crate, At(-20.0f)}};
    Frame(still, copies, 2);
    return still;
}

void ComesToRest() {
    std::vector<Copy> copies;
    StillMeshes       still = Running(copies);
    Check(still.Meshes().size() == 1, "what stood in a scene's first frame is still in its second");
    copies.push_back({&crate, At(5.0f)});
    Frame(still, copies, StillMeshes::kStill);
    Check(still.Meshes().size() == 1, "one that came is not still before its time");
    Frame(still, copies);
    Check(still.Meshes().size() == 2, "... and is after it");
}

void KeepsItsPlace() {
    std::vector<Copy> copies;
    StillMeshes       still = Running(copies);
    copies.push_back({&crate, At(5.0f)});
    Frame(still, copies, StillMeshes::kStill + 1);
    const uint64_t before = still.Signature();
    Frame(still, {{&coarser, copies[0].world}, copies[1]});
    Check(still.Meshes().size() == 2 && still.Signature() == before, "another level of detail at the same place changes nothing");
    Frame(still, {copies[1], copies[0]});
    Check(still.Meshes().size() == 2 && still.Signature() == before && still.Movers().empty(), "nor does another order of the copies");
    Frame(still, {copies[0], copies[1], {&coarser, copies[1].world}});
    Check(still.Signature() == before, "nor two levels drawn at one place while they hand over");
    copies[1].look.Glow = glm::vec3(1.0f);
    Frame(still, copies);
    Check(still.Signature() != before, "a glow that changes does");
}

void Moves() {
    std::vector<Copy> copies;
    StillMeshes       still = Running(copies);
    copies.push_back({&crate, At(5.0f)});
    Frame(still, copies, StillMeshes::kStill + 1);
    copies[1].world = At(5.1f);
    Frame(still, copies);
    Check(still.Meshes().size() == 1 && still.Movers().size() == 1 && still.Movers()[0].Moved, "one that moves leaves the voxels and is a box");
    Frame(still, copies, StillMeshes::kRest - 1);
    Check(still.Movers().size() == 1 && !still.Movers()[0].Moved, "a box still while it rests");
    Frame(still, copies, 2);
    Check(still.Meshes().size() == 2 && still.Movers().empty(), "back in the voxels after that");
}

void ThinOnesStayBoxes() {
    std::vector<Copy> copies;
    StillMeshes       still = Running(copies);
    for (size_t i = 0; i < se::gi::VoxelLighting::kMaxMovers; ++i) copies.push_back({&door, At(static_cast<float>(i) * 0.5f)});
    Frame(still, copies, StillMeshes::kStill + 1);
    for (size_t i = 1; i < copies.size(); ++i) copies[i].world[3].y = 0.1f;
    Frame(still, copies);
    const auto all = still.Movers().size();
    Check(all == se::gi::VoxelLighting::kMaxMovers, "every door that moved is a box");
    Check(std::is_sorted(still.Movers().begin(), still.Movers().end(), [](const auto& a, const auto& b) { return a.Box[3].x < b.Box[3].x; }), "the nearest first");
    Frame(still, copies, StillMeshes::kRest + 2);
    Check(still.Movers().size() == all - 2, "at rest they stay so, but for the two furthest, whose places are kept free");
}

}  // namespace

int main() {
    ComesToRest();
    KeepsItsPlace();
    Moves();
    ThinOnesStayBoxes();
    std::printf("%d failed\n", failed);
    return failed ? 1 : 0;
}
