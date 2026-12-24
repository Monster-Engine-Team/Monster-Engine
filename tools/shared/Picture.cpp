#include "Picture.h"

#include <algorithm>
#include <fstream>

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
#include <stb_image_write.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

namespace mst {

namespace {

// A part of the picture, shrunk to `width` x `height`: three bytes a pixel, the top row first.
std::vector<uint8_t> Shrunk(const std::vector<uint8_t>& rgba, int fromWidth, int fromHeight,
                            float left, float low, float scale, int width, int height) {
    std::vector<uint8_t> out(static_cast<size_t>(width) * height * 3);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            // The mean of the pixels that fall on this one.
            const int x0 = std::clamp(static_cast<int>(left + x * scale), 0, fromWidth - 1),
                      x1 = std::clamp(static_cast<int>(left + (x + 1) * scale), x0 + 1, fromWidth);
            const int y0 = std::clamp(static_cast<int>(low + y * scale), 0, fromHeight - 1),
                      y1 = std::clamp(static_cast<int>(low + (y + 1) * scale), y0 + 1, fromHeight);
            unsigned sum[3]{};
            for (int v = y0; v < y1; ++v)
                for (int u = x0; u < x1; ++u)
                    for (int c = 0; c < 3; ++c)
                        sum[c] += rgba[(static_cast<size_t>(v) * fromWidth + u) * 4 + c];
            for (int c = 0; c < 3; ++c)
                out[(static_cast<size_t>(height - 1 - y) * width + x) * 3 + c] =
                    static_cast<uint8_t>(sum[c] / static_cast<unsigned>((x1 - x0) * (y1 - y0)));
        }
    return out;
}

std::string Png(const std::vector<uint8_t>& rgb, int width, int height) {
    std::string png;
    const auto  write = [](void* to, void* data, int size) {
        static_cast<std::string*>(to)->append(static_cast<const char*>(data),
                                               static_cast<size_t>(size));
    };
    return stbi_write_png_to_func(write, &png, width, height, 3, rgb.data(), width * 3) ? png : "";
}

bool Whole(const std::vector<uint8_t>& rgba, int width, int height) {
    return width > 0 && height > 0 && rgba.size() >= static_cast<size_t>(width) * height * 4;
}

}  // namespace

bool SavePicture(const std::filesystem::path& file, const std::vector<uint8_t>& rgba, int fromWidth,
                 int fromHeight, int width, int height) {
    if (!Whole(rgba, fromWidth, fromHeight)) return false;
    const float scale =
        std::min(static_cast<float>(fromWidth) / width, static_cast<float>(fromHeight) / height);
    const float left = (fromWidth - width * scale) * 0.5f,
                low  = (fromHeight - height * scale) * 0.5f;
    const std::string png =
        Png(Shrunk(rgba, fromWidth, fromHeight, left, low, scale, width, height), width, height);
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::ofstream stream(file, std::ios::binary);
    stream << png;
    return stream && !png.empty();
}

std::string PictureAsPng(const std::vector<uint8_t>& rgba, int width, int height, int longest) {
    if (!Whole(rgba, width, height)) return {};
    const float scale =
        std::max(1.0f, static_cast<float>(std::max(width, height)) / std::max(longest, 16));
    const int w = std::max(1, static_cast<int>(width / scale)),
              h = std::max(1, static_cast<int>(height / scale));
    return Png(Shrunk(rgba, width, height, 0.0f, 0.0f, scale, w, h), w, h);
}

}  // namespace mst
