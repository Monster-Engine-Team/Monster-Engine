// What stands in for Tracer.cpp and Solve.cpp in a build without the Vulkan SDK. Nothing gets past the
// first line of each: the rest is there to link.
#include <stdexcept>

#include "engine/lightbake/Solve.h"
#include "engine/lightbake/Tracer.h"

namespace se::bake {
namespace {

[[noreturn]] void Missing() {
    throw std::runtime_error("The light bake needs a build with the Vulkan SDK");
}

}  // namespace

struct Tracer::Data {};

Tracer::Tracer(const Scene&, bool) {
    Missing();
}
Tracer::~Tracer() = default;
std::vector<Traced> Tracer::Trace(std::span<const Place>, std::span<const Range>, const TraceAsk&) {
    Missing();
}
void Tracer::Recall(const Scene&, const KnownLight&) {
    Missing();
}
std::vector<Share> Tracer::Shares(std::span<const Place>, std::span<const Range>, int, uint32_t, uint32_t) {
    Missing();
}
std::vector<Nearness> Tracer::Near(std::span<const Place>, uint32_t, uint32_t) {
    Missing();
}
std::vector<Place> Tracer::Look(const Camera&, std::vector<uint8_t>&) {
    Missing();
}
std::vector<Meeting> Tracer::Around(const glm::vec3&, int, int) {
    Missing();
}
Sight Tracer::See(std::span<const glm::vec3>, int, float, bool) {
    Missing();
}
Tracer::Spent Tracer::Spending() const {
    Missing();
}
int Tracer::Complaints() const {
    Missing();
}

SolveReport Solve(LeastSquares&, int, float, int) {
    Missing();
}

}  // namespace se::bake
