#include "Bc7Codec.h"

#include <bc7decomp.h>
#include <bc7enc.h>

#include <cstring>

namespace se {

namespace {

bc7enc_compress_block_params MakeParams(bool best) {
    bc7enc_compress_block_init();
    bc7enc_compress_block_params params;
    bc7enc_compress_block_params_init(&params);
    // Every channel weighs the same: the maps are not only colours (normals, roughness, a height in the alpha).
    bc7enc_compress_block_params_init_linear_weights(&params);
    if (best) params.m_uber_level = BC7ENC_MAX_UBER_LEVEL, params.m_mode17_partition_estimation_filterbank = false;
    return params;
}

}  // namespace

void EncodeBc7(const uint8_t* rgba, uint8_t* out, bool best) {
    static const bc7enc_compress_block_params quick = MakeParams(false), slow = MakeParams(true);
    bc7enc_compress_block(out, rgba, best ? &slow : &quick);
}

bool DecodeBc7(const uint8_t* in, uint8_t* rgba) {
    bc7decomp::color_rgba texels[16];
    if (!bc7decomp::unpack_bc7(in, texels)) return false;
    std::memcpy(rgba, texels, sizeof texels);
    return true;
}

}  // namespace se
