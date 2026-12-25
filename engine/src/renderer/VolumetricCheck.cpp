// The air's scattering held to its integral, for checks alone (VolumetricPass::CheckScatter): SE_AIR_SCATTER_CHECK=<n>, from
// the n-th frame on. With LOCO_FOG_GI=0 both shaders have the same light from all round, and what differs is the sum along the ray.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "engine/Shader.h"
#include "engine/renderer/VolumetricPass.h"

namespace se {

namespace {

constexpr int   kFrames  = 16;    // each with other places in the steps
constexpr int   kTrueCuts = 256;  // steps of the reference in each of them
constexpr float kDark    = 0.02f; // of the picture's mean: under it a relative error says little

using Picture = std::vector<glm::vec4>;

float Luma(const glm::vec4& c) { return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b; }

struct Errors {
    std::vector<float> each;  // |found - true| / true a pixel
    double             sum = 0.0, trueSum = 0.0, through = 0.0;
};

Errors Compare(const Picture& found, const Picture& truth, float mean) {
    Errors e;
    for (size_t i = 0; i < truth.size(); ++i) {
        const float t = Luma(truth[i]), f = Luma(found[i]);
        e.sum += f, e.trueSum += t;
        e.through = std::max(e.through, static_cast<double>(std::abs(found[i].a - truth[i].a)));
        if (t > kDark * mean) e.each.push_back(std::abs(f - t) / t);
    }
    std::sort(e.each.begin(), e.each.end());
    return e;
}

void Print(const char* name, const Errors& e) {
    double all = 0.0;
    for (float x : e.each) all += x;
    const size_t n = std::max<size_t>(e.each.size(), 1);
    std::printf("## air scatter, %s: error mean %.3f %%, p95 %.3f %%, bias %+.3f %%, what comes through off by %.5f at most\n", name, 100.0 * all / static_cast<double>(n),
                e.each.empty() ? 0.0 : 100.0 * e.each[static_cast<size_t>(0.95 * static_cast<double>(n - 1))], 100.0 * (e.sum / std::max(e.trueSum, 1e-12) - 1.0), e.through);
}

}  // namespace

// The air drawn into its target by the present shader, the new one, and the new one in very many steps; compared a frame
// alone and as the mean of kFrames. The caller has the target, the shadow maps and the depth bound, and draws its own after.
void VolumetricPass::CheckScatter(bool csm, int lights, int spots) {
    static const int       from   = [] { const char* v = std::getenv("SE_AIR_SCATTER_CHECK"); return v ? std::atoi(v) : 0; }();
    static int             frame  = 0;
    static Picture         sums[3], first[3];
    const int              now    = ++frame - from;
    const bool             asked  = from > 0 && now >= 0 && now < kFrames;
    if (!asked) return;
    const bool newAir = frame_.NewAir;
    const int  steps  = steps_;
    Picture    picture(static_cast<size_t>(airWidth_) * airHeight_);
    for (int k = 0; k < 3; ++k) {
        frame_.NewAir = k > 0;
        steps_        = k == 2 ? kTrueCuts : steps;
        Shader& shader = AirShader();
        SetAirUniforms(shader, csm, lights, spots);
        if (k > 0) SetScatterUniforms(shader);
        if (k == 2) shader.setInt("uLampSteps", kTrueCuts);
        RenderQuad();
        glReadPixels(0, 0, static_cast<GLsizei>(airWidth_), static_cast<GLsizei>(airHeight_), GL_RGBA, GL_FLOAT, picture.data());
        if (now == 0) sums[k].assign(picture.size(), glm::vec4(0.0f)), first[k] = picture;
        for (size_t i = 0; i < picture.size(); ++i) sums[k][i] += picture[i] / static_cast<float>(kFrames);
    }
    frame_.NewAir = newAir, steps_ = steps;
    if (now + 1 < kFrames) return;
    double mean = 0.0;
    for (const glm::vec4& c : sums[2]) mean += Luma(c) / static_cast<double>(sums[2].size());
    const char* names[] = {"present", "new"};
    for (int k = 0; k < 2; ++k) {
        Print((std::string(names[k]) + ", a frame alone").c_str(), Compare(first[k], sums[2], static_cast<float>(mean)));
        Print((std::string(names[k]) + ", 16 frames' mean").c_str(), Compare(sums[k], sums[2], static_cast<float>(mean)));
    }
}

}  // namespace se
