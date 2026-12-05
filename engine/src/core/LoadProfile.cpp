#include "engine/core/LoadProfile.h"

#include <algorithm>
#include <map>
#include <mutex>

namespace se {

namespace {

struct Totals {
    std::mutex                                      lock;
    std::map<std::string, std::pair<double, int>> stages;
};

Totals& All() {
    static Totals t;
    return t;
}

}  // namespace

void LoadProfile::Add(const char* stage, double ms) {
    Totals&                     t = All();
    std::lock_guard<std::mutex> g(t.lock);
    auto&                       s = t.stages[stage ? stage : "?"];
    s.first += ms;
    ++s.second;
}

double LoadProfile::Total(const char* stage) {
    Totals&                     t = All();
    std::lock_guard<std::mutex> g(t.lock);
    auto                        it = t.stages.find(stage);
    return it == t.stages.end() ? 0.0 : it->second.first;
}

int LoadProfile::Count(const char* stage) {
    Totals&                     t = All();
    std::lock_guard<std::mutex> g(t.lock);
    auto                        it = t.stages.find(stage);
    return it == t.stages.end() ? 0 : it->second.second;
}

std::vector<LoadProfile::Stage> LoadProfile::Stages() {
    std::vector<Stage> out;
    {
        Totals&                     t = All();
        std::lock_guard<std::mutex> g(t.lock);
        for (const auto& [name, s] : t.stages) out.push_back({name, s.first, s.second});
    }
    std::sort(out.begin(), out.end(), [](const Stage& a, const Stage& b) { return a.ms > b.ms; });
    return out;
}

void LoadProfile::Report(std::FILE* out, const char* prefix) {
    for (const Stage& s : Stages()) std::fprintf(out, "%s %-34s %9.1f ms %5dx\n", prefix, s.name.c_str(), s.ms, s.count);
    std::fflush(out);
    Reset();
}

void LoadProfile::Reset() {
    Totals&                     t = All();
    std::lock_guard<std::mutex> g(t.lock);
    t.stages.clear();
}

}  // namespace se
