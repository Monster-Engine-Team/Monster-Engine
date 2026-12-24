#pragma once
/**
 * Picture.h - writes PNG pictures.
 */
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace mst {

// `rgba` as OpenGL reads it: four bytes a pixel, the bottom row first. Cut to the middle and
// shrunk to `width` x `height`.
bool SavePicture(const std::filesystem::path& file, const std::vector<uint8_t>& rgba, int fromWidth,
                 int fromHeight, int width, int height);

// The bytes of a PNG file, shrunk so that neither side is longer than `longest`. Empty on failure.
std::string PictureAsPng(const std::vector<uint8_t>& rgba, int width, int height, int longest);

}  // namespace mst
