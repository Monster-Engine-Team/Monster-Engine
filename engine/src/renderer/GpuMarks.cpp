#include "engine/renderer/GpuMarks.h"

#include <glad/glad.h>

#include <cstring>

namespace se {

void GpuMarks::Frame() {
    slot_ = -1;
    if (!On) return;
    if (!queries_[0][0]) glGenQueries(2 * (kMax + 1), &queries_[0][0]);
    const int slot = static_cast<int>(frame_ & 1u);
    const int n    = count_[slot];
    if (frame_ >= 2 && n > 0) {
        GLint ready = 0;
        glGetQueryObjectiv(queries_[slot][n], GL_QUERY_RESULT_AVAILABLE, &ready);
        if (ready) {
            GLuint64 at[kMax + 1] = {};
            for (int i = 0; i <= n; ++i) glGetQueryObjectui64v(queries_[slot][i], GL_QUERY_RESULT, &at[i]);
            // (Each name once a frame: its stretches added up.)
            std::vector<int> seen;
            for (int i = 0; i < n; ++i) {
                const double ms = at[i + 1] > at[i] ? static_cast<double>(at[i + 1] - at[i]) * 1e-6 : 0.0;
                size_t       k  = 0;
                while (k < means_.size() && means_[k].Name != names_[slot][i]) ++k;
                if (k == means_.size()) means_.push_back({names_[slot][i], 0.0, 0});
                means_[k].Ms += ms;
                bool first = true;
                for (int s : seen) first = first && s != static_cast<int>(k);
                if (first) ++means_[k].Frames, seen.push_back(static_cast<int>(k));
            }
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
    std::vector<Mean> out = means_;
    for (Mean& m : out) m.Ms = m.Frames > 0 ? m.Ms / m.Frames : 0.0;
    return out;
}

void GpuMarks::Reset() { means_.clear(); }

void GpuMarks::Release() {
    if (queries_[0][0]) glDeleteQueries(2 * (kMax + 1), &queries_[0][0]);
    std::memset(queries_, 0, sizeof queries_);
    count_[0] = count_[1] = 0;
    frame_ = 0, slot_ = -1;
}

}  // namespace se
