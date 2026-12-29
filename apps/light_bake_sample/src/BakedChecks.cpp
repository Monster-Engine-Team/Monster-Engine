#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <gtc/packing.hpp>
#include <memory>

#include "Checks.h"
#include "OffScreen.h"
#include "engine/renderer/AutoClusters.h"
#include "engine/renderer/BakedLight.h"
#include "engine/renderer/ClusterRenderer.h"
#include "engine/renderer/SkyLight.h"
#include "engine/renderer/Texture.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/VertexArray.h"
#include "engine/resources/MaterialManager.h"

namespace sample {
namespace {

using glm::vec2;
using glm::vec3;
using glm::vec4;

constexpr int kWidth = 160, kHeight = 90, kMap = 16;

int failures = 0;
void Check(bool good, const char* what, ...) {
    va_list args;
    va_start(args, what);
    std::printf(good ? "ok    " : "FAIL  ");
    std::vprintf(what, args);
    std::printf("\n");
    va_end(args);
    failures += !good;
}

float Most(const vec3& v) { return std::max(v.x, std::max(v.y, v.z)); }

// How a texel of the made-up map is lit, and how it leans: x across the wall, y up, z out of it.
struct Made {
    se::BakedLean                             kind = se::BakedLean::LumaSh;
    std::function<vec3(int, int)>             light = [](int, int) { return vec3(1.0f); };
    std::array<vec4, 3>                       lean{vec4(0.5f), vec4(0.5f), vec4(0.5f)};
};

vec3 Waves(int x, int y) { return vec3(1.5f) + vec3(std::sin(0.9f * x), std::cos(1.1f * y), std::sin(0.7f * (x + y))); }

// A wall of 2 by 2 m round the origin, in the plane z = 0, facing +z; the map lies over 0.1 to 0.9 of it.
constexpr float kLow = 0.1f, kHigh = 0.9f;
constexpr int   kCells = 8;
se::BakedScene  Wall(const Made& made, bool atVertices) {
    se::BakedScene scene;
    scene.lean = made.kind;
    scene.width = scene.height = kMap;
    const int maps = se::BakedLeanMaps(made.kind);
    for (int y = 0; y < kMap; ++y)
        for (int x = 0; x < kMap; ++x) {
            scene.light.push_back(glm::packHalf(vec4(made.light(x, y), 1.0f)));
            for (int k = 0; k < maps; ++k) scene.leanMaps[k].push_back(glm::u8vec4(glm::round(made.lean[k] * 255.0f)));
        }
    se::BakedMesh wall;
    for (int y = 0; y <= kCells; ++y)
        for (int x = 0; x <= kCells; ++x) {
            const vec2 at = vec2(x, y) / float(kCells);
            wall.position.push_back(vec3(at * 2.0f - 1.0f, 0.0f)), wall.normal.push_back({0.0f, 0.0f, 1.0f}), wall.uv.push_back(at);
            if (!atVertices) {
                wall.lightUv.push_back(glm::mix(vec2(kLow), vec2(kHigh), at));
                continue;
            }
            wall.vertexLight.push_back(glm::packHalf(vec4(made.light(x, y), 1.0f)));
            for (int k = 0; k < maps; ++k) wall.vertexLean[k].push_back(glm::u8vec4(glm::round(made.lean[k] * 255.0f)));
        }
    for (uint32_t y = 0; y < kCells; ++y)
        for (uint32_t x = 0; x < kCells; ++x) {
            const uint32_t a = y * (kCells + 1) + x, up = a + kCells + 1;
            for (const uint32_t i : {a, a + 1, up + 1, a, up + 1, up}) wall.index.push_back(i);
        }
    scene.meshes.push_back(wall);
    return scene;
}

// The same reading on the processor, from what the map is said to be (BakedScene.h), not from the shader.
vec3 CubicRead(const Made& made, vec2 uv) {
    const vec2 p = uv * float(kMap) - 0.5f, base = glm::floor(p), f = p - base;
    const auto weight = [](float d) {
        d = std::abs(d);
        return d < 1.0f ? 2.0f / 3.0f - d * d + 0.5f * d * d * d : d < 2.0f ? (2.0f - d) * (2.0f - d) * (2.0f - d) / 6.0f : 0.0f;
    };
    vec3 sum(0.0f);
    for (int j = -1; j <= 2; ++j)
        for (int i = -1; i <= 2; ++i) {
            const int x = glm::clamp(int(base.x) + i, 0, kMap - 1), y = glm::clamp(int(base.y) + j, 0, kMap - 1);
            sum += made.light(x, y) * (weight(f.x - float(i)) * weight(f.y - float(j)));
        }
    return sum;
}
// The light along n over the light along +z, where it leans by `lean`: a base and a lobe of power 1 + 2|lean|
// round it, which keep the mean and the first harmonics.
float Turned(const vec3& lean, const vec3& n) {
    const auto shape = [&](const vec3& d) {
        const float size = std::min(glm::length(lean), 1.0f), power = 1.0f + 2.0f * size, flat = (1.0f - size) / (1.0f + size);
        return flat + (1.0f - flat) * (power + 1.0f) * std::pow(std::max(0.5f + 0.5f * glm::dot(glm::normalize(lean), d), 0.0f), power);
    };
    return shape(n) / shape({0.0f, 0.0f, 1.0f});
}

struct Bench {
    se::SceneRenderer&            renderer;
    std::shared_ptr<se::Material> shading;
    Camera                        camera{vec3(0.0f, 0.0f, 1.2f)};

    explicit Bench(se::SceneRenderer& r) : renderer(r) {
        const std::filesystem::path core = "assets/shaders/core";
        shading = se::MaterialManager::CreateMaterial(se::MaterialManager::GetShader("ModelShader", core / "model.vert", core / "model.frag"));
        camera.SetYaw(-90.0f), camera.SetPitch(0.0f);
    }

    // Where a pixel looks, over the wall: (0, 0) at its lower left.
    vec2 On(int x, int y) const {
        const glm::mat4 back = glm::inverse(const_cast<Camera&>(camera).getProjectionMatrix(float(kWidth) / float(kHeight)) * const_cast<Camera&>(camera).getViewMatrix());
        const vec2      ndc  = vec2((float(x) + 0.5f) / kWidth, 1.0f - (float(y) + 0.5f) / kHeight) * 2.0f - 1.0f;
        const vec4      a = back * vec4(ndc, -1.0f, 1.0f), b = back * vec4(ndc, 1.0f, 1.0f);
        const vec3      from = vec3(a) / a.w, to = vec3(b) / b.w;
        return vec2(from + (to - from) * (from.z / (from.z - to.z))) * 0.5f + 0.5f;
    }
    bool OnWall(vec2 at) const { return at.x > 0.02f && at.y > 0.02f && at.x < 0.98f && at.y < 0.98f; }

    // The wall as it is drawn, divided by the exposure the renderer multiplied it by.
    Picture Draw(const std::shared_ptr<se::VertexArray>& mesh, const std::shared_ptr<se::TextureMaterial>& look, int frames = 2) {
        Picture p = DrawOffScreen(renderer, camera, kWidth, kHeight, frames, [&] { renderer.Submit(mesh, shading, glm::mat4(1.0f), true, true, 1.5f, look); });
        for (vec3& c : p.pixels) c /= renderer.GetPreExposure();
        return p;
    }
    // The farthest a pixel is from what it must show, as a share of it; and how many pixels were looked at.
    struct Off {
        float most   = 0.0f;
        int   pixels = 0;
    };
    Off Against(const Picture& p, const std::function<vec3(vec2)>& want, const std::function<bool(vec2)>& where = [](vec2) { return true; }) const {
        Off off;
        for (int y = 0; y < kHeight; ++y)
            for (int x = 0; x < kWidth; ++x)
                if (const vec2 at = On(x, y); OnWall(at) && where(at)) {
                    const vec3 w = want(at);
                    off.most     = std::max(off.most, Most(glm::abs(p.At(x, y) - w)) / std::max(Most(w), 1e-3f)), ++off.pixels;
                }
        return off;
    }
    float Between(const Picture& a, const Picture& b) const {  // the largest difference on the wall
        float most = 0.0f;
        for (int y = 0; y < kHeight; ++y)
            for (int x = 0; x < kWidth; ++x)
                if (OnWall(On(x, y))) most = std::max(most, Most(glm::abs(a.At(x, y) - b.At(x, y))));
        return most;
    }
};

std::shared_ptr<se::TextureMaterial> White(const std::shared_ptr<se::BakedLight>& light, float albedo = 1.0f) {
    auto look             = std::make_shared<se::TextureMaterial>();
    look->BaseColor       = vec4(vec3(albedo), 1.0f);
    look->RoughnessFactor = 0.9f;
    if (light) se::PutBakedLight(*look, light);
    return look;
}

// The light alone, no reflections: what is stored is what is shown.
void LightAsStored(Bench& bench) {
    for (const bool atVertices : {false, true}) {
        const char* where = atVertices ? "at the vertices" : "in the map";
        const auto  scene = Wall({}, atVertices);
        const auto  light = se::MakeBakedLight(scene, true);
        light->Reflections = false;
        const auto mesh    = se::MakeBakedMesh(scene, scene.meshes[0]);
        for (const float albedo : {1.0f, 0.5f, 0.0f}) {
            const auto off = bench.Against(bench.Draw(mesh, White(light, albedo)), [&](vec2) { return vec3(albedo); });
            Check(off.most < 0.002f && off.pixels > 5000, "a light of 1 %s on a surface of %.1f: off by %.4f at most, %d pixels", where, albedo, off.most, off.pixels);
        }
    }
    Made       waves{.light = Waves};
    const auto scene = Wall(waves, false);
    const auto light = se::MakeBakedLight(scene, true);
    light->Reflections = false;
    const auto off = bench.Against(bench.Draw(se::MakeBakedMesh(scene, scene.meshes[0]), White(light)), [&](vec2 at) { return CubicRead(waves, glm::mix(vec2(kLow), vec2(kHigh), at)); });
    Check(off.most < 0.01f, "a light that changes from texel to texel, read by the cubic spline: off by %.4f at most", off.most);
}

void LightAlongANormalMap(Bench& bench) {
    // A normal map of one tilt, as its bytes hold it.
    const glm::u8vec3    byte(glm::round((glm::normalize(vec3(0.45f, -0.25f, 0.85f)) * 0.5f + 0.5f) * 255.0f));
    const vec3           n = glm::normalize(vec3(byte) / 255.0f * 2.0f - 1.0f);
    std::vector<uint8_t> bytes;
    for (int i = 0; i < 16; ++i) bytes.insert(bytes.end(), {byte.x, byte.y, byte.z});
    const auto bumps = se::Texture::CreateFromMemory(bytes.data(), 4, 4, 3, "baked light tilt");

    const auto lean = [](vec3 v) { return vec4(v * 0.5f + 0.5f, 1.0f); };
    const auto held = [](vec4 v) { return vec3(glm::round(v * 255.0f)) / 255.0f * 2.0f - 1.0f; };
    Made       flat{.kind = se::BakedLean::None}, luma, rgb{.kind = se::BakedLean::RgbSh}, ahd{.kind = se::BakedLean::Ahd};
    luma.lean[0] = lean({0.5f, 0.2f, 0.4f});
    rgb.lean     = {lean({0.5f, -0.4f, 0.1f}), lean({0.1f, 0.3f, -0.5f}), lean({0.4f, 0.4f, 0.6f})};  // (the x, then the y, then the z of all three)
    const vec3 way = glm::normalize(vec3(0.6f, 0.1f, 0.7f));
    ahd.lean[0]    = vec4(way * 0.5f + 0.5f, 0.7f);

    const auto want = [&](const Made& made) {
        if (made.kind == se::BakedLean::LumaSh) return vec3(Turned(held(made.lean[0]), n));
        if (made.kind == se::BakedLean::RgbSh) {
            const vec3 x = held(made.lean[0]), y = held(made.lean[1]), z = held(made.lean[2]);
            return vec3(Turned({x.r, y.r, z.r}, n), Turned({x.g, y.g, z.g}, n), Turned({x.b, y.b, z.b}, n));
        }
        if (made.kind == se::BakedLean::Ahd) {
            const vec3  to    = glm::normalize(held(made.lean[0]));
            const float share = std::round(0.7f * 255.0f) / 255.0f;
            return vec3(1.0f - share + share * glm::dot(to, n) / to.z);
        }
        return vec3(1.0f);
    };
    const char* names[] = {"no lean", "one way and its share", "harmonics of the luminance", "harmonics of each colour"};
    for (const Made& made : {flat, ahd, luma, rgb})
        for (const bool atVertices : {false, true})
            for (const bool tangents : {true, false}) {
                const auto scene   = Wall(made, atVertices);
                const auto light   = se::MakeBakedLight(scene, true);
                light->Reflections = false;
                auto look          = White(light);
                look->Normal       = bumps;
                const vec3 is      = want(made);
                const auto off     = bench.Against(bench.Draw(se::MakeBakedMesh(scene, scene.meshes[0], tangents), look), [&](vec2) { return is; });
                Check(off.most < 0.015f, "%s, along a normal %.0f degrees off, light %s, tangents %s: (%.3f %.3f %.3f), off by %.4f", names[int(made.kind)], glm::degrees(std::acos(n.z)),
                      atVertices ? "at the vertices" : "in the map", tangents ? "in the mesh" : "from the pixels", is.r, is.g, is.b, off.most);
            }
}

// Each piece of the shader that is compiled apart must have the baked light too (a variant that does not
// compile is drawn without it, and only the log says so).
void EveryVariant(Bench& bench) {
    const auto scene   = Wall({}, false);
    const auto mesh    = se::MakeBakedMesh(scene, scene.meshes[0]);
    const auto light   = se::MakeBakedLight(scene, true);
    light->Reflections = false;
    std::vector<uint8_t> half;  // nothing there on the left
    for (int i = 0; i < 32 * 32; ++i) half.insert(half.end(), {255, 255, 255, uint8_t(i % 32 < 16 ? 0 : 255)});
    const auto holes = se::Texture::CreateCutoutFromPixels(std::move(half), 32, 32, 0.5f, "baked light holes", true);
    const auto           shows = [&](const char* what, const std::function<void(se::TextureMaterial&)>& change) {
        for (const bool all : {true, false}) {
            light->HoldsSunAndLamps = all;
            auto look               = White(light);
            change(*look);
            const bool open = look->Albedo != nullptr;
            const auto off  = bench.Against(bench.Draw(mesh, look), [&](vec2 at) { return vec3(open && at.x < 0.5f ? 0.0f : 1.0f); },
                                            [&](vec2 at) { return !open || (std::abs(at.x - 0.5f) > 0.08f && at.x > 0.05f && at.x < 0.95f); });  // (not at the hole's edge)
            Check(off.most < 0.002f, "%s, %s: a light of 1 is off by %.4f", what, all ? "all the light baked" : "sun and lamps drawn", off.most);
        }
    };
    shows("plain", [](se::TextureMaterial&) {});
    shows("with holes", [&](se::TextureMaterial& m) { m.Albedo = holes, m.AlphaCutoff = 0.5f, m.TwoSided = true; });
    shows("light through its back", [&](se::TextureMaterial& m) { m.Albedo = holes, m.AlphaCutoff = 0.5f, m.TwoSided = true, m.Translucency = 0.5f; });
    shows("with a clear coat", [](se::TextureMaterial& m) { m.ClearCoat = 1.0f; });
}

// A sky, its occlusion in the corners, the probes of the screen and the old probes of the air: none of them may light a surface
// whose light is baked. What is left of white over black, both without baked light, is the light that came in.
void NothingLightsItTwice(Bench& bench) {
    se::SceneRenderer& r = bench.renderer;
    se::ClearDay       day;
    r.SetEnvironmentLighting(se::MakeSkyIbl(day));
    Made       dark{.light = [](int, int) { return vec3(0.0f); }};
    const auto darkScene = Wall(dark, false), litScene = Wall({}, false);
    const auto none = se::MakeBakedLight(darkScene, true), one = se::MakeBakedLight(litScene, true);
    const auto mesh = se::MakeBakedMesh(darkScene, darkScene.meshes[0]);
    const auto test = [&](const char* what, int frames) {
        const Picture open  = bench.Draw(mesh, White(nullptr), frames), openBlack = bench.Draw(mesh, White(nullptr, 0.011f), frames);
        const Picture white = bench.Draw(mesh, White(none), frames), black = bench.Draw(mesh, White(none, 0.0f), frames), lit = bench.Draw(mesh, White(one), frames);
        const float   there = bench.Between(open, openBlack), in = bench.Between(white, black);
        Picture       added = lit;
        for (size_t i = 0; i < added.pixels.size(); ++i) added.pixels[i] -= white.pixels[i];
        const auto off = bench.Against(added, [](vec2) { return vec3(1.0f); });
        Check(there > 0.05f && in < 1e-3f, "%s gives %.3f to a surface without baked light, %.5f to one with it", what, there, in);
        Check(off.most < 0.02f, "%s: the baked light of 1 shows as 1, off by %.4f", what, off.most);
    };
    r.SetScreenProbeGi(false);  // (on unless turned off)
    test("the sky", 2);
    r.SetSSAOEnabled(true);
    test("the sky, with occlusion on the screen", 4);
    r.SetSSAOEnabled(false);
    r.SetScreenProbeGi(true);
    test("the sky, by the screen's probes", 12);
    r.SetScreenProbeGi(false);
    r.SetEnvironmentLighting({});
}

// The sun and a lamp that are drawn: added where the map leaves them out, as on any surface, and only there.
void DrawnLights(Bench& bench) {
    se::SceneRenderer&                      r = bench.renderer;
    se::SceneRenderer::DirectionalLightData sun;
    sun.Direction = -glm::normalize(vec3(0.3f, 0.5f, 1.0f)), sun.Color = vec3(1.0f, 0.9f, 0.7f), sun.Intensity = 0.8f;
    se::SceneRenderer::PointLightData lamp;
    lamp.Position = vec3(0.4f, 0.3f, 1.0f), lamp.Range = 5.0f, lamp.Color = vec3(1.0f, 0.6f, 0.3f), lamp.Intensity = 1.0f;

    const auto scene = Wall({.light = [](int, int) { return vec3(0.1f); }}, false);
    const auto mesh  = se::MakeBakedMesh(scene, scene.meshes[0]);
    const auto light = se::MakeBakedLight(scene, true);
    // What the two bring to a surface: with them less without them, of a white one less a black one (its gloss).
    const auto brought = [&](const std::shared_ptr<se::BakedLight>& baked) {
        Picture sum;
        for (const bool on : {true, false})
            for (const bool white : {true, false}) {
                if (on) r.SetDirectionalLight(sun), r.SetPointLights({lamp});
                else r.ClearDirectionalLight(), r.SetPointLights({});
                const Picture p = bench.Draw(mesh, White(baked, white ? 1.0f : 0.011f));
                if (sum.pixels.empty()) sum = {p.width, p.height, std::vector<vec3>(p.pixels.size(), vec3(0.0f))};
                for (size_t i = 0; i < p.pixels.size(); ++i) sum.pixels[i] += on == white ? p.pixels[i] : -p.pixels[i];
            }
        return sum;
    };
    const Picture bare = brought(nullptr);
    float         most = 0.0f;
    for (int y = 0; y < kHeight; ++y)
        for (int x = 0; x < kWidth; ++x)
            if (bench.OnWall(bench.On(x, y))) most = std::max(most, Most(bare.At(x, y)));
    const Picture none{bare.width, bare.height, std::vector<vec3>(bare.pixels.size(), vec3(0.0f))};
    const float   held = bench.Between(brought(light), none);
    light->HoldsSunAndLamps = false;
    const float left = bench.Between(brought(light), bare);
    Check(most > 0.3f && held < 0.002f, "a sun and a lamp that bring up to %.2f bring %.4f where the map holds them", most, held);
    Check(left < 0.02f, "and the same as anywhere where the map leaves them out: off by %.4f", left);  // (the picture's own steps there: 1/128)
}

// A small thing with the camera within the box round it, faces turned away left out: what hides behind larger
// things is asked of that box, and from inside none of it is seen.
void SeenFromWithin(Bench& bench) {
    const auto scene = Wall({}, false);
    const auto mesh  = se::MakeBakedMesh(scene, scene.meshes[0]);
    const auto light = se::MakeBakedLight(scene, true);
    light->Reflections = false;
    const GLboolean was = glIsEnabled(GL_CULL_FACE);
    glEnable(GL_CULL_FACE);
    const auto off = bench.Against(bench.Draw(mesh, White(light), 3), [](vec2) { return vec3(1.0f); });
    if (!was) glDisable(GL_CULL_FACE);
    Check(off.most < 0.002f, "a wall 1.5 m round, seen from 1.2 m, back faces left out: off by %.4f", off.most);
}

void AsClusters(Bench& bench) {
    const bool was     = se::AutoClusters::Enabled();
    Made       waves{.light = Waves};
    const auto scene   = Wall(waves, false);
    const auto light   = se::MakeBakedLight(scene, true);
    light->Reflections = false;
    std::vector<Picture> pictures;
    for (const bool on : {false, true}) {
        se::AutoClusters::SetEnabled(on);
        const auto mesh = se::MakeBakedMesh(scene, scene.meshes[0]);
        if (on) bench.Draw(mesh, White(light), 1), bench.renderer.AutoClustering().Finish(bench.renderer.Clusters());
        pictures.push_back(bench.Draw(mesh, White(light), 4));
    }
    se::AutoClusters::SetEnabled(was);
    const auto off = bench.Against(pictures[1], [&](vec2 at) { return CubicRead(waves, glm::mix(vec2(kLow), vec2(kHigh), at)); });
    Check(off.most < 0.02f && bench.Between(pictures[0], pictures[1]) < 0.03f, "the same light on the mesh as clusters: off by %.4f, by %.4f from the plain mesh", off.most, bench.Between(pictures[0], pictures[1]));
}

// Two tints of one material, each with the light of another place: as clusters they are drawn together where
// they can be, and must not be where that gives one the other's map.
void TintsOfTwoPlaces(Bench& bench) {
    const bool was = se::AutoClusters::Enabled();
    se::AutoClusters::SetEnabled(true);
    const std::vector<uint8_t> white(4 * 4 * 3, 255);
    const auto base = White(nullptr);
    base->Albedo    = se::Texture::CreateFromMemory(white.data(), 4, 4, 3, "baked light white");
    std::vector<std::shared_ptr<se::BakedLight>>  lights;
    std::vector<std::shared_ptr<se::VertexArray>> meshes;
    std::vector<std::shared_ptr<se::TextureMaterial>> looks;
    for (const float is : {0.25f, 1.0f}) {
        Made made;
        made.light       = [is](int, int) { return vec3(is); };
        const auto scene = Wall(made, false);
        lights.push_back(se::MakeBakedLight(scene, true));
        lights.back()->Reflections = false;
        meshes.push_back(se::MakeBakedMesh(scene, scene.meshes[0]));
        looks.push_back(std::make_shared<se::TextureMaterial>(*base));
        looks.back()->TintOf = base;
        se::PutBakedLight(*looks.back(), lights.back());
        bench.Draw(meshes.back(), looks.back(), 1), bench.renderer.AutoClustering().Finish(bench.renderer.Clusters());
    }
    for (int i = 0; i < 2; ++i) {
        const float want = i == 0 ? 0.25f : 1.0f;
        const auto  off  = bench.Against(bench.Draw(meshes[i], looks[i], 4), [&](vec2) { return vec3(want); });
        Check(off.most < 0.002f, "two tints of one material in two places, as clusters: the light of %.2f is off by %.4f", want, off.most);
    }
    se::AutoClusters::SetEnabled(was);
}

}  // namespace

int CheckBakedLight(se::SceneRenderer& renderer) {
    failures = 0;
    const bool clusters = se::AutoClusters::Enabled();
    se::AutoClusters::SetEnabled(false);
    {
        Bench bench(renderer);
        LightAsStored(bench);
        LightAlongANormalMap(bench);
        EveryVariant(bench);
        NothingLightsItTwice(bench);
        DrawnLights(bench);
        SeenFromWithin(bench);
        AsClusters(bench);
        TintsOfTwoPlaces(bench);
    }
    se::AutoClusters::SetEnabled(clusters);
    std::printf(failures ? "baked light: %d FAILED\n" : "baked light: all good\n", failures);
    return failures;
}

}  // namespace sample
