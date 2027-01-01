#pragma once
// The GPU's time between marks set through a frame: what each named stretch of work took, as a mean
// over the last kFramesKept frames. Read four frames late (two in flight, the GL calls'
// own thread a frame behind, and one more for a slow frame), so nothing waits for the GPU. Off: Mark and Frame do nothing.
#include <cstdint>
#include <string>
#include <vector>

#include <atomic>
#include <cstdio>
namespace se {
extern std::atomic<int> gJoinFrame;
std::FILE* JoinFile();

class GpuMarks {
public:
    // Where the frame's first stretch starts: reads back the set of four frames ago.
    void Frame();
    // The stretch since the last mark (or Frame) is `name`'s (a literal: kept by pointer). A name
    // marked twice in a frame has both stretches.
    void Mark(const char* name);
    struct Mean {
        std::string Name;
        double      Ms     = 0.0;
        int         Frames = 0;    // that had it
        double      Most   = 0.0;  // in one frame
    };
    // Each name's time a frame, over every frame kept (one that ran in a few of them alone weighs what it cost, not
    // what it costs when it runs). Not since the start: a level's first fill took 400 ms, and that spread over the run.
    std::vector<Mean> Means() const;
    // What each name took in one frame: the one slower than this share of those kept (0.99: a frame in a hundred is worse).
    std::vector<Mean> FrameAt(double share) const;
    // The frames, numbered from 1 since the marks went on, in which one name took the longest; and what a name took in one.
    std::vector<uint32_t> Slowest(const std::string& name, size_t most) const;
    double                Took(const std::string& name, uint32_t frame) const;
    void              Reset();
    void              Release();
    bool              On = false;

private:
    static constexpr int kMax = 512, kLate = 4;  // (a mark a lamp's shadow map: 96 were not enough)
    uint32_t             queries_[kLate][kMax + 1] = {};
    const char*          names_[kLate][kMax]       = {};
    int                  join_[kLate] = {};
    int                  count_[kLate]         = {};
    uint32_t             logged_[kLate]        = {};  // the frame log's number of that frame
    uint32_t             frame_                = 0;
    int                  slot_                 = -1;
    int                  read_                 = 0;  // frames read since Reset
    static constexpr int kFramesKept = 256;
    uint32_t             when_[kFramesKept] = {};  // the frame each of the ring is
    struct Kept {
        std::string        Name;
        std::vector<float> Ms;  // a frame each, in a ring
    };
    std::vector<Kept> kept_;
};

}  // namespace se
