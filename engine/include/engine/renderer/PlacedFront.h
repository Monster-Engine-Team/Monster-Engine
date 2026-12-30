#pragma once
/**
 * PlacedFront.h - The blocks of still things a frame begins with (ClusterRenderer::PlaceAgain). While they come in the
 * order of the frame before, what they put in the lists is there already: nothing is copied, compared or counted again.
 */
#include <cstddef>
#include <cstdint>
#include <vector>

namespace se {

class PlacedFront {
   public:
    struct End {  // how long the lists are after a block
        uint64_t serial = 0;
        size_t   copies = 0, swayed = 0, plants = 0, bones = 0;
    };
    void Begin() { open_ = !ends_.empty(), at_ = 0; }  // a new frame
    bool Open() const { return open_; }                // the lists hold the last frame's still, longer than what was placed
    bool Next(uint64_t serial) {                       // true: this block is the one that came next in the last frame
        if (!open_ || at_ == ends_.size() || ends_[at_].serial != serial) return false;
        ++at_;
        return true;
    }
    void Close() { ends_.resize(at_), open_ = false; }  // another thing comes: the lists end where Last says
    End  Last() const { return at_ > 0 ? ends_[at_ - 1] : End{}; }
    void Add(size_t from, const End& end) {  // a block placed from copy `from` on; one with other things before it is not of the front
        if (from == Last().copies) ends_.push_back(end), ++at_;
    }

   private:
    std::vector<End> ends_;
    size_t           at_   = 0;
    bool             open_ = false;
};

// Of the front copies, those that were there for some frames in a row.
class SettledFront {
   public:
    explicit SettledFront(uint32_t frames) : frames_(frames) {}
    size_t Next(size_t same) {
        if (least_ > same) least_ = same;
        if (++age_ > frames_) settled_ = least_, least_ = same, age_ = 0;
        if (settled_ > same) settled_ = same;
        return settled_;
    }

   private:
    uint32_t frames_, age_ = 0;
    size_t   least_ = 0, settled_ = 0;
};

}  // namespace se
