// occlusion_late_check - OcclusionCuller with queries whose answers come some frames late, as a GPU's do:
// it never waits for one, and takes an object as seen until an answer says otherwise.
#include <cstdio>
#include <memory>
#include <vector>

#include "engine/renderer/OcclusionCuller.h"

namespace {

constexpr int      kLate   = 3;  // frames until a query's answer can be read
constexpr uint32_t kObject = 7;

int      frame = 0, begun = 0, waited = 0;
uint32_t samples = 0;  // what a query begun now will answer
int      failed = 0;

void Check(bool ok, const char* what) {
    if (!ok) ++failed;
    std::printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
}

class LateQuery : public se::IOcclusionQuery {
   public:
    void Begin() override { ++begun, answer_ = samples, ended_ = frame; }
    void End() override {}
    bool IsResultAvailable() const override { return frame >= ended_ + kLate; }
    uint32_t GetResult() const override { return IsResultAvailable() ? answer_ : 0; }
    uint32_t GetResultBlocking() const override { return ++waited, answer_; }
    bool     WasVisible() const override { return GetResult() > 0; }
    uint32_t GetHandle() const override { return 0; }

   private:
    uint32_t answer_ = 0;
    int      ended_  = 0;
};

class LatePool : public se::OcclusionQueryPool {
   public:
    std::shared_ptr<se::IOcclusionQuery> Acquire() override { return ++active_, std::make_shared<LateQuery>(); }
    void     Release(std::shared_ptr<se::IOcclusionQuery>) override { --active_; }
    void     ReleaseAll() override { active_ = 0; }
    uint32_t GetPoolSize() const override { return 0; }
    uint32_t GetActiveCount() const override { return active_; }

   private:
    uint32_t active_ = 0;
};

// One frame as SceneRenderer runs it. Returns whether the object is drawn in it.
bool Frame(se::OcclusionCuller& culler, bool asked, uint32_t passing) {
    samples = passing;
    culler.BeginFrame();
    if (asked) {
        culler.BeginQuery(kObject);
        culler.RenderBoundingBox(glm::vec3(0.0f), glm::vec3(1.0f));
        culler.EndQuery();
    }
    culler.CollectResults();
    const bool drawn = culler.WasVisibleLastFrame(kObject);
    ++frame;
    return drawn;
}

}  // namespace

int main() {
    se::OcclusionCuller culler;
    culler.UsePool(std::make_unique<LatePool>());

    bool seen = true;
    for (int i = 0; i < kLate; ++i) seen = seen && Frame(culler, true, 0);
    Check(seen, "an object is drawn until an answer says it is hidden");
    Check(begun == kLate, "its box is tested in every frame");
    Check(!Frame(culler, true, 0), "hidden once the answer of the first frame is read");

    int shows = 0;
    while (shows < 3 * kLate && !Frame(culler, true, 1)) ++shows;
    Check(shows <= kLate, "one that comes out is drawn again as many frames late as an answer takes");

    while (Frame(culler, true, 0)) {}
    Frame(culler, false, 0);
    Check(Frame(culler, false, 0), "one not asked about for a frame is taken as seen");
    Check(Frame(culler, true, 0), "and stays so when it is asked about again, until its new answer");

    Check(waited == 0, "no answer was waited for");
    std::printf("%s\n", failed ? "FAILED" : "all passed");
    return failed ? 1 : 0;
}
