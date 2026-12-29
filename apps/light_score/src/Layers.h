#pragma once
// Pictures of numbers as se::StageDump writes them: a line "SE_LAYER w h layers channels bits",
// then 32-bit floats, rows from the bottom.
#include <span>
#include <string>

namespace light_score {

// `values`: rows from the top, `channels` a pixel. Throws std::runtime_error when the file cannot
// be written.
void WriteLayer(const std::string& path, std::span<const float> values, int width, int height,
                int channels);

}  // namespace light_score
