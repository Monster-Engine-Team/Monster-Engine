#pragma once
// Takes the noise out of the light of a traced picture, before the surfaces' colours are on it: each
// pixel shares its light with those round about that lie on the same surface, as far as their light
// differs no more than their own errors explain (the edge-avoiding wavelet filter of Schied and others,
// "Spatiotemporal Variance-Guided Filtering", 2017, with the error measured in place of guessed).
#include <span>
#include <vector>

#include "engine/lightbake/Light.h"

namespace se::bake {

struct LitPixel {
    Place     place;
    glm::vec3 light{0.0f}, error{0.0f};  // what arrives there, and its standard error
    float     away = 0.0f;               // metres from the eye
    bool      met  = false;              // false: the ray met nothing, and the pixel is left out
};

struct CleanSettings {
    int   passes   = 4;      // each reaches twice as far as the one before: 4 go 30 pixels out
    float errors   = 1.5f;   // light that differs by more than this many errors is another light
    float offPlane = 0.02f;  // how far off the surface another point still lies on it, of the distance from the eye
    float turned   = 64.0f;  // how fast a pixel turned another way counts less: a power of the cosine
};

// The light of every pixel, cleaned. `pixels`: rows of `width`, the ends of a row side by side (a panorama).
std::vector<glm::vec3> CleanLight(std::span<const LitPixel> pixels, int width, const CleanSettings& settings = {});

}  // namespace se::bake
