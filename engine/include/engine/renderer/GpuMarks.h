#pragma once
// The GPU's time between marks set through a frame: what each named stretch of work took, as a mean
// over the frames since Reset. Read two frames late (the timestamps of the frame before last), so
// nothing waits for the GPU. Off: Mark and Frame do nothing.
#include <cstdint>
#include <string>
#include <vector>

namespace se {

class GpuMarks {
public:
    // Where the frame's first stretch starts: reads back the set of the frame before last.
    void Frame();
    // The stretch since the last mark (or Frame) is `name`'s (a literal: kept by pointer). A name
    // marked twice in a frame has both stretches.
    void Mark(const char* name);
    struct Mean {
        std::string Name;
        double      Ms     = 0.0;
        int         Frames = 0;
    };
    std::vector<Mean> Means() const;
    void              Reset();
    void              Release();
    bool              On = false;

private:
    static constexpr int kMax = 64;
    uint32_t             queries_[2][kMax + 1] = {};
    const char*          names_[2][kMax]       = {};
    int                  count_[2]             = {0, 0};
    uint32_t             frame_                = 0;
    int                  slot_                 = -1;
    std::vector<Mean>    means_;
};

}  // namespace se
