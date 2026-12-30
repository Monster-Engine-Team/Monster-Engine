#pragma once
/**
 * DdsPicture - a .dds file's block-compressed levels (BC1 to BC5, BC7), rows bottom first as GL reads them.
 */
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace se {

// What a .dds file holds, from its header.
struct DdsInfo {
    int      width = 0, height = 0, levels = 1, channels = 0;
    uint32_t format = 0;  // GL's compressed format
    int      kind   = 0;  // 1 BC1, 2 BC2, 3 BC3, 4 BC4, 5 BC5, 7 BC7
    int      block  = 0;  // bytes of a 4x4 block
    size_t   data   = 0;  // where the first level starts
};

bool IsDds(const std::string& path);

// False, and `why`: not a picture this reads.
bool ReadDdsHeader(const std::string& path, DdsInfo& out, std::string& why);

// Every level the file holds, bottom first (BC7's top first, as they are in the file).
bool ReadDds(const std::string& path, DdsInfo& d, std::vector<std::vector<uint8_t>>& levels, std::string& why);

// A BC7 file's levels as RGBA8, bottom first, down to 1 x 1 (those the file lacks made from its last):
// a BC7 block's rows cannot be turned over in place, as its texels are grouped by fixed patterns.
bool DecodeBc7Dds(const DdsInfo& d, const std::vector<std::vector<uint8_t>>& blocks, std::vector<std::vector<uint8_t>>& levels);

}  // namespace se
