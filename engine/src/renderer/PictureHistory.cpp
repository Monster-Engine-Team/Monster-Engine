#include "engine/renderer/PictureHistory.h"

#include <glad/glad.h>

namespace se {

void PictureHistory::Release() {
    if (own_) glDeleteTextures(1, &own_);
    own_ = 0, width_ = height_ = format_ = 0;
}

void PictureHistory::Finish(const Seen& seen) {
    glBindTexture(GL_TEXTURE_2D, Texture());
    glGenerateMipmap(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0);
    seen_ = seen, valid_ = true;
}

void PictureHistory::Lend(uint32_t picture, const Seen& seen) {
    Release();
    lent_ = picture;
    Finish(seen);
}

void PictureHistory::Copy(uint32_t picture, int width, int height, int format, const Seen& seen) {
    lent_ = 0;
    if (width <= 0 || height <= 0) return;
    if (!own_ || width != width_ || height != height_ || format != format_) {
        Release();
        glGenTextures(1, &own_);
        glBindTexture(GL_TEXTURE_2D, own_);
        glTexStorage2D(GL_TEXTURE_2D, kLevels, static_cast<GLenum>(format), width, height);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, kLevels - 1);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        width_ = width, height_ = height, format_ = format;
    }
    glCopyImageSubData(picture, GL_TEXTURE_2D, 0, 0, 0, 0, own_, GL_TEXTURE_2D, 0, 0, 0, 0, width, height, 1);
    Finish(seen);
}

void PictureHistory::ShowLevels(bool shown) const {
    if (!lent_) return;
    glBindTexture(GL_TEXTURE_2D, lent_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, shown ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, 0);
}

}  // namespace se
