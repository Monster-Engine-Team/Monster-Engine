#include "engine/lightbake/Aside.h"

#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#endif

namespace se::bake {
namespace {

thread_local const std::atomic<bool>* current = nullptr;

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

Aside::Aside(const std::atomic<bool>& stop) : before_(current), priority_(Priority()) {
    Join(&stop);
}
Aside::~Aside() {
    current = before_;
    SetPriority(priority_);
}
const std::atomic<bool>* Aside::Current() {
    return current;
}
void Aside::Join(const std::atomic<bool>* stop) {
    current = stop;
    if (stop) SetPriority(kBehind);
}
void Aside::Check() {
    if (current && *current) throw std::runtime_error("stopped");
}

}  // namespace se::bake
