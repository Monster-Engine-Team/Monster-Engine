#include "engine/renderer/GpuMarks.h"

#include <glad/glad.h>

#include <algorithm>
#include <cstring>
#include <numeric>

#include "engine/gfx/Overdraw.h"
#include "engine/gfx/VkGl.h"
#include "engine/perf/FrameLog.h"

#include <cstdlib>
namespace se {
std::atomic<int> gJoinFrame{1};
std::FILE* JoinFile() {
    static std::FILE* file = std::getenv("SE_JOIN") ? std::fopen(std::getenv("SE_JOIN"), "w") : nullptr;
    return file;
}

void GpuMarks::Frame() {
    slot_ = -1;
    if (!On && !perf::FrameLog::On()) return;
    if (!queries_[0][0]) glGenQueries(kLate * (kMax + 1), &queries_[0][0]);
    const int slot = static_cast<int>(frame_ % kLate);
    const int n    = count_[slot];
    if (frame_ >= kLate && n > 0) {
        GLint ready = 0;
        glGetQueryObjectiv(queries_[slot][n], GL_QUERY_RESULT_AVAILABLE, &ready);
        GLuint64 at[kMax + 1] = {};
        if (ready) {
            const GLenum read = vkgl::Active() ? GL_QUERY_RESULT_NO_WAIT : GL_QUERY_RESULT;
            for (int i = 0; i <= n; ++i) {
                glGetQueryObjectui64v(queries_[slot][i], read, &at[i]);
                if (!at[i]) {
                    ready = 0;
                    break;
                }
            }
        }
        if (ready) {
            // (Each name once a frame: its stretches added up.)
            for (Kept& k : kept_) k.Ms[read_ % kFramesKept] = 0.0f;
            for (int i = 0; i < n; ++i) {
                const double ms = at[i + 1] > at[i] ? static_cast<double>(at[i + 1] - at[i]) * 1e-6 : 0.0;
                size_t       k  = 0;
                if (JoinFile()) std::fprintf(JoinFile(), "P,%d,%s,%.4f\n", join_[slot], names_[slot][i], ms);
                while (k < kept_.size() && kept_[k].Name != names_[slot][i]) ++k;
                if (k == kept_.size()) kept_.push_back({names_[slot][i], std::vector<float>(kFramesKept, 0.0f)});
                kept_[k].Ms[read_ % kFramesKept] += static_cast<float>(ms);
                perf::FrameLog::Get().Gpu(logged_[slot], names_[slot][i], ms);
            }
            when_[read_ % kFramesKept] = frame_ - kLate + 1;
            ++read_;
        } else {
            perf::FrameLog::Get().CountOf(logged_[slot], "", "GPU marks not ready", n);
            if (JoinFile()) std::fprintf(JoinFile(), "L,%d\n", join_[slot]);
        }
    }
    count_[slot]  = 0;
    logged_[slot] = perf::FrameLog::Get().Frame();
    join_[slot] = gJoinFrame.load();
    glQueryCounter(queries_[slot][0], GL_TIMESTAMP);
    if (perf::FrameLog::On()) vkgl::PassesBegin(logged_[slot]);
    slot_ = slot;
    ++frame_;
}

void GpuMarks::Mark(const char* name) {
    if (slot_ < 0) return;
    if (count_[slot_] >= kMax) {
        perf::FrameLog::Get().Count("GPU marks dropped", 1.0);
        return;
    }
    const int c       = count_[slot_]++;
    names_[slot_][c]  = name;
    if (perf::FrameLog::On()) vkgl::PassEnd(name);
    vkgl::OverdrawMark(name);
    glQueryCounter(queries_[slot_][c + 1], GL_TIMESTAMP);
}

std::vector<GpuMarks::Mean> GpuMarks::Means() const {
    std::vector<Mean> out;
    const int         frames = std::min(read_, kFramesKept);
    for (const Kept& k : kept_) {
        Mean m{k.Name, 0.0, 0, 0.0};
        for (int i = 0; i < frames; ++i) m.Ms += k.Ms[i] / frames, m.Frames += k.Ms[i] > 0.0f ? 1 : 0, m.Most = std::max(m.Most, static_cast<double>(k.Ms[i]));
        out.push_back(m);
    }
    return out;
}

std::vector<GpuMarks::Mean> GpuMarks::FrameAt(double share) const {
    std::vector<Mean>                  out;
    std::vector<std::pair<float, int>> whole;
    for (int i = 0; i < std::min(read_, kFramesKept); ++i) {
        whole.push_back({0.0f, i});
        for (const Kept& k : kept_) whole.back().first += k.Ms[i];
    }
    if (whole.empty()) return out;
    std::sort(whole.begin(), whole.end());
    const int at = whole[std::min(static_cast<size_t>(share * static_cast<double>(whole.size())), whole.size() - 1)].second;
    for (const Kept& k : kept_) out.push_back({k.Name, k.Ms[at], 1, k.Ms[at]});
    return out;
}

std::vector<uint32_t> GpuMarks::Slowest(const std::string& name, size_t most) const {
    std::vector<uint32_t> out;
    const auto            k = std::find_if(kept_.begin(), kept_.end(), [&](const Kept& a) { return a.Name == name; });
    if (k == kept_.end()) return out;
    std::vector<int> order(static_cast<size_t>(std::min(read_, kFramesKept)));
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](int a, int b) { return k->Ms[a] > k->Ms[b]; });
    for (size_t i = 0; i < std::min(most, order.size()); ++i) out.push_back(when_[order[i]]);
    return out;
}

double GpuMarks::Took(const std::string& name, uint32_t frame) const {
    for (const Kept& k : kept_)
        for (int i = 0; i < std::min(read_, kFramesKept) && k.Name == name; ++i)
            if (when_[i] == frame) return k.Ms[i];
    return 0.0;
}

void GpuMarks::Reset() { kept_.clear(), read_ = 0; }

void GpuMarks::Release() {
    if (queries_[0][0]) glDeleteQueries(kLate * (kMax + 1), &queries_[0][0]);
    std::memset(queries_, 0, sizeof queries_);
    std::memset(count_, 0, sizeof count_);
    frame_ = 0, slot_ = -1;
}

}  // namespace se
