#include "Layers.h"

#include <fstream>
#include <stdexcept>

namespace light_score {

void WriteLayer(const std::string& path, std::span<const float> values, int width, int height,
                int channels) {
    std::ofstream file(path, std::ios::binary);
    file << "SE_LAYER " << width << ' ' << height << " 1 " << channels << " 32\n";
    const size_t row = static_cast<size_t>(width) * channels;
    for (int y = height - 1; y >= 0; --y)
        file.write(reinterpret_cast<const char*>(values.data() + row * y),
                   static_cast<std::streamsize>(row * sizeof(float)));
    if (!file) throw std::runtime_error("cannot write " + path);
}

}  // namespace light_score
