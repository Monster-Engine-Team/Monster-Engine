#pragma once
// Where each thing drawn was last frame, for things that are submitted anew every frame and have no
// name of their own (SceneRenderer's submissions, the skinned meshes, the clusters' copies). A thing
// is its mesh (Key) and its transform: the same mesh at the same transform last frame stood still;
// what is left of a mesh's copies goes with the nearest of what was left of them then, if that is
// no further than kReach (a car at 60 m/s and 30 frames a second goes 2 m). Further off, it is new or
// was put somewhere else: not known.
#include <cstddef>
#include <cstdint>
#include <vector>

#include <glm.hpp>

namespace se {

class MotionTracker {
   public:
    static constexpr float kReach = 2.0f;
    void Begin(size_t things = 0);  // a frame's list starts, of so many things to be Set; the one before it becomes the last frame's
    void Set(size_t i, uint64_t key, const glm::mat4& world, uint32_t tag) { now_[i] = {key, world, tag}; }  // (from any thread)
    void Add(uint64_t key, const glm::mat4& world, uint32_t tag = 0);
    void Match();  // once all are added
    // After Match, of the i-th thing added: which of the last frame's it was (-1: not known), and
    // whether its transform is another now.
    int  Was(size_t i) const { return was_[i]; }
    bool Moved(size_t i) const { return was_[i] >= 0 && moved_[i] != 0; }
    uint32_t StoodFor(size_t i) const { return now_[i].Stood; }  // frames in a row it has been where it was the frame before
    size_t           MovedCount() const { return movedCount_; }
    const glm::mat4& LastWorld(int last) const { return last_[static_cast<size_t>(last)].World; }
    uint32_t         LastTag(int last) const { return last_[static_cast<size_t>(last)].Tag; }

   private:
    struct Thing {
        uint64_t  Key = 0;
        glm::mat4 World{1.0f};
        uint32_t  Tag = 0, Stood = 0;
    };
    std::vector<Thing>   now_, last_;
    std::vector<int>     was_;
    std::vector<uint8_t> moved_, taken_;
    size_t               movedCount_ = 0;
};

}  // namespace se
