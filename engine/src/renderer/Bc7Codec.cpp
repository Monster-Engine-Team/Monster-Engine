#include "Bc7Codec.h"

#include <bc7decomp.h>
#include <bc7enc.h>

#include <cstring>

namespace se {

namespace {

bc7enc_compress_block_params MakeParams() {
    bc7enc_compress_block_init();
    bc7enc_compress_block_params params;
    bc7enc_compress_block_params_init(&params);
    // Every channel weighs the same: the maps are not only colours (normals, roughness, a height in the alpha).
    bc7enc_compress_block_params_init_linear_weights(&params);
    return params;
}

}  // namespace

void EncodeBc7(const uint8_t* rgba, uint8_t* out) {
    static const bc7enc_compress_block_params params = MakeParams();
    bc7enc_compress_block(out, rgba, &params);
}

bool DecodeBc7(const uint8_t* in, uint8_t* rgba) {
    bc7decomp::color_rgba texels[16];
    if (!bc7decomp::unpack_bc7(in, texels)) return false;
    std::memcpy(rgba, texels, sizeof texels);
    return true;
}

}  // namespace se
