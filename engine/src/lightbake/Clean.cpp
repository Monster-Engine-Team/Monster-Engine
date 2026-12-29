#include "engine/lightbake/Clean.h"

#include <algorithm>
#include <cmath>

#include "engine/lightbake/Parallel.h"

namespace se::bake {

namespace {

struct Told {
    glm::vec3 light{0.0f};
    float     variance = 0.0f;  // of its brightness
};

// What tells one light from another at a pixel.
struct Guide {
    float brightness = 0.0f, error = 0.0f;
};

constexpr int kAbout = 1;  // pixels each way that a guide is the mean of

float Brightness(const glm::vec3& c) {
    return glm::dot(c, glm::vec3(0.2126f, 0.7152f, 0.0722f));
}

class Picture {
public:
    Picture(std::span<const LitPixel> pixels, int width, const CleanSettings& s) : pixels_(pixels), width_(width), height_(static_cast<int>(pixels.size()) / width), s_(s) {}

    // One pass over the whole picture, the pixels `step` apart.
    std::vector<Told> Pass(const std::vector<Told>& from, int step) const {
        std::vector<Guide> guide(from.size());
        Parallel(from.size(), [&](size_t i) { if (pixels_[i].met) guide[i] = About(from, static_cast<int>(i)); }, 512);
        std::vector<Told> to(from.size());
        Parallel(from.size(), [&](size_t i) { to[i] = pixels_[i].met ? Shared(from, guide, static_cast<int>(i), step) : from[i]; }, 512);
        return to;
    }

private:
    int At(int x, int y) const { return y * width_ + (x % width_ + width_) % width_; }

    // How much of one surface two pixels are.
    float SameSurface(const LitPixel& a, const LitPixel& b) const {
        const float turned = std::pow(std::max(glm::dot(a.place.normal, b.place.normal), 0.0f), s_.turned);
        const float off    = std::abs(glm::dot(a.place.normal, b.place.at - a.place.at)) / std::max(s_.offPlane * a.away, 1e-4f);
        return turned * std::exp(-off);
    }

    // One pixel's light and error are too noisy to tell its light from another's (one that no path lit claims
    // no error at all): the means of those of its surface round about.
    Guide About(const std::vector<Told>& from, int i) const {
        Guide out;
        float whole = 0.0f;
        for (int dy = -kAbout; dy <= kAbout; ++dy)
            for (int dx = -kAbout; dx <= kAbout; ++dx) {
                const int y = i / width_ + dy, j = y < 0 || y >= height_ ? -1 : At(i % width_ + dx, y);
                if (j < 0 || !pixels_[j].met) continue;
                const float w = SameSurface(pixels_[i], pixels_[j]);
                out.brightness += w * Brightness(from[j].light), out.error += w * from[j].variance, whole += w;
            }
        return {out.brightness / whole, std::sqrt(out.error / whole)};
    }

    Told Shared(const std::vector<Told>& from, const std::vector<Guide>& guide, int i, int step) const {
        static constexpr float kKernel[3] = {3.0f / 8.0f, 1.0f / 4.0f, 1.0f / 16.0f};
        const float            allowed    = s_.errors * guide[i].error + 1e-9f;
        Told                   out;
        float                  whole = 0.0f;
        for (int dy = -2; dy <= 2; ++dy)
            for (int dx = -2; dx <= 2; ++dx) {
                const int y = i / width_ + dy * step, j = y < 0 || y >= height_ ? -1 : At(i % width_ + dx * step, y);
                if (j < 0 || !pixels_[j].met) continue;
                const float apart = std::abs(guide[j].brightness - guide[i].brightness) / allowed;
                const float w     = kKernel[std::abs(dx)] * kKernel[std::abs(dy)] * SameSurface(pixels_[i], pixels_[j]) * std::exp(-apart);
                out.light += w * from[j].light, out.variance += w * w * from[j].variance, whole += w;
            }
        return {out.light / whole, out.variance / (whole * whole)};
    }

    std::span<const LitPixel> pixels_;
    int                       width_, height_;
    const CleanSettings&      s_;
};

}  // namespace

std::vector<glm::vec3> CleanLight(std::span<const LitPixel> pixels, int width, const CleanSettings& settings) {
    std::vector<Told> told(pixels.size());
    for (size_t i = 0; i < pixels.size(); ++i) {
        const float error = Brightness(pixels[i].error);
        told[i]           = {pixels[i].light, error * error};
    }
    const Picture picture(pixels, width, settings);
    for (int pass = 0; pass < settings.passes; ++pass) told = picture.Pass(told, 1 << pass);
    std::vector<glm::vec3> out(pixels.size());
    for (size_t i = 0; i < pixels.size(); ++i) out[i] = told[i].light;
    return out;
}

}  // namespace se::bake
