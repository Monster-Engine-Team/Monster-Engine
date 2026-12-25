#include "engine/renderer/GpuMarks.h"

#include <glad/glad.h>

#include <algorithm>
#include <cstring>

namespace se {

void GpuMarks::Frame() {
    slot_ = -1;
    if (!On) return;
    if (!queries_[0][0]) glGenQueries(kLate * (kMax + 1), &queries_[0][0]);
    const int slot = static_cast<int>(frame_ % kLate);
    const int n    = count_[slot];
    if (frame_ >= kLate && n > 0) {
        GLint ready = 0;
        glGetQueryObjectiv(queries_[slot][n], GL_QUERY_RESULT_AVAILABLE, &ready);
        if (ready) {
            GLuint64 at[kMax + 1] = {};
            for (int i = 0; i <= n; ++i) glGetQueryObjectui64v(queries_[slot][i], GL_QUERY_RESULT, &at[i]);
            // (Each name once a frame: its stretches added up.)
            for (Kept& k : kept_) k.Ms[read_ % kFramesKept] = 0.0f;
            for (int i = 0; i < n; ++i) {
                const double ms = at[i + 1] > at[i] ? static_cast<double>(at[i + 1] - at[i]) * 1e-6 : 0.0;
                size_t       k  = 0;
                while (k < kept_.size() && kept_[k].Name != names_[slot][i]) ++k;
                if (k == kept_.size()) kept_.push_back({names_[slot][i], std::vector<float>(kFramesKept, 0.0f)});
                kept_[k].Ms[read_ % kFramesKept] += static_cast<float>(ms);
            }
            ++read_;
        }
    }
    count_[slot] = 0;
    glQueryCounter(queries_[slot][0], GL_TIMESTAMP);
    slot_ = slot;
    ++frame_;
}

void GpuMarks::Mark(const char* name) {
    if (!On || slot_ < 0 || count_[slot_] >= kMax) return;
    const int c       = count_[slot_]++;
    names_[slot_][c]  = name;
    glQueryCounter(queries_[slot_][c + 1], GL_TIMESTAMP);
}

std::vector<GpuMarks::Mean> GpuMarks::Means() const {
    std::vector<Mean> out;
    const int         frames = std::min(read_, kFramesKept);
    for (const Kept& k : kept_) {
        Mean m{k.Name, 0.0, 0};
        for (int i = 0; i < frames; ++i) m.Ms += k.Ms[i] / frames, m.Frames += k.Ms[i] > 0.0f ? 1 : 0;
        out.push_back(m);
    }
    return out;
}

void GpuMarks::Reset() { kept_.clear(), read_ = 0; }

void GpuMarks::Release() {
    if (queries_[0][0]) glDeleteQueries(kLate * (kMax + 1), &queries_[0][0]);
    std::memset(queries_, 0, sizeof queries_);
    std::memset(count_, 0, sizeof count_);
    frame_ = 0, slot_ = -1;
}

}  // namespace se
