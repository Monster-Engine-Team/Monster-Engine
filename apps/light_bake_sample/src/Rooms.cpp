#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <random>

#include "Checks.h"
#include "OffScreen.h"
#include "Viewer.h"
#include "engine/lightbake/LightBake.h"
#include "engine/lightbake/Surroundings.h"
#include "engine/renderer/BakedLight.h"
#include "engine/renderer/PBRMaterial.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/resources/MaterialManager.h"

namespace sample {
namespace {
using namespace se::bake;

// Only the receiver is visible to the camera. This lets us inspect light under a cover without
// removing the cover from either tracer. All positions, including the camera, are in metres.
void Quad(Scene& scene, vec3 a, vec3 u, vec3 v, vec3 colour = vec3(0), vec3 glow = vec3(0)) {
    const bool receiver = scene.meshes.empty();
    Mesh&      m        = scene.meshes.emplace_back();
    m.name              = receiver ? "receiver" : "screen";
    m.material          = scene.Add(Material{.name = m.name, .albedo = colour, .glow = glow});
    m.mapped            = receiver;
    m.position          = {a, a + u, a + u + v, a + v};
    m.normal.assign(4, glm::normalize(glm::cross(u, v)));
    m.uv    = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    m.index = {0, 1, 2, 0, 2, 3};
}

Scene Room(const std::string& name) {
    Scene scene;
    scene.name   = name;
    scene.camera = {{0, 0, 1.5f}, {0, 0, 0}, 40, 640, 360};
    Quad(scene, {-1.125f, -0.625f, 0}, {2.25f, 0, 0}, {0, 1.25f, 0}, vec3(1));
    scene.lamps.push_back({{-.5f, .125f, .75f}, .0625f, {144, 112, 80}});
    if (name == "sky") {
        scene.lamps.clear();
        scene.SkyOf([](const vec3&) { return vec3(1); });
    } else if (name == "panel") {
        scene.lamps.clear();
        Quad(scene, {-.25f, -.25f, .75f}, {0, .5f, 0}, {.5f, 0, 0}, vec3(0), {6, 3, 1});
    } else if (name == "bounce") {
        Quad(scene, {-1, -.75f, 1}, {0, 1.5f, 0}, {2, 0, 0}, {.75f, .35f, .125f});
    } else if (name == "reverse") {
        Quad(scene, {0, -1, 0}, {0, 2, 0}, {0, 0, 1});
    } else if (name == "wall" || name == "diagonal" || name == "short" || name == "solid") {
        const float slope = name == "diagonal" ? .25f : 0;
        Quad(scene, {-slope, -1, 0}, {0, 0, name == "short" ? .375f : 1.0f}, {2 * slope, 2, 0});
        if (name == "solid") Quad(scene, {.01f, -1, 0}, {0, 2, 0}, {0, 0, 1});
    } else if (name == "slit") {
        for (float left : {-2.0625f, .0625f}) Quad(scene, {left, -1, .25f}, {0, 2, 0}, {2, 0, 0});
    } else if (name != "lamp") {
        Quad(scene, {-2, -1, 1.0f / 1024}, {0, 2, 0}, {4, 0, 0});
        if (name == "remote") Quad(scene, {32, -1, -2}, {4096, 0, 0}, {0, 2, 0});
        if (name == "translated" || name == "distant") {
            const vec3 move(name == "distant" ? 8192.f : 2048.f, 0, 0);
            for (Mesh& m : scene.meshes)
                for (vec3& p : m.position) p += move;
            scene.camera.from += move;
            scene.camera.at += move;
            scene.lamps.front().at += move;
        }
    }
    return scene;
}

// A surface finer than the map's texels, each triangle with corners of its own as many models have them.
Scene Stones() {
    Scene scene;
    scene.camera = {{0, 0, 1.5f}, {0, 0, 0}, 40, 640, 360};
    scene.SkyOf([](const vec3&) { return vec3(1); });
    Mesh& mesh    = scene.meshes.emplace_back();
    mesh.name     = "receiver";
    mesh.smooth   = true;
    mesh.material = scene.Add(Material{.name = mesh.name, .albedo = vec3(.5f)});
    constexpr int   kColumns = 112, kRows = 62;
    constexpr float kStep = .02f, kHeight = .03f, kTurns = 14.0f;
    const auto corner = [&](int x, int y) {
        const float u = (float(x) - kColumns * .5f) * kStep, v = (float(y) - kRows * .5f) * kStep;
        mesh.index.push_back(static_cast<uint32_t>(mesh.position.size()));
        mesh.position.push_back({u, v, kHeight * std::sin(kTurns * u) * std::sin(kTurns * v)});
        mesh.normal.push_back(glm::normalize(vec3(-kHeight * kTurns * std::cos(kTurns * u) * std::sin(kTurns * v), -kHeight * kTurns * std::sin(kTurns * u) * std::cos(kTurns * v), 1)));
        mesh.uv.push_back({float(x) / kColumns, float(y) / kRows});
    };
    for (int y = 0; y < kRows; ++y)
        for (int x = 0; x < kColumns; ++x)
            for (const auto& [dx, dy] : {std::pair{0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1}}) corner(x + dx, y + dy);
    Quad(scene, {-.3f, -2, .5f}, {0, 4, 0}, {2, 0, 0}, vec3(.4f));
    return scene;
}

// Leaves over the receiver, each a sheet that lets half the light through.
Scene Leaves() {
    constexpr int   kLeaves = 6000;
    constexpr float kSize = .07f;
    Scene scene;
    scene.camera = {{0, 0, 1.5f}, {0, 0, 0}, 40, 640, 360};
    scene.SkyOf([](const vec3&) { return vec3(1); });
    Quad(scene, {-1.125f, -0.625f, 0}, {2.25f, 0, 0}, {0, 1.25f, 0}, vec3(1));
    Mesh mesh{.name = "leaves", .mapped = false};
    mesh.material = scene.Add(Material{.name = mesh.name, .albedo = {.2f, .35f, .1f}, .through = .5f, .sheet = true});
    std::mt19937 random(7);
    const auto number = [&] { return static_cast<float>(random()) * 0x1p-32f; };
    for (int i = 0; i < kLeaves; ++i) {
        const vec3  at(5 * number() - 2.5f, 5 * number() - 2.5f, .15f + .85f * number());
        const float height = 2 * number() - 1, turn = 2 * glm::pi<float>() * number(), flat = std::sqrt(1 - height * height);
        const vec3  up(flat * std::cos(turn), flat * std::sin(turn), height);
        const vec3  x = glm::normalize(glm::cross(std::abs(height) < .9f ? vec3(0, 0, 1) : vec3(1, 0, 0), up)), y = glm::cross(up, x);
        const vec3  a = at + kSize * x, b = at + kSize * (-.5f * x + .866f * y), c = at + kSize * (-.5f * x - .866f * y);
        for (const vec3& p : {a, b, c}) {
            mesh.index.push_back(static_cast<uint32_t>(mesh.position.size()));
            mesh.position.push_back(p), mesh.normal.push_back(up), mesh.uv.push_back({0, 0});
        }
    }
    scene.meshes.push_back(std::move(mesh));
    return scene;
}

// A little light near by, and far off what has nearly all the glowing power and adds next to nothing.
Scene Embers() {
    Scene scene;
    scene.camera = {{0, 0, 1.5f}, {0, 0, 0}, 40, 640, 360};
    scene.SkyOf([](const vec3&) { return vec3(.5f); });
    Quad(scene, {-1.125f, -0.625f, 0}, {2.25f, 0, 0}, {0, 1.25f, 0}, vec3(1));
    Quad(scene, {-.75f, -.25f, .5f}, {0, .5f, 0}, {.5f, 0, 0}, vec3(0), {6, 3, 1});
    Quad(scene, {.45f, -1, .01f}, {0, 2, 0}, {0, 0, .4f}, vec3(.5f));
    for (int i = 0; i < 12; ++i) {
        const float turn = glm::radians(30.0f * float(i));
        Quad(scene, {20 * std::cos(turn), 20 * std::sin(turn), 2}, {-.5f * std::sin(turn), .5f * std::cos(turn), 0}, {0, 0, .5f}, vec3(0), {6, 3, 1});
    }
    return scene;
}

// Boxes and capped logs share the same vertices at their face boundaries. Caps have flat normals.
void Face(Mesh& mesh, vec3 a, vec3 b, vec3 c, vec3 d) {
    const auto i = static_cast<uint32_t>(mesh.position.size());
    mesh.position.insert(mesh.position.end(), {a, b, c, d});
    mesh.normal.insert(mesh.normal.end(), 4, glm::normalize(glm::cross(b - a, c - a)));
    mesh.uv.insert(mesh.uv.end(), {{0, 0}, {1, 0}, {1, 1}, {0, 1}});
    mesh.index.insert(mesh.index.end(), {i, i + 1, i + 2, i, i + 2, i + 3});
}

void Block(Scene& scene, vec3 low, vec3 high) {
    Mesh& mesh = scene.meshes.emplace_back();
    mesh.name  = "block";
    const vec3 x(high.x - low.x, 0, 0), y(0, high.y - low.y, 0), z(0, 0, high.z - low.z);
    const auto side = [&](vec3 a, vec3 u, vec3 v) { Face(mesh, a, a + u, a + u + v, a + v); };
    side(low, y, x);
    side(low + z, x, y);
    side(low, x, z);
    side(low + y, z, x);
    side(low, z, y);
    side(low + x, y, z);
}

void Log(Scene& scene, vec3 start, vec3 end, vec3 across) {
    constexpr int   sides  = 16;
    constexpr float radius = .14f;
    Mesh&           mesh   = scene.meshes.emplace_back();
    mesh.name              = "log";
    mesh.smooth            = true;
    const vec3 axis        = glm::normalize(end - start);
    const auto normal      = [&](int k) {
        const float angle = glm::radians(360.0f * float(k % sides) / sides);
        return vec3(0, std::cos(angle), 0) + across * std::sin(angle);
    };
    for (int k = 0; k < sides; ++k) {
        const vec3   n = normal(k), m = normal(k + 1);
        const vec3   a = start + radius * n, b = start + radius * m, c = end + radius * m,
                     d = end + radius * n;
        const size_t i = mesh.normal.size();
        Face(mesh, a, b, c, d);
        mesh.normal[i] = mesh.normal[i + 3] = n;
        mesh.normal[i + 1] = mesh.normal[i + 2] = m;
        const auto cap                          = [&](vec3 centre, vec3 p, vec3 q, vec3 facing) {
            const auto v = static_cast<uint32_t>(mesh.position.size());
            mesh.position.insert(mesh.position.end(), {centre, p, q});
            mesh.normal.insert(mesh.normal.end(), 3, facing);
            mesh.uv.insert(mesh.uv.end(), {{0, 0}, {1, 0}, {0, 1}});
            mesh.index.insert(mesh.index.end(), {v, v + 1, v + 2});
        };
        cap(start, b, a, -axis);
        cap(end, d, c, axis);
    }
}

Scene Cabin(const std::string& name) {
    Scene scene;
    scene.name   = name;
    scene.camera = {{0, 0, 1.375f}, {0, 0, 0}, 62, 640, 360};
    scene.Add(Material{.name = "timber", .albedo = {.48f, .32f, .18f}});
    scene.SkyOf([](const vec3&) { return vec3(1); });
    if (name == "thin") {
        // The outside probes are closer than the inside ones. A 1 cm skin must still stop the sky.
        for (int axis = 0; axis < 3; ++axis)
            for (float sign : {-1.f, 1.f}) {
                vec3 low(-1.9f), high(1.9f);
                low[axis]  = sign * 1.625f - .005f;
                high[axis] = sign * 1.625f + .005f;
                Block(scene, low, high);
            }
        return scene;
    }
    const bool window = name == "window" || name == "lantern";
    for (int row = 0; row < 10; ++row) {
        const float y     = -1.125f + .25f * row;
        const auto  front = [&](float a, float b) {
            Log(scene, {a, y, -1.75f}, {b, y, -1.75f}, {0, 0, 1});
        };
        if (window && row >= 4 && row < 8) {
            front(-2.25f, -.5f);
            front(.5f, 2.25f);
        } else if (name == "crack" && row == 5) {
            front(-2.25f, -.025f);
            front(.025f, 2.25f);
        } else {
            front(-2.25f, 2.25f);
        }
        for (float x : {-2.f, 2.f}) Log(scene, {x, y, -2}, {x, y, 2}, {-1, 0, 0});
    }
    Block(scene, {-2.25f, -1.45f, -2}, {2.25f, -1.245f, 2});
    Block(scene, {-2.25f, 1.245f, -2}, {2.25f, 1.45f, 2});
    Block(scene, {-2.25f, -1.3f, 1.65f}, {2.25f, 1.3f, 1.85f});
    Block(scene, {-2.05f, .91f, -.75f}, {2.05f, 1.12f, -.55f});
    Block(scene, {-1.42f, -1.25f, -1.55f}, {-.76f, -.71f, -.95f});
    Block(scene, {.68f, -1.25f, -1.53f}, {1.55f, -.84f, -1.09f});
    if (window) {
        for (float x : {-.5f, .5f})
            Block(scene, {x - .045f, -.3f, -1.92f}, {x + .045f, .8f, -1.57f});
        for (float y : {-.25f, .75f})
            Block(scene, {-.55f, y - .045f, -1.93f}, {.55f, y + .045f, -1.56f});
        Block(scene, {-.02f, -.25f, -1.77f}, {.02f, .75f, -1.7f});
        Block(scene, {-.5f, .23f, -1.78f}, {.5f, .27f, -1.69f});
    }
    // An exterior receiver behind the openings keeps every camera ray on a surface.
    if (window || name == "crack") Block(scene, {-1, -.65f, -3}, {1, 1.3f, -2.95f});
    if (name == "lantern") scene.lamps.push_back({{-1.1f, -.42f, -1.21f}, .0625f, {80, 44, 18}});
    return scene;
}

// Write the original triangles, before any cutting or atlas placement. Round-trip every float.
bool Export(const Scene& scene, const std::string& path, bool straight) {
    std::ofstream out(path);
    out << std::setprecision(std::numeric_limits<float>::max_digits10);
    const auto write = [&](vec3 v) { out << ' ' << v.x << ' ' << v.y << ' ' << v.z; };
    out << scene.camera.width << ' ' << scene.camera.height << ' ' << scene.camera.fov << ' '
        << straight;
    write(scene.camera.from);
    write(scene.SkyAt({0, 1, 0}));
    out << '\n';
    for (const Lamp& l : scene.lamps) {
        out << "lamp " << l.radius;
        write(l.at);
        write(l.radiance);
        out << '\n';
    }
    for (const Mesh& m : scene.meshes) {
        out << (m.mapped ? "receiver" : "screen") << ' ' << m.smooth << ' ' << m.position.size() << ' ' << scene.materials[m.material].through;
        write(scene.materials[m.material].albedo);
        write(scene.materials[m.material].glow);
        for (vec3 p : m.position) write(p);
        if (m.smooth)
            for (vec3 n : m.normal) write(n);
        for (uint32_t i : m.index) out << ' ' << i;
        out << '\n';
    }
    out.close();
    return out.good();
}
}  // namespace

int BakeRooms(const std::string& directory, const std::string& group, const std::string& mode) {
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    std::ofstream names(directory + "/rooms.txt");
    if (error || !names) return std::printf("cannot write to %s\n", directory.c_str()), 1;
    const std::vector<std::string> rooms  = {"lamp",    "sky",    "panel",      "bounce", "wall",
                                             "reverse", "solid",  "diagonal",   "short",  "slit",
                                             "covered", "remote", "translated", "distant"};
    const std::vector<std::string> houses = {"sealed", "crack", "window", "lantern"};
    const std::vector<std::string> costs  = {"stones", "stones_soup", "leaves", "embers"};
    for (const auto& name : group == "--rooms" ? rooms : group == "--costs" ? costs : houses) {
        if (group == "--window" && name != "window") continue;
        Scene scene = name.starts_with("stones") ? Stones() : name.starts_with("leaves") ? Leaves() : name == "embers" ? Embers() : group == "--rooms" ? Room(name) : Cabin(name);
        if (name == "stones") JoinVertices(scene.meshes.front());
        const std::string path  = directory + "/" + name;
        BakeSettings      settings;
        settings.straight = scene.name != "bounce";
        if (mode == "--draft") {
            settings.texelsPerMetre = 10;
            settings.paths          = 64;
            settings.firstPaths     = 16;
            settings.levels         = 0;
        }
        if (mode == "--full-paths") settings.firstPaths = 0;
        if (mode == "--fine") {
            settings.paths *= 4;
            settings.firstPaths *= 4;
            settings.mostPaths *= 4;
            settings.noise *= .5f;
        }
        se::BakedScene baked;
        BakeReport     report;
        if (!Bake(scene, settings, baked, report))
            return std::printf("%s: %s\n", name.c_str(), report.failed.c_str()), 1;
        if (!se::WriteBakedScene(baked, path + ".bake") ||
            !Export(scene, path + ".room", settings.straight))
            return std::printf("cannot export %s\n", path.c_str()), 1;
        names << name << '\n';
        std::printf("%s %dx%d", name.c_str(), baked.width, baked.height);
        for (const auto& step : report.steps)
            std::printf(" %s %.4f", step.name.c_str(), step.seconds);
        std::printf("\n");
    }
    names.close();
    return names.good() ? 0 : 1;
}

int ProbeRooms(se::SceneRenderer& renderer, const std::string& directory, const std::string& surfaces) {
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    std::ofstream names(directory + "/rooms.txt");
    if (error || !names) return 1;
    renderer.SetScreenProbeGi(false);
    renderer.SetSSAOEnabled(false);
    renderer.SetOcclusionCullingEnabled(false);
    renderer.ClearDirectionalLight();
    renderer.SetAmbientStrength(1.0f);
    se::IBLData sky{};
    sky.SkyColor = sky.GroundColor = vec3(1);
    sky.AmbientFloorCut            = 1;
    renderer.SetEnvironmentLighting(sky);
    auto shading           = se::MaterialManager::CreateMaterial(se::MaterialManager::GetShader(
        "ModelShader", "assets/shaders/core/model.vert", "assets/shaders/core/model.frag"));
    auto white             = std::make_shared<se::TextureMaterial>();
    white->BaseColor       = vec4(1);
    white->RoughnessFactor = 1;
    white->SpecularWeight  = 0;
    for (const std::string name : {"sky", "sealed", "window", "thin", "crack"}) {
        if (!surfaces.empty() && name == "sky") continue;
        const Scene    scene = name == "sky" ? Room(name) : Cabin(name);
        se::BakedScene geometry;
        geometry.from = scene.camera.from;
        geometry.at   = scene.camera.at;
        geometry.fov  = scene.camera.fov;
        ::Camera camera;
        sample::Place(camera, geometry);
        std::vector<std::shared_ptr<se::VertexArray>> meshes;
        for (const Mesh& m : scene.meshes) {
            se::BakedMesh mesh;
            mesh.position = m.position;
            mesh.normal   = m.normal;
            mesh.uv       = m.uv;
            mesh.index    = m.index;
            mesh.lightUv.assign(m.position.size(), vec2(-1));
            meshes.push_back(se::MakeBakedMesh(geometry, mesh));
        }
        std::vector<se::ProbeBrick> bricks;
        std::vector<std::shared_ptr<se::VertexArray>> mapped;
        auto lit = std::make_shared<se::TextureMaterial>(*white);
        if (!surfaces.empty()) {
            auto& brick = bricks.emplace_back();
            brick.halfSize = name == "thin" ? vec3(1.62f) : vec3(1.87f, 1.245f, 1.60f);
            brick.count = glm::ivec3(10, 7, 9);
            BakeReport report;
            if (!BakeProbeBricks(scene, bricks, false, 8192, report) ||
                (name == "sealed" && !BakeProbeBricks(Cabin("window"), bricks, true, 8192, report)))
                return std::printf("Local bake: %s\n", report.failed.c_str()), 1;
            if (name != "thin") {
                se::BakedScene atlas;
                if (!se::ReadBakedScene(surfaces + "/" + name + ".bake", atlas)) return 1;
                se::PutBakedLight(*lit, se::MakeBakedLight(atlas, false));
                for (const auto& part : atlas.meshes) mapped.push_back(se::MakeBakedMesh(atlas, part));
            }
        }
        const vec3 shift(.32f, -.21f, .51f);
        for (const std::string grid : {"125", "250", "shift", "dense", "tile8"}) {
            const bool hybrid = !bricks.empty();
            const bool atlas = hybrid && (grid == "shift" || grid == "tile8");
            const float opening = grid == "250" ? 0.5f : grid == "dense" || grid == "tile8" ? 1.0f : 0.0f;
            if (hybrid && ((atlas && mapped.empty()) || (name != "sealed" && opening > 0.0f))) continue;
            const std::string state = atlas ? "surface" : "local";
            const std::string label = name + "_" + (hybrid ? state + std::to_string(int(opening * 100)) : grid), path = directory + "/" + label;
            const float       spacing = hybrid ? 1.25f : grid == "dense" ? .625f : grid == "250" ? 2.5f : 1.25f;
            const int         radius  = !hybrid && grid == "dense" ? 4 : 2;
            const vec3        first = vec3(-radius * spacing) + (!hybrid && grid == "shift" ? shift : vec3(0));
            ProbeSettings     settings{.first   = first,
                                       .spacing = vec3(spacing),
                                       .count   = glm::ivec3(2 * radius + 1),
                                       .open    = true,
                                       .tile    = !hybrid && grid == "tile8" ? 8 : 16};
            BakedProbes       probes;
            BakeReport        report;
            if (!BakeProbes(scene, settings, probes, report))
                return std::printf("%s\n", report.failed.c_str()), 1;
            se::SceneRenderer::LightProbeVolume v;
            v.Min    = probes.min;
            v.Max    = probes.max;
            v.CountX = v.CountY = v.CountZ = settings.count.x;
            v.NormalOffset                 = .06f;
            v.Red                          = std::move(probes.red);
            v.Green                        = std::move(probes.green);
            v.Blue                         = std::move(probes.blue);
            v.Sky                          = std::move(probes.sky);
            v.SkyOpen                      = probes.skyOpen;
            v.ReachMax                     = probes.farthest;
            v.ReachTile                    = probes.tile;
            v.ReachPerRow                  = v.CountX;
            v.ReachWidth                   = v.ReachPerRow * probes.tile;
            v.ReachHeight                  = v.CountY * v.CountZ * probes.tile;
            v.Reach.resize(probes.reach.size());
            for (int y = 0; y < v.ReachHeight; ++y)
                for (int x = 0; x < v.ReachPerRow; ++x) {
                    const int  probe  = (y / probes.tile) * v.ReachPerRow + x;
                    const auto source = probes.reach.begin() +
                                        (probe * probes.tile + y % probes.tile) * probes.tile * 2;
                    std::copy_n(source, probes.tile * 2,
                                v.Reach.begin() + (y * v.ReachWidth + x * probes.tile) * 2);
                }
            renderer.SetLightProbes(v, bricks);
            if (hybrid) renderer.SetProbeBlend(0, opening);
            Picture picture = DrawOffScreen(renderer, camera, 640, 360, 4, [&] {
                for (const auto& mesh : (atlas ? mapped : meshes))
                    renderer.Submit(mesh, shading, glm::mat4(1), true, true, 6.0f, atlas ? lit : white);
            });
            renderer.ClearLightProbes();
            for (vec3& p : picture.pixels) p /= renderer.GetPreExposure();
            std::ofstream file(path + ".f32", std::ios::binary);
            file.write(reinterpret_cast<const char*>(picture.pixels.data()),
                       picture.pixels.size() * sizeof(vec3));
            file.close();
            if (!file || !Export(scene, path + ".room", true)) return 1;
            names << label << '\n';
        }
    }
    names.close();
    return names.good() ? 0 : 1;
}
}  // namespace sample
