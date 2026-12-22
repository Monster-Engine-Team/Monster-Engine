#pragma once
/**
 * Picture.h - writes a PNG.
 */
#include <cstdint>
#include <filesystem>
#include <vector>

namespace mst {

// `rgba` as OpenGL reads it: four bytes a pixel, the bottom row first. Cut to the middle and
// shrunk to `width` x `height`.
bool SavePicture(const std::filesystem::path& file, const std::vector<uint8_t>& rgba, int fromWidth,
                 int fromHeight, int width, int height);

}  // namespace mst
