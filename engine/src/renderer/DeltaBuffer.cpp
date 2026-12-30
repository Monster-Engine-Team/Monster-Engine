#include "engine/renderer/DeltaBuffer.h"

#include <algorithm>
#include <cstring>

#include <glad/glad.h>

#include "engine/core/Parallel.h"

namespace se {

DeltaBuffer::~DeltaBuffer() {
    if (id_) glDeleteBuffers(1, &id_);
}

bool DeltaBuffer::Send(const void* data, size_t bytes, Same same) {
    const auto* from = static_cast<const uint8_t*>(data);
    const bool  made = !id_ || bytes > room_;
    if (!id_) glGenBuffers(1, &id_);
    if (made) {
        room_ = std::max<size_t>(bytes + bytes / 4, 256);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, id_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(room_), nullptr, GL_STATIC_DRAW);  // (in the card's own memory: a dynamic one is read from the computer's)
        held_.clear();
    }
    const size_t had = held_.size(), pieces = (bytes + kPiece - 1) / kPiece;
    held_.resize(bytes);
    differs_.assign(pieces, 0);
    constexpr size_t kPiecesARun = 8;
    ForRuns(pieces, kPiecesARun, [&](size_t first, size_t last) {
        for (size_t p = first; p < last; ++p) {
            const size_t at = p * kPiece, size = std::min(kPiece, bytes - at);
            if (at + size <= had && (same.row ? at % same.row : at) + size <= same.first) continue;
            if (at + size <= had && std::memcmp(&held_[at], from + at, size) == 0) continue;
            std::memcpy(&held_[at], from + at, size);
            differs_[p] = 1;
        }
    });
    bool sent = made || had != bytes;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, id_);
    for (size_t p = 0; p < pieces; ++p) {
        if (!differs_[p]) continue;
        size_t end = p + 1;
        while (end < pieces && differs_[end]) ++end;
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, static_cast<GLintptr>(p * kPiece), static_cast<GLsizeiptr>(std::min(end * kPiece, bytes) - p * kPiece), from + p * kPiece);
        p = end, sent = true;
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    return sent;
}

}  // namespace se
