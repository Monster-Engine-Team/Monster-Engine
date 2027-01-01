#include "engine/lightbake/Aside.h"

#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#endif

namespace se::bake {
namespace {

thread_local const std::atomic<bool>* current = nullptr;
thread_local BakeProgress* progress = nullptr;

int Priority() {
#ifdef _WIN32
    return GetThreadPriority(GetCurrentThread());
#else
    return 0;
#endif
}
void SetPriority([[maybe_unused]] int priority) {
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), priority);
#endif
}
#ifdef _WIN32
constexpr int kBehind = THREAD_PRIORITY_LOWEST;
#else
constexpr int kBehind = 0;
#endif

}  // namespace

Aside::Aside(const std::atomic<bool>& stop, BakeProgress* report) : before_(current), previousProgress_(progress), priority_(Priority()) {
    progress = report;
    Join(&stop);
}
Aside::~Aside() {
    current = before_;
    progress = previousProgress_;
    SetPriority(priority_);
}
const std::atomic<bool>* Aside::Current() {
    return current;
}
void Aside::Join(const std::atomic<bool>* stop) {
    current = stop;
    if (stop) SetPriority(kBehind);
}
void Aside::Stage(const char* name, size_t step, size_t steps) {
    if (!progress) return;
    const std::lock_guard lock(progress->mutex_);
    auto& state = progress->state_;
    state = {};
    state.stage = name;
    state.step = step;
    state.steps = steps;
}

void Aside::Task(const char* name) {
    if (!progress) return;
    const std::lock_guard lock(progress->mutex_);
    auto& state = progress->state_;
    state.task = name;
    state.done = state.total = state.batch = 0;
}

void Aside::Work(uint64_t done, uint64_t total) {
    if (!progress) return;
    const std::lock_guard lock(progress->mutex_);
    auto& state = progress->state_;
    if (!done) {
        state.since = std::chrono::steady_clock::now();
        ++state.batch;
    }
    state.done = done;
    state.total = total;
}

void Aside::Check() {
    if (current && *current) throw std::runtime_error("stopped");
}

}  // namespace se::bake
