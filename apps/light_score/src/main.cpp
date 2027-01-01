// The path traced side of the light score.
//
//   light_reference check
//   light_reference export <file.gltf> [bench|black|plate]
//   light_reference trace <folder> [--camera sun|shade|close] [--size 960x540] [--paths 4096] [--seed 0]
//                         [--scene <file, see Placed.h> --camera <one of its own>]
//
// `check`: places whose light is known on paper, each within 1 %. `export`: meshes for a renderer
// to draw: the bench's, the bench's with every albedo 0, or a bare grey plate. `trace` writes a
// picture's light to <folder>/<hash>, in the parts score.py puts together, and prints that folder;
// one that is there already is kept.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <execution>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>

#include "Bench.h"
#include "Gltf.h"
#include "Layers.h"
#include "Placed.h"
#include "engine/lightbake/Bvh.h"
#include "engine/lightbake/Light.h"
#include "engine/lightbake/Tracer.h"

namespace {

using namespace se::bake;

constexpr float    kPi          = std::numbers::pi_v<float>;
constexpr uint32_t kOpenPaths   = 1024;  // for the share of the sky a pixel sees
constexpr uint32_t kSunRays     = 256;
constexpr double   kOffSurface  = 0.01;  // metres
constexpr double   kContactFrom = 0.01, kContactTo = 0.45,
                 kFar = 1000.0;  // metres: what stands this near throws a contact shadow
constexpr int kFormat = 1;       // of the folder: another number makes every reference again

struct Options {
    std::string folder, camera = "sun", scene;
    int         width = 960, height = 540;
    uint32_t    paths = 4096, seed = 0;
};

// --- the places known on paper

Mesh Plate(const glm::vec3& centre, const glm::vec3& right, const glm::vec3& up) {
    Mesh mesh;
    mesh.position = {centre - right - up, centre + right - up, centre + right + up,
                     centre - right + up};
    mesh.normal   = std::vector(4, glm::normalize(glm::cross(right, up)));
    mesh.uv       = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    mesh.index    = {0, 1, 2, 0, 2, 3};
    return mesh;
}

Scene ClosedBox(float albedo) {
    const glm::vec3 x(1, 0, 0), y(0, 1, 0), z(0, 0, 1);
    Scene           scene;
    scene.Add(Material{.name = "glowing", .albedo = glm::vec3(albedo), .glow = glm::vec3(1.0f)});
    scene.meshes = {Plate(-y, z, x), Plate(y, x, z),  Plate(-x, y, z),
                    Plate(x, z, y),  Plate(-z, x, y), Plate(z, y, x)};
    light_score::SetUniformSky(scene, glm::vec3(0.0f));
    return scene;
}

Scene OpenPlate(float sky, float sun, const glm::vec3& toSun) {
    Scene scene;
    scene.Add(Material{.name = "grey"});
    scene.meshes         = {Plate({0, -1, 0}, {0, 0, 2}, {2, 0, 0})};
    scene.sun.to         = toSun;
    scene.sun.irradiance = glm::vec3(sun);
    light_score::SetUniformSky(scene, glm::vec3(sky));
    return scene;
}

bool Known(const char* name, const Scene& scene, float expected) {
    const Place place{.at = {0, -1, 0}};
    const Range range{};
    Tracer      tracer(scene);
    const auto light = tracer.Trace(std::span(&place, 1), std::span(&range, 1), {.paths = 1u << 20})
                           .front()
                           .arriving.light;
    const bool right = std::abs(light.y - expected) <= 0.01f * expected;
    std::printf("%-4s %-28s %.5f, on paper %.5f\n", right ? "ok" : "BAD", name, light.y, expected);
    return right;
}

int Check() {
    const glm::vec3 slant = glm::normalize(glm::vec3(0.55f, 0.64f, 0.54f));
    bool            right = true;
    right &= Known("closed box, albedo 0", ClosedBox(0.0f), 1.0f);
    right &= Known("closed box, albedo 0.5", ClosedBox(0.5f), 2.0f);
    right &= Known("closed box, albedo 0.8", ClosedBox(0.8f), 5.0f);
    right &= Known("open plate, white sky", OpenPlate(1.0f, 0.0f, slant), 1.0f);
    right &=
        Known("open plate, sun of 100", OpenPlate(0.0f, 100.0f, slant), 100.0f * slant.y / kPi);
    return right ? 0 : 1;
}

// --- a picture's reference

class Hash {
   public:
    void Bytes(const void* data, size_t size) {
        for (size_t i = 0; i < size; ++i)
            value_ =
                (value_ ^ static_cast<const unsigned char*>(data)[i]) * 0x100000001b3ull;  // FNV-1a
    }
    template <typename T>
    void Values(const std::vector<T>& values) {
        Bytes(values.data(), values.size() * sizeof(T));
    }
    template <typename T>
    void Value(const T& value) {
        Bytes(&value, sizeof(T));
    }
    std::string Text() const {
        char text[17];
        std::snprintf(text, sizeof text, "%016llx", static_cast<unsigned long long>(value_));
        return text;
    }

   private:
    uint64_t value_ = 0xcbf29ce484222325ull;
};

std::string HashOf(const Scene& scene, const Options& options) {
    Hash hash;
    hash.Value(kFormat);
    for (const Mesh& mesh : scene.meshes)
        hash.Values(mesh.position), hash.Values(mesh.normal), hash.Values(mesh.index),
            hash.Value(mesh.material);
    for (const Material& material : scene.materials)
        hash.Value(material.albedo), hash.Value(material.glow);
    hash.Value(scene.sun.to), hash.Value(scene.sun.radius), hash.Value(scene.sun.irradiance);
    hash.Values(scene.sky.texels);
    const Camera& camera = scene.camera;
    hash.Value(camera.from), hash.Value(camera.at), hash.Value(camera.fov),
        hash.Value(camera.width), hash.Value(camera.height);
    hash.Value(options.paths), hash.Value(options.seed);
    for (const Texture& texture : scene.textures) hash.Values(texture.texels);
    if (!scene.textures.empty())
        for (const Material& material : scene.materials) hash.Value(material.texture), hash.Value(material.cutout);
    return hash.Text();
}

// The pixels that show a surface: only these are traced, and `pixel` says where each goes.
class Picture {
   public:
    Picture(const Scene& scene, Tracer& tracer)
        : width_(scene.camera.width), height_(scene.camera.height) {
        std::vector<uint8_t>     seen;
        const std::vector<Place> all = tracer.Look(scene.camera, seen);
        for (size_t i = 0; i < all.size(); ++i) {
            if (!seen[i]) continue;
            ranges.push_back({static_cast<uint32_t>(places.size()), 1});
            places.push_back(all[i]);
            pixel_.push_back(i);
        }
    }

    // `write(i, out)` fills the `channels` numbers of surface pixel `i`; what shows no surface
    // stays 0.
    template <typename Write>
    void Save(const std::filesystem::path& path, int channels, const Write& write) const {
        std::vector<float> values(static_cast<size_t>(width_) * height_ * channels, 0.0f);
        for (size_t i = 0; i < places.size(); ++i) write(i, &values[pixel_[i] * channels]);
        light_score::WriteLayer(path.string(), values, width_, height_, channels);
    }

    std::vector<Place> places;
    std::vector<Range> ranges;

   private:
    int                 width_, height_;
    std::vector<size_t> pixel_;
};

void Put(float* out, const glm::vec3& value) {
    out[0] = value.x, out[1] = value.y, out[2] = value.z;
}

void SaveLight(const Picture& picture, Tracer& tracer, const TraceAsk& ask,
               const std::filesystem::path& path) {
    const std::vector<Traced> light = tracer.Trace(picture.places, picture.ranges, ask);
    picture.Save(path, 6, [&](size_t i, float* out) {
        Put(out, light[i].arriving.light), Put(out + 3, light[i].error);
    });
}

struct Stood {
    uint32_t  mesh = 0;
    glm::vec3 albedo{0.0f};
    bool     contact = false;
};

glm::vec3 AlbedoAt(const Scene& scene, const Hit& hit) {
    const Mesh&     mesh     = scene.meshes[hit.mesh];
    const Material& material = scene.materials[mesh.material];
    if (material.texture < 0) return material.albedo;
    const uint32_t* corner = &mesh.index[hit.triangle * size_t{3}];
    const glm::vec2 uv     = mesh.uv[corner[0]] * (1.0f - hit.u - hit.v) + mesh.uv[corner[1]] * hit.u +
                         mesh.uv[corner[2]] * hit.v;
    return material.albedo * glm::vec3(scene.textures[material.texture].At(uv));
}

// Which mesh each pixel shows and its colour, and whether only what stands within kContactTo keeps the sun's
// middle from it.
std::vector<Stood> LookAround(const Scene& scene, const Picture& picture) {
    const Bvh           bvh(scene);
    const glm::dvec3    eye(scene.camera.from), sun(glm::normalize(scene.sun.to));
    std::vector<Stood>  stood(picture.places.size());
    std::vector<size_t> each(stood.size());
    std::iota(each.begin(), each.end(), size_t{0});
    std::for_each(std::execution::par, each.begin(), each.end(), [&](size_t i) {
        const glm::dvec3 at(picture.places[i].at),
            away = at - eye, from = at + kOffSurface * glm::dvec3(picture.places[i].normal);
        const double distance = glm::length(away);
        Hit          hit;
        if (bvh.Closest(eye, away / distance, 0.0, distance + kOffSurface, hit))
            stood[i].mesh = hit.mesh, stood[i].albedo = AlbedoAt(scene, hit);
        stood[i].contact = bvh.Blocked(from, sun, kContactFrom, kContactTo) &&
                           !bvh.Blocked(from, sun, kContactTo, kFar);
    });
    return stood;
}

void SaveSurfaces(const Scene& scene, const Picture& picture, const std::vector<Share>& shares,
                  const std::filesystem::path& folder) {
    const std::vector<Stood> stood  = LookAround(scene, picture);
    const glm::vec3          toSun  = glm::normalize(scene.sun.to);
    picture.Save(folder / "albedo.bin", 3, [&](size_t i, float* out) {
        Put(out, stood[i].albedo);
    });
    picture.Save(folder / "normal.bin", 3,
                 [&](size_t i, float* out) { Put(out, picture.places[i].normal); });
    picture.Save(folder / "place.bin", 3,
                 [&](size_t i, float* out) { Put(out, picture.places[i].at); });
    picture.Save(folder / "mesh.bin", 1,
                 [&](size_t i, float* out) { *out = static_cast<float>(stood[i].mesh + 1); });
    picture.Save(folder / "sun.bin", 3, [&](size_t i, float* out) {
        Put(out, {std::max(glm::dot(picture.places[i].normal, toSun), 0.0f), shares[i].share,
                  stood[i].contact ? 1.0f : 0.0f});
    });
    Scene white          = scene;
    white.sun.irradiance = glm::vec3(0.0f);
    light_score::SetUniformSky(white, glm::vec3(1.0f));
    Tracer     tracer(white);
    const auto open = tracer.Trace(picture.places, picture.ranges,
                                   {.paths = kOpenPaths, .straight = false, .surfaces = false});
    picture.Save(folder / "open.bin", 1,
                 [&](size_t i, float* out) { *out = open[i].arriving.light.y; });
}

std::string Json(const glm::vec3& v) {
    char text[80];
    std::snprintf(text, sizeof text, "[%.7g, %.7g, %.7g]", v.x, v.y, v.z);
    return text;
}

// The scene asked for, looked at by the camera asked for.
Scene SceneOf(const Options& options) {
    if (options.scene.empty()) {
        const auto camera = light_score::BenchCamera(options.camera, options.width, options.height);
        if (!camera) throw std::runtime_error("no camera " + options.camera);
        Scene scene  = light_score::Bench();
        scene.camera = *camera;
        return scene;
    }
    light_score::PlacedScene read  = light_score::ReadPlaced(options.scene);
    const auto               found = read.cameras.find(options.camera);
    if (found == read.cameras.end()) throw std::runtime_error("no camera " + options.camera);
    read.scene.camera        = found->second;
    read.scene.camera.width  = options.width;
    read.scene.camera.height = options.height;
    return std::move(read.scene);
}

struct Lit {
    double             seconds = 0.0;  // on the card
    std::vector<Share> shares;         // of the sun
};

// The light that comes straight and the light off surfaces, one tracer at a time: the card may not
// hold a large scene twice.
Lit SaveParts(const Scene& scene, const Picture& picture, const Options& options,
              const std::filesystem::path& folder) {
    const TraceAsk straight{
        .paths = options.paths, .seed = options.seed, .sky = false, .surfaces = false};
    const TraceAsk sky{
        .paths = options.paths, .seed = options.seed, .straight = false, .surfaces = false};
    const TraceAsk surfaces{
        .paths = options.paths, .seed = options.seed, .straight = false, .sky = false};
    Lit lit;
    {
        Scene noSky = scene;
        light_score::SetUniformSky(noSky, glm::vec3(0.0f));
        Tracer sunlit(noSky);
        noSky = {};
        SaveLight(picture, sunlit, straight, folder / "sun_straight.bin");
        SaveLight(picture, sunlit, surfaces, folder / "sun_bounce.bin");
        lit.shares  = sunlit.Shares(picture.places, picture.ranges, kSun, kSunRays);
        lit.seconds = sunlit.Spending().seconds;
    }
    Scene noSun          = scene;
    noSun.sun.irradiance = glm::vec3(0.0f);
    Tracer skylit(noSun);
    SaveLight(picture, skylit, sky, folder / "sky_straight.bin");
    SaveLight(picture, skylit, surfaces, folder / "sky_bounce.bin");
    lit.seconds += skylit.Spending().seconds;
    return lit;
}

Picture LookAt(const Scene& scene) {
    Tracer tracer(scene);
    return Picture(scene, tracer);
}

int Trace(const Options& options) {
    const Scene scene = SceneOf(options);

    const std::string           hash   = HashOf(scene, options);
    const std::filesystem::path folder = std::filesystem::path(options.folder) / hash;
    if (std::filesystem::exists(folder / "reference.json")) {
        std::printf("%s\n", folder.generic_string().c_str());
        return 0;
    }
    std::filesystem::create_directories(folder);
    const auto started = std::chrono::steady_clock::now();

    const Picture picture = LookAt(scene);
    const Lit     lit     = SaveParts(scene, picture, options, folder);
    SaveSurfaces(scene, picture, lit.shares, folder);

    const double wall =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::ofstream file(folder / "reference.json", std::ios::binary);
    file << "{\"scene\": \"" << scene.name << "\", \"camera\": \"" << options.camera
         << "\", \"hash\": \"" << hash << "\", \"paths\": " << options.paths
         << ", \"seed\": " << options.seed << ", \"card_seconds\": " << lit.seconds
         << ", \"seconds\": " << wall << ", \"sky\": " << Json(scene.SkyAt({0, 1, 0}))
         << ", \"sun\": " << Json(scene.sun.irradiance) << ", \"to_sun\": " << Json(scene.sun.to)
         << ", \"from\": " << Json(scene.camera.from) << ", \"at\": " << Json(scene.camera.at)
         << ", \"fov\": " << scene.camera.fov << "}\n";
    if (!file) throw std::runtime_error("cannot write in " + folder.string());
    std::printf("%s\n", folder.generic_string().c_str());
    return 0;
}

int Export(const std::string& path, const std::string& what) {
    Scene scene = light_score::Bench();
    if (what == "plate") {
        scene.meshes.resize(1);
        scene.materials[scene.meshes.front().material].albedo = glm::vec3(0.5f);
    } else if (what == "black") {
        for (Material& material : scene.materials) material.albedo = glm::vec3(0.0f);
    } else if (what != "bench") {
        throw std::runtime_error("no meshes called " + what);
    }
    light_score::WriteGltf(scene, path);
    return 0;
}

Options Read(int count, char** words) {
    if (count < 3) throw std::runtime_error("trace needs a folder");
    Options options{.folder = words[2]};
    for (int i = 3; i + 1 < count; i += 2) {
        const std::string name = words[i], value = words[i + 1];
        if (name == "--camera")
            options.camera = value;
        else if (name == "--scene")
            options.scene = value;
        else if (name == "--paths")
            options.paths = static_cast<uint32_t>(std::stoul(value));
        else if (name == "--seed")
            options.seed = static_cast<uint32_t>(std::stoul(value));
        else if (name != "--size" ||
                 std::sscanf(value.c_str(), "%dx%d", &options.width, &options.height) != 2)
            throw std::runtime_error("what is " + name + " " + value);
    }
    return options;
}

}  // namespace

int main(int count, char** words) try {
    if (count > 1 && !std::strcmp(words[1], "check")) return Check();
    if (count > 1 && !std::strcmp(words[1], "trace")) return Trace(Read(count, words));
    if (count > 2 && !std::strcmp(words[1], "export"))
        return Export(words[2], count > 3 ? words[3] : "bench");
    std::fprintf(stderr,
                 "light_reference check | export <file.gltf> [bench|black|plate] | trace <folder> "
                 "[--camera sun|shade|close] [--scene file] [--size WxH] [--paths N] [--seed N]\n");
    return 2;
} catch (const std::exception& error) {
    std::fprintf(stderr, "light_reference: %s\n", error.what());
    return 1;
}
