#pragma once
/**
 * LateReadback - A buffer's contents brought back from the GPU without waiting for it: asked for now, there some frames later.
 */
#include <cstddef>
#include <glad/glad.h>
#include <memory>

namespace se {

namespace vkgl {
struct Arrival;
}

class LateReadback {
   public:
    LateReadback() = default;
    ~LateReadback() { Forget(); }
    LateReadback(const LateReadback&)            = delete;
    LateReadback& operator=(const LateReadback&) = delete;

    // The buffer as the commands given so far leave it. Asked again before it came: the first is dropped.
    void Ask(GLuint buffer, size_t bytes);
    bool Waiting() const { return arrival_ != nullptr; }
    // True once, when it is there: `out` holds it. Never waits.
    bool Take(void* out, size_t bytes);
    void Forget();

   private:
    std::shared_ptr<vkgl::Arrival> arrival_;
    GLuint                         copy_  = 0;  // OpenGL alone: what the GPU copies into, and the fence after it
    GLsync                         fence_ = nullptr;
};

}  // namespace se
