#pragma once
/**
 * DeltaBuffer.h - A storage buffer filled anew every frame with what is mostly the same: what it holds is kept here
 * too, and only the pieces that differ are sent.
 */
#include <cstddef>
#include <cstdint>
#include <vector>

namespace se {

class DeltaBuffer {
   public:
    static constexpr size_t kPiece = 65536;  // bytes compared and sent at once
    DeltaBuffer() = default;
    ~DeltaBuffer();
    DeltaBuffer(const DeltaBuffer&)            = delete;
    DeltaBuffer& operator=(const DeltaBuffer&) = delete;

    // What is known to be as it was sent the last time, not compared: the first bytes of every `row` (0: of the whole).
    struct Same {
        size_t first = 0, row = 0;
    };
    // Holds these bytes from here on. False: it did already.
    bool     Send(const void* data, size_t bytes, Same same = {});
    uint32_t Id() const { return id_; }  // 0 before the first Send

   private:
    uint32_t             id_   = 0;
    size_t               room_ = 0;
    std::vector<uint8_t> held_, differs_;  // (the second: a piece each)
};

}  // namespace se
