#include "engine/renderer/LateReadback.h"

#include <algorithm>
#include <cstring>

#include "engine/gfx/VkGl.h"

namespace se {

void LateReadback::Ask(GLuint buffer, size_t bytes) {
    Forget();
    arrival_ = std::make_shared<vkgl::Arrival>();
    arrival_->bytes.resize(bytes);
    if (vkgl::Active()) return vkgl::ReadLater(buffer, arrival_);
    glGenBuffers(1, &copy_);
    glBindBuffer(GL_COPY_WRITE_BUFFER, copy_);
    glBufferData(GL_COPY_WRITE_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_STREAM_READ);
    glBindBuffer(GL_COPY_READ_BUFFER, buffer);
    glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, static_cast<GLsizeiptr>(bytes));
    glBindBuffer(GL_COPY_READ_BUFFER, 0);
    glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    fence_ = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
}

bool LateReadback::Take(void* out, size_t bytes) {
    if (!arrival_) return false;
    if (fence_) {
        const GLenum state = glClientWaitSync(fence_, GL_SYNC_FLUSH_COMMANDS_BIT, 0);
        if (state != GL_ALREADY_SIGNALED && state != GL_CONDITION_SATISFIED) return false;
        glBindBuffer(GL_COPY_READ_BUFFER, copy_);
        glGetBufferSubData(GL_COPY_READ_BUFFER, 0, static_cast<GLsizeiptr>(arrival_->bytes.size()), arrival_->bytes.data());
        glBindBuffer(GL_COPY_READ_BUFFER, 0);
    } else if (!arrival_->there.load(std::memory_order_acquire)) {
        return false;
    }
    std::memcpy(out, arrival_->bytes.data(), std::min(bytes, arrival_->bytes.size()));
    Forget();
    return true;
}

void LateReadback::Forget() {
    if (fence_) glDeleteSync(fence_);
    if (copy_) glDeleteBuffers(1, &copy_);
    fence_ = nullptr;
    copy_  = 0;
    arrival_.reset();
}

}  // namespace se
