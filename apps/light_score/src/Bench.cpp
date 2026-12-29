#include "Bench.h"

#include <array>
#include <cmath>
#include <gtc/matrix_transform.hpp>
#include <numbers>

#include "engine/lightbake/Light.h"

namespace light_score {
namespace {

using glm::vec3;
using glm::vec4;
using se::bake::Mesh;
using se::bake::Scene;

constexpr float kPi           = std::numbers::pi_v<float>;
constexpr int   kRound        = 64;  // segments round a sphere or a cylinder
constexpr float kSunLuminance = 100.0f, kSkyIrradiance = 20.0f;

// Centre and radius.
constexpr std::array kStones = {
    vec4{3.150000f, 0.169510f, 2.300000f, 0.226014f},
    vec4{2.974533f, 0.146845f, 2.782091f, 0.195793f},
    vec4{2.530236f, 0.171253f, 3.038606f, 0.228337f},
    vec4{2.025000f, 0.124244f, 2.949519f, 0.165659f},
    vec4{1.695231f, 0.151886f, 2.556515f, 0.202515f},
    vec4{1.695231f, 0.139766f, 2.043485f, 0.186354f},
    vec4{2.025000f, 0.162100f, 1.650481f, 0.216133f},
    vec4{2.530236f, 0.129163f, 1.561394f, 0.172217f},
    vec4{2.974533f, 0.165761f, 1.817909f, 0.221014f},
};
constexpr std::array kLeaves = {
    vec4{4.441772f, 5.064767f, -0.924374f, 0.600674f},
    vec4{4.710547f, 3.854818f, -0.247271f, 0.789127f},
    vec4{5.301802f, 4.669067f, -3.380647f, 0.696703f},
    vec4{3.527985f, 5.166132f, -2.610059f, 0.624254f},
    vec4{2.370396f, 4.897843f, -3.392056f, 0.572478f},
    vec4{2.081940f, 4.659414f, -2.289827f, 0.778687f},
    vec4{5.185216f, 5.025099f, -1.493143f, 0.622104f},
    vec4{3.220145f, 4.341543f, -2.703332f, 0.516776f},
    vec4{5.050967f, 4.403221f, -3.107197f, 0.527473f},
    vec4{1.615762f, 4.733454f, -4.631815f, 0.708816f},
    vec4{1.693596f, 4.697893f, -4.041422f, 0.737094f},
    vec4{1.831373f, 4.909323f, -3.725854f, 0.790354f},
    vec4{3.571469f, 4.653280f, -4.330584f, 0.557575f},
    vec4{2.860793f, 5.641462f, -4.326802f, 0.756752f},
    vec4{2.516479f, 4.202999f, -3.285813f, 0.725705f},
    vec4{0.939756f, 6.339486f, -4.636445f, 0.474996f},
    vec4{4.052270f, 4.669201f, -3.437924f, 0.480859f},
    vec4{1.951220f, 3.718029f, -6.408939f, 0.567419f},
    vec4{5.721961f, 5.458590f, 3.026221f, 0.472183f},
    vec4{6.809040f, 4.476961f, 0.447471f, 0.618353f},
    vec4{4.321014f, 4.355078f, -0.593111f, 0.625115f},
    vec4{5.097486f, 5.775488f, 0.753020f, 0.501264f},
    vec4{6.937435f, 5.262679f, 0.562667f, 0.628724f},
    vec4{5.679051f, 5.653705f, 1.383086f, 0.549684f},
    vec4{6.598829f, 4.518827f, 1.111023f, 0.734389f},
    vec4{7.147271f, 4.963034f, 0.783393f, 0.550147f},
    vec4{5.790290f, 4.722124f, 1.789785f, 0.642696f},
    vec4{-0.315872f, 5.207691f, -8.205120f, 0.658260f},
    vec4{0.428869f, 4.932119f, -4.242230f, 0.489540f},
    vec4{0.715807f, 5.337406f, -5.409820f, 0.573827f},
    vec4{0.468907f, 4.994682f, -5.275366f, 0.726306f},
    vec4{1.354500f, 5.326902f, -7.634912f, 0.787100f},
    vec4{-2.041339f, 4.717916f, -5.161163f, 0.795640f},
    vec4{1.833804f, 5.599682f, -6.554842f, 0.712751f},
    vec4{0.682833f, 4.297239f, -6.782330f, 0.582793f},
    vec4{1.211938f, 5.454269f, -7.242738f, 0.692594f},
    vec4{-7.777871f, 4.781758f, -4.630495f, 0.669910f},
    vec4{-7.126961f, 5.088609f, -5.552799f, 0.579834f},
    vec4{-7.204114f, 5.572890f, -5.101668f, 0.756098f},
    vec4{-7.053564f, 5.049977f, -7.974399f, 0.680897f},
    vec4{-5.334966f, 4.904442f, -5.437834f, 0.687184f},
    vec4{-5.676202f, 5.601977f, -4.327965f, 0.456854f},
    vec4{-5.559094f, 5.474841f, -6.229800f, 0.554402f},
    vec4{-6.830374f, 4.822776f, -4.236612f, 0.713268f},
    vec4{-9.933555f, 5.990172f, -3.962280f, 0.540148f},
    vec4{7.127603f, 5.058654f, -7.284394f, 0.761427f},
    vec4{7.269803f, 4.652934f, -6.923119f, 0.697435f},
    vec4{8.606296f, 5.834515f, -5.497162f, 0.626315f},
    vec4{6.622097f, 5.402428f, -4.389064f, 0.782841f},
    vec4{8.674259f, 3.384031f, -6.340009f, 0.737448f},
    vec4{6.135013f, 3.838106f, -5.814326f, 0.731870f},
    vec4{7.024547f, 5.840724f, -6.779922f, 0.579976f},
    vec4{7.620405f, 5.064712f, -5.385064f, 0.720010f},
    vec4{9.345780f, 6.444538f, -5.453882f, 0.635541f},
    vec4{3.023899f, 4.371938f, -7.990752f, 0.539598f},
    vec4{4.156326f, 4.903534f, -7.504460f, 0.696843f},
    vec4{3.174524f, 5.685345f, -7.161707f, 0.774276f},
    vec4{5.495334f, 4.426526f, -8.251792f, 0.735654f},
    vec4{5.047122f, 4.893874f, -6.930217f, 0.595931f},
    vec4{4.299471f, 5.016205f, -6.797930f, 0.764091f},
    vec4{4.057721f, 4.956131f, -7.181264f, 0.689665f},
    vec4{6.134497f, 4.858741f, -6.711535f, 0.533560f},
    vec4{4.835017f, 5.011767f, -6.228081f, 0.774563f},
};
constexpr std::array kTrunks = {
    glm::vec2{4.2f, -2.5f},  glm::vec2{2.2f, -4.5f}, glm::vec2{5.8f, 0.6f}, glm::vec2{0.6f, -6.5f},
    glm::vec2{-7.0f, -5.0f}, glm::vec2{7.5f, -6.0f}, glm::vec2{4.2f, -8.0f}};

void Quad(Mesh& mesh, const vec3& centre, const vec3& right, const vec3& up) {
    const auto first  = static_cast<uint32_t>(mesh.position.size());
    const vec3 normal = glm::normalize(glm::cross(right, up));
    for (const glm::vec2 corner :
         {glm::vec2(-1, -1), glm::vec2(1, -1), glm::vec2(1, 1), glm::vec2(-1, 1)}) {
        mesh.position.push_back(centre + right * corner.x + up * corner.y);
        mesh.normal.push_back(normal);
        mesh.uv.push_back(corner * 0.5f + 0.5f);
    }
    for (const uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) mesh.index.push_back(first + i);
}

void Add(Scene& scene, Mesh mesh, const char* name, int material) {
    mesh.name     = name;
    mesh.material = material;
    scene.meshes.push_back(std::move(mesh));
}

Mesh Box(const vec3& centre, const vec3& size, float degrees = 0.0f) {
    const glm::mat3 turn(glm::rotate(glm::mat4(1.0f), glm::radians(degrees), vec3(0, 1, 0)));
    const vec3      half = size * 0.5f;
    Mesh            mesh;
    for (int axis = 0; axis < 3; ++axis) {
        for (const float side : {-1.0f, 1.0f}) {
            vec3 out(0.0f), right(0.0f), up(0.0f);
            out[axis]             = side * half[axis];
            right[(axis + 1) % 3] = side * half[(axis + 1) % 3];
            up[(axis + 2) % 3]    = half[(axis + 2) % 3];
            Quad(mesh, centre + turn * out, turn * right, turn * up);
        }
    }
    return mesh;
}

// Rows of `kRound` + 1 vertices joined into a skin; every row goes round the same way. `shut`: the
// first row and the last are one point each, as a sphere's poles.
void Skin(Mesh& mesh, int rows, bool shut) {
    constexpr uint32_t kRow = kRound + 1;
    for (uint32_t row = 0; row + 1 < static_cast<uint32_t>(rows); ++row) {
        for (uint32_t i = 0; i < kRound; ++i) {
            const uint32_t a = row * kRow + i, b = a + 1, c = a + kRow, d = c + 1;
            if (!shut || row > 0) mesh.index.insert(mesh.index.end(), {a, c, b});
            if (!shut || row + 2 < static_cast<uint32_t>(rows))
                mesh.index.insert(mesh.index.end(), {b, c, d});
        }
    }
}

Mesh Sphere(const vec4& ball) {
    constexpr int kRows = kRound / 2 + 1;
    Mesh          mesh;
    mesh.smooth = true;
    for (int row = 0; row < kRows; ++row) {
        const float down = kPi * static_cast<float>(row) / (kRows - 1);
        for (int i = 0; i <= kRound; ++i) {
            const float around = 2.0f * kPi * static_cast<float>(i) / kRound;
            const vec3  out(std::sin(down) * std::sin(around), std::cos(down),
                            std::sin(down) * std::cos(around));
            mesh.position.push_back(vec3(ball) + out * ball.w);
            mesh.normal.push_back(out);
            mesh.uv.emplace_back(static_cast<float>(i) / kRound,
                                 static_cast<float>(row) / (kRows - 1));
        }
    }
    Skin(mesh, kRows, true);
    return mesh;
}

// Closed at both ends: a renderer that leaves out back faces would show a hole there.
Mesh Cylinder(const vec3& from, const vec3& to, float radius) {
    const vec3 along = glm::normalize(to - from);
    const vec3 side =
        glm::normalize(glm::cross(std::abs(along.y) < 0.9f ? vec3(0, 1, 0) : vec3(0, 0, 1), along));
    const vec3 other = glm::cross(along, side);
    const auto out   = [&](int i) {
        const float around = 2.0f * kPi * static_cast<float>(i) / kRound;
        return side * std::cos(around) + other * std::sin(around);
    };
    Mesh mesh;
    mesh.smooth = true;
    for (const vec3& end : {to, from}) {
        for (int i = 0; i <= kRound; ++i) {
            mesh.position.push_back(end + out(i) * radius);
            mesh.normal.push_back(out(i));
            mesh.uv.emplace_back(static_cast<float>(i) / kRound, end == to ? 1.0f : 0.0f);
        }
    }
    Skin(mesh, 2, false);
    for (const bool top : {true, false}) {
        const auto middle = static_cast<uint32_t>(mesh.position.size());
        for (int i = -1; i <= kRound; ++i) {
            mesh.position.push_back((top ? to : from) + (i < 0 ? vec3(0.0f) : out(i) * radius));
            mesh.normal.push_back(top ? along : -along);
            mesh.uv.emplace_back(0.5f, 0.5f);
        }
        for (uint32_t i = 1; i <= kRound; ++i)
            for (const uint32_t corner : {0u, top ? i : i + 1, top ? i + 1 : i})
                mesh.index.push_back(middle + corner);
    }
    return mesh;
}

vec3 OfLuminance(const vec3& colour, float luminance) {
    return colour * (luminance / se::bake::Luminance(colour));
}

void AddPorch(Scene& scene, int wood) {
    Add(scene, Box({-2.6f, 2.75f, -1.2f}, {4.4f, 0.15f, 3.6f}), "roof", wood);
    Add(scene, Box({-2.6f, 1.35f, -3.0f}, {4.4f, 2.7f, 0.15f}), "back wall", wood);
    Add(scene, Box({-4.8f, 1.35f, -1.2f}, {0.15f, 2.7f, 3.6f}), "side wall", wood);
    Add(scene, Box({-0.5f, 1.35f, 0.5f}, {0.18f, 2.7f, 0.18f}), "right post", wood);
    Add(scene, Box({-4.7f, 1.35f, 0.5f}, {0.18f, 2.7f, 0.18f}), "left post", wood);
    Add(scene, Box({-2.6f, 0.5f, -2.2f}, {2.6f, 0.12f, 0.6f}), "bench", wood);
    Add(scene, Box({-1.2f, 0.35f, -0.9f}, vec3(0.7f), 20.0f), "crate", wood);
}

}  // namespace

void SetUniformSky(Scene& scene, const vec3& radiance) {
    scene.sky.width = 8, scene.sky.height = 4;
    scene.sky.texels.assign(static_cast<size_t>(scene.sky.width) * scene.sky.height,
                            vec4(radiance, 1.0f));
}

Scene Bench() {
    Scene scene;
    scene.name       = "bench";
    const auto paint = [&](const char* name, const vec3& albedo) {
        return scene.Add(se::bake::Material{.name = name, .albedo = albedo});
    };
    const int wood  = paint("wood", {0.28f, 0.18f, 0.11f}),
              stone = paint("stone", {0.36f, 0.34f, 0.31f}),
              leaf  = paint("leaf", {0.09f, 0.13f, 0.05f});
    const int soil = paint("soil", {0.20f, 0.15f, 0.10f}), grey = paint("grey", vec3(0.18f));

    Mesh ground;
    Quad(ground, vec3(0.0f), {0, 0, 60}, {60, 0, 0});
    Add(scene, std::move(ground), "ground", soil);
    AddPorch(scene, wood);
    Add(scene, Cylinder({0.6f, 0.24f, 1.3f}, {3.6f, 0.24f, 0.2f}, 0.24f), "log", wood);
    Add(scene, Sphere({1.0f, 0.28f, 2.6f, 0.28f}), "ball in the sun", grey);
    Add(scene, Sphere({-2.2f, 0.28f, -0.4f, 0.28f}), "ball in the porch", grey);
    for (const vec4& ball : kStones) Add(scene, Sphere(ball), "stone", stone);
    for (const glm::vec2& at : kTrunks)
        Add(scene, Cylinder({at.x, 0.0f, at.y}, {at.x, 6.0f, at.y}, 0.2f), "trunk", wood);
    for (const vec4& ball : kLeaves) Add(scene, Sphere(ball), "leaves", leaf);

    scene.sun.to         = -glm::normalize(vec3(-0.55f, -0.64f, -0.54f));
    scene.sun.irradiance = OfLuminance({1.06f, 1.0f, 0.84f}, kSunLuminance);
    SetUniformSky(scene, OfLuminance({0.72f, 1.0f, 1.55f}, kSkyIrradiance / kPi));
    return scene;
}

std::optional<se::bake::Camera> BenchCamera(const std::string& name, int width, int height) {
    if (name == "sun")
        return se::bake::Camera{.from   = {1.2f, 1.65f, 7.2f},
                                .at     = {0.3f, 1.15f, 0.0f},
                                .fov    = 34.63f,
                                .width  = width,
                                .height = height};
    if (name == "shade")
        return se::bake::Camera{.from   = {-3.9f, 1.6f, 0.3f},
                                .at     = {-1.6f, 0.45f, -1.6f},
                                .fov    = 46.69f,
                                .width  = width,
                                .height = height};
    if (name == "close")
        return se::bake::Camera{.from   = {0.2f, 0.45f, 3.3f},
                                .at     = {0.9f, 0.06f, 2.5f},
                                .fov    = 35.0f,
                                .width  = width,
                                .height = height};
    return std::nullopt;
}

}  // namespace light_score
