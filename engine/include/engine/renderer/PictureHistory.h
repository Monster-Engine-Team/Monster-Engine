#pragma once
// The last frame's picture before the lens, with smaller copies of itself (a rough surface mirrors a blur of it), and how the
// world was seen then: for the reflections of what is on the screen, the probes' rays and the bounce.
#include <cstdint>

#include <glm.hpp>

namespace se {

class PictureHistory {
   public:
    static constexpr int kLevels = 6;

    PictureHistory() = default;
    ~PictureHistory() { Release(); }
    PictureHistory(const PictureHistory&)            = delete;
    PictureHistory& operator=(const PictureHistory&) = delete;

    struct Seen {
        glm::mat4 ViewProj{1.0f};
        float     PreExposure = 1.0f;  // what the picture was drawn at
    };
    // Lend: a picture with room for its levels that its owner leaves alone until the next one. Copy: one that is drawn over.
    void Lend(uint32_t picture, const Seen& seen);
    void Copy(uint32_t picture, int width, int height, int format, const Seen& seen);
    void Reset() { valid_ = false, lent_ = 0; }

    // For the passes over the picture, which read it whole: its smaller copies out of the way, and back.
    void ShowLevels(bool shown) const;

    bool             Valid() const { return valid_ && Texture() != 0; }
    uint32_t         Texture() const { return lent_ ? lent_ : own_; }
    const glm::mat4& ViewProj() const { return seen_.ViewProj; }
    float            PreExposure() const { return seen_.PreExposure; }

   private:
    void Release();
    void Finish(const Seen& seen);

    uint32_t own_ = 0, lent_ = 0;
    int      width_ = 0, height_ = 0, format_ = 0;
    bool     valid_ = false;
    Seen     seen_;
};

}  // namespace se
