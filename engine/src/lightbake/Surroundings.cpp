#include "engine/lightbake/Surroundings.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <numbers>
#include <stdexcept>

#include "engine/lightbake/Aside.h"
#include "engine/lightbake/Clean.h"
#include "engine/lightbake/Scatter.h"
#include "engine/lightbake/Tracer.h"

namespace se::bake {

glm::vec3 Octahedral(const glm::vec2& uv) {
    const vec2  f = uv * 2.0f - 1.0f;
    vec3        n(f, 1.0f - std::abs(f.x) - std::abs(f.y));
    const float t = std::max(-n.z, 0.0f);
    n.x += n.x >= 0.0f ? -t : t;
    n.y += n.y >= 0.0f ? -t : t;
    return glm::normalize(n);
}

namespace {

constexpr float kPi = std::numbers::pi_v<float>;

struct Clock {
    BakeReport&                           report;
    std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
    void                                  Done(const char* what) {
        const auto now = std::chrono::steady_clock::now();
        report.steps.push_back({what, std::chrono::duration<double>(now - last).count()});
        last = now;
    }
};

// Irradiance as a mean and a lean, out of the harmonics of the radiance from all round.
std::array<vec3, 4> MeanAndLean(const std::array<vec3, 9>& radiance) {
    constexpr float kMean = kPi * 0.28209479f, kLean = kPi * 2.0f / 3.0f * 0.48860251f;
    return {radiance[0] * kMean, radiance[3] * kLean, radiance[1] * kLean, radiance[2] * kLean};
}

// The sky with nothing in the way.
glm::vec4 OpenSky(const Texture& sky) {
    glm::dvec4 sum(0.0);
    for (int y = 0; y < sky.height; ++y) {
        const double area = (std::sin((double(y + 1) / sky.height - 0.5) * std::numbers::pi) - std::sin((double(y) / sky.height - 0.5) * std::numbers::pi)) * 2.0 * std::numbers::pi / sky.width;
        for (int x = 0; x < sky.width; ++x) {
            const vec3   to    = SkyDirection({(static_cast<float>(x) + 0.5f) / static_cast<float>(sky.width), (static_cast<float>(y) + 0.5f) / static_cast<float>(sky.height)});
            const double light = Luminance(vec3(sky.texels[static_cast<size_t>(y) * sky.width + x])) * area;
            sum += glm::dvec4(0.25, 0.5 * to.x, 0.5 * to.y, 0.5 * to.z) * light;
        }
    }
    return vec4(sum);
}

// The light round each point from both half spheres, `paths` over the two.
std::vector<std::array<vec3, 9>> LightRound(Tracer& tracer, const std::vector<vec3>& points, TraceAsk ask) {
    std::vector<Place> places;
    std::vector<Range> ranges;
    for (const vec3& at : points)
        for (const float up : {1.0f, -1.0f}) ranges.push_back({static_cast<uint32_t>(places.size()), 1}), places.push_back({at, {0.0f, up, 0.0f}, {0.0f, up, 0.0f}});
    ask.paths               = std::max(ask.paths / 2, 1u);
    const auto         half = tracer.Trace(places, ranges, ask);
    std::vector<std::array<vec3, 9>> out(points.size());
    for (size_t i = 0; i < out.size(); ++i)
        for (size_t k = 0; k < 9; ++k) out[i][k] = half[2 * i].arriving.radiance[k] + half[2 * i + 1].arriving.radiance[k];
    return out;
}

// A probe inside something takes the mean of those beside it that hold light, from the outside in.
void FillBuried(const glm::ivec3& count, std::vector<uint8_t> known, std::initializer_list<std::vector<float>*> lists) {
    const int step[3] = {1, count.x, count.x * count.y};
    for (bool more = true; more;) {
        more = false;
        std::vector<uint8_t> now = known;
        for (int i = 0; i < static_cast<int>(known.size()); ++i) {
            if (known[i]) continue;
            const glm::ivec3 at(i % count.x, i / count.x % count.y, i / (count.x * count.y));
            std::vector<int> beside;
            for (int axis = 0; axis < 3; ++axis)
                for (const int way : {-1, 1})
                    if (at[axis] + way >= 0 && at[axis] + way < count[axis] && known[i + way * step[axis]]) beside.push_back(i + way * step[axis]);
            if (beside.empty()) continue;
            for (std::vector<float>* list : lists)
                for (size_t c = 0; c < 4 && !list->empty(); ++c) {
                    float sum = 0.0f;
                    for (const int j : beside) sum += (*list)[static_cast<size_t>(j) * 4 + c];
                    (*list)[static_cast<size_t>(i) * 4 + c] = sum / static_cast<float>(beside.size());
                }
            now[i] = 1, more = true;
        }
        known = std::move(now);
    }
}

BakedProbes ProbesOf(const Scene& scene, const ProbeSettings& s, BakeReport& report, Tracer& tracer, const glm::mat3* axes = nullptr) {
    if (s.count.x < 1 || s.count.y < 1 || s.count.z < 1 || s.tile < 1) throw std::runtime_error("Probes need a count and a tile of at least 1");
    const size_t total = static_cast<size_t>(s.count.x) * static_cast<size_t>(s.count.y) * static_cast<size_t>(s.count.z);
    if (total > kMostProbes) throw std::runtime_error(std::to_string(total) + " probes are more than the " + std::to_string(kMostProbes) + " that fit");
    Clock       clock{report};
    BakedProbes out;
    out.min = s.first, out.max = s.first + s.spacing * vec3(s.count - 1), out.count = s.count, out.tile = s.tile;
    out.farthest = s.farthest > 0.0f ? s.farthest : 1.75f * glm::length(s.spacing);
    out.skyOpen  = OpenSky(scene.sky);
    std::vector<vec3> points(total);
    for (size_t i = 0; i < total; ++i) {
        const int n = static_cast<int>(i);
        const vec3 offset = s.spacing * vec3(n % s.count.x, n / s.count.x % s.count.y, n / (s.count.x * s.count.y));
        points[i] = s.first + (axes ? *axes * offset : offset);
    }
    // Whether a probe is inside something is asked with rays that go as far as the light does. In a step of
    // some stairs, or in a floor on a block, what many of them meet first is the front of the next thing: there
    // nine in ten that leave more things than they enter tell it (as LookAround in Placement.cpp).
    Aside::Task(axes ? "Checking room probes" : "Checking probe visibility");
    const Sight          far = tracer.See(points, 8, 1e30f, true), near = axes ? Sight{} : tracer.See(points, s.tile, out.farthest);
    std::vector<uint8_t> open(total);
    std::vector<vec3>    lit;
    std::vector<size_t>  which;
    const size_t         texels = axes ? 0 : static_cast<size_t>(s.tile) * static_cast<size_t>(s.tile);
    out.reach.resize(total * texels * 2);
    for (size_t i = 0; i < total; ++i) {
        open[i] = points[i].y >= s.ground && far.inside[i] <= s.buried && far.leaves[i] < 0.9f;
        if (open[i]) lit.push_back(points[i]), which.push_back(i);
        for (size_t k = 0; k < texels; ++k) {
            const vec2 to                        = open[i] ? near.reach[i * texels + k] : vec2(-1.0f, 0.0f);
            out.reach[(i * texels + k) * 2]     = to.x;
            out.reach[(i * texels + k) * 2 + 1] = to.y;
        }
    }
    // A local brick is sampled with hardware interpolation. Move only within the cell, so a
    // candidate cannot leave the room. Reach tiles are not used by this representation.
    if (axes && lit.size() < total) {
        std::vector<vec3> candidates;
        for (size_t i = 0; i < total; ++i) {
            if (open[i]) continue;
            for (int axis = 0; axis < 3; ++axis)
                for (float sign : {-0.375f, 0.375f}) candidates.push_back(points[i] + (*axes)[axis] * (s.spacing[axis] * sign));
        }
        const Sight test = tracer.See(candidates, 8, 1e30f, true);
        size_t j = 0;
        for (size_t i = 0; i < total; ++i) {
            if (open[i]) continue;
            size_t best = candidates.size();
            for (int k = 0; k < 6; ++k, ++j) {
                if (candidates[j].y < s.ground || test.inside[j] > s.buried || test.leaves[j] >= 0.9f) continue;
                if (best == candidates.size() || test.inside[j] < test.inside[best]) best = j;
            }
            if (best != candidates.size()) {
                open[i] = 1;
                lit.push_back(candidates[best]);
                which.push_back(i);
            }
        }
    }
    out.buried = static_cast<int>(total - lit.size());
    clock.Done("reach");

    TraceAsk ask{.paths = s.paths, .seed = 1000, .batches = 1, .straight = false, .sky = !s.open, .bounces = std::max(s.bounces, 1u)};
    for (auto* list : {&out.red, &out.green, &out.blue}) list->assign(total * 4, 0.0f);
    Aside::Task(axes ? "Tracing room light" : "Tracing bounced light");
    const auto light = LightRound(tracer, lit, ask);
    for (size_t i = 0; i < lit.size(); ++i) {
        const auto four = MeanAndLean(light[i]);
        for (size_t c = 0; c < 4; ++c) out.red[which[i] * 4 + c] = four[c].x, out.green[which[i] * 4 + c] = four[c].y, out.blue[which[i] * 4 + c] = four[c].z;
    }
    clock.Done("trace");
    if (s.open) {
        out.sky.assign(total * 4, 0.0f);
        ask.sky = true, ask.surfaces = false, ask.seed = 2000;
        Aside::Task("Tracing sky visibility");
        const auto seen = LightRound(tracer, lit, ask);
        for (size_t i = 0; i < lit.size(); ++i) {
            const auto four = MeanAndLean(seen[i]);
            for (size_t c = 0; c < 4; ++c) out.sky[which[i] * 4 + c] = Luminance(four[c]);
        }
        clock.Done("sky");
    }
    Aside::Task("Filling probe gaps");
    FillBuried(s.count, open, {&out.red, &out.green, &out.blue, &out.sky});
    return out;
}

template <class F>
bool Try(const Scene& scene, BakeReport& report, F work) {
    report = {};
    try {
        CheckScene(scene);
        work();
    } catch (const std::exception& failed) {
        report.failed = failed.what();
    }
    return report.failed.empty();
}

std::vector<float> BrickData(const Scene& scene, const ProbeBrick& brick, uint32_t paths, BakeReport& report, Tracer& tracer) {
    const glm::ivec3 count = brick.count;
    const float c = std::cos(brick.yaw), s = std::sin(brick.yaw);
    ProbeSettings ask;
    const glm::mat3 axes(c, 0, -s, 0, 1, 0, s, 0, c);
    ask.spacing = 2.0f * brick.halfSize / vec3(count);
    ask.first = brick.center + axes * (0.5f * ask.spacing - brick.halfSize);
    ask.count = count;
    ask.paths = paths;
    const BakedProbes got = ProbesOf(scene, ask, report, tracer, &axes);
    if (got.buried == count.x * count.y * count.z) throw std::runtime_error("No usable probe inside the local grid");
    std::vector<float> data;
    data.reserve(3 * got.red.size());
    for (const auto* channel : {&got.red, &got.green, &got.blue}) data.insert(data.end(), channel->begin(), channel->end());
    return data;
}

}  // namespace

bool BakeProbeBricks(const Scene& scene, std::span<ProbeBrick> bricks, bool alternate, uint32_t paths, BakeReport& report) {
    return Try(scene, report, [&] {
        if (bricks.empty() || bricks.size() > ProbeBrick::MaxBricks || !paths) throw std::runtime_error("Invalid probe brick request");
        for (const auto& brick : bricks)
            if (!brick.ValidBounds() || (alternate && !brick.Valid())) throw std::runtime_error("Invalid local probe grid");
        Clock clock{report};
        Tracer tracer(scene);
        clock.Done("tree");
        // Share the acceleration structure across the grids in one pose. Publish only a complete set.
        std::vector<std::vector<float>> data;
        for (const auto& brick : bricks) data.push_back(BrickData(scene, brick, paths, report, tracer));
        for (size_t i = 0; i < bricks.size(); ++i) {
            if (!alternate) bricks[i].alternate.clear();
            (alternate ? bricks[i].alternate : bricks[i].base) = std::move(data[i]);
        }
    });
}

bool BakeProbes(const Scene& scene, const ProbeSettings& settings, BakedProbes& probes, BakeReport& report) {
    return Try(scene, report, [&] {
        Clock clock{report};
        Tracer tracer(scene);
        clock.Done("tree");
        probes = ProbesOf(scene, settings, report, tracer);
    });
}

bool BakePictures(const Scene& scene, std::span<const glm::vec3> points, const PictureSettings& s, std::vector<std::vector<glm::vec3>>& pictures, BakeReport& report) {
    return Try(scene, report, [&] {
        if (s.width < 1 || s.height < 1) throw std::runtime_error("A picture needs a pixel");
        Clock  clock{report};
        Tracer tracer(scene);
        clock.Done("tree");
        const size_t         pixels = static_cast<size_t>(s.width) * static_cast<size_t>(s.height);
        std::vector<Meeting> met;
        std::vector<Place>   places;
        for (const vec3& at : points)
            for (const Meeting& m : tracer.Around(at, s.width, s.height)) {
                met.push_back(m);
                if (m.met) places.push_back(m.place);
            }
        clock.Done("look");
        const auto light = tracer.Trace(places, OneEach(places.size()), {.paths = s.paths, .seed = 3000, .batches = s.clean ? 16u : 1u, .bounces = std::max(s.bounces, 1u)});
        clock.Done("trace");
        std::vector<LitPixel> lit(met.size());
        size_t                next = 0;
        for (size_t i = 0; i < met.size(); ++i)
            if (met[i].met) lit[i] = {met[i].place, light[next].arriving.light, light[next].error, glm::distance(met[i].place.at, points[i / pixels]), true}, ++next;
        std::vector<std::vector<vec3>> out(points.size(), std::vector<vec3>(pixels));
        for (size_t p = 0; p < points.size(); ++p) {
            const std::span<const LitPixel> own(lit.data() + p * pixels, pixels);
            const std::vector<vec3>         clean = s.clean ? CleanLight(own, s.width) : std::vector<vec3>{};
            for (size_t i = 0; i < pixels; ++i) out[p][i] = met[p * pixels + i].glow + met[p * pixels + i].albedo * (s.clean ? clean[i] : own[i].light);
        }
        clock.Done("clean");
        pictures = std::move(out);
    });
}

}  // namespace se::bake
