#pragma once
// One BC7 block each way: the only place that knows which encoder is used (BlockTexture.h is what others call).
#include <cstdint>

namespace se {

// `rgba`: 16 texels, row by row. `out`: 16 bytes.
void EncodeBc7(const uint8_t* rgba, uint8_t* out, bool best);
// False: a block in no mode this reads (its texels left as they were).
bool DecodeBc7(const uint8_t* in, uint8_t* rgba);

}  // namespace se
