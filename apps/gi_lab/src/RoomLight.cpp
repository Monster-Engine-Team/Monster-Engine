#include "RoomLight.h"

#include <glad/glad.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

#include "RoomShaders.h"
#include "WorldShaders.h"

namespace room {
namespace {

void Buffer(uint32_t& b, size_t bytes, const void* data) {
    if (!b) glGenBuffers(1, &b);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, b);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), data, GL_DYNAMIC_COPY);
}

void Image(uint32_t& t, uint32_t format, int width, int height) {
    if (t) glDeleteTextures(1, &t);
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexStorage2D(GL_TEXTURE_2D, 1, format, width, height);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}

uint32_t Program(const std::string& vert, const std::string& frag) {
    const uint32_t p = glCreateProgram();
    for (const auto& [type, text] : {std::pair{GL_VERTEX_SHADER, &vert}, std::pair{GL_FRAGMENT_SHADER, &frag}}) {
        const uint32_t s = glCreateShader(type);
        const char*    c = text->c_str();
        glShaderSource(s, 1, &c, nullptr), glCompileShader(s);
        int ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[2048];
            glGetShaderInfoLog(s, sizeof(log), nullptr, log), std::printf("SHADER FAILED: %s\n", log);
        }
        glAttachShader(p, s), glDeleteShader(s);
    }
    glLinkProgram(p);
    return p;
}

constexpr uint32_t kBetween = GL_SHADER_STORAGE_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT;

}  // namespace

RoomLight::RoomLight(int texels) {
    glGenBuffers(1, &block_);
    glBindBuffer(GL_UNIFORM_BUFFER, block_), glBufferData(GL_UNIFORM_BUFFER, sizeof(Block), nullptr, GL_DYNAMIC_DRAW);
    picture_ = Program(kPictureVert, std::string(kRoom) + kEye + kPicture);
    glGenVertexArrays(1, &none_);
    SetTexels(texels);
}

RoomLight::~RoomLight() {
    for (uint32_t* b : {&block_, &tiles_, &raw_, &fours_}) glDeleteBuffers(1, b);
    for (uint32_t* t : {&arrives_, &sends_, &seen_, &colour_, &shine_, &sum_})
        if (*t) glDeleteTextures(1, t);
    glDeleteProgram(picture_), glDeleteVertexArrays(1, &none_);
    Grid.Shutdown(), Marks.Release();
}

void RoomLight::SetTexels(int texels) {
    Rooms.Texels = static_cast<int>(std::bit_floor(static_cast<unsigned>(std::clamp(texels, 64, 256))));
    Rooms.Layout();
    const size_t tiles = Rooms.Tiles.size();
    Buffer(tiles_, tiles * 4, Rooms.Tiles.data());
    const std::vector<uint32_t> empty(tiles * 1024 * 4, 7u << 29);
    Buffer(raw_, empty.size() * 4, empty.data()), Buffer(fours_, tiles * 256 * 3 * 4, empty.data());
    Textures();
    frame_ = 0, hurry_ = kSettle;
}

void RoomLight::Textures() {
    const int              n = Rooms.Texels, layers = kFaces + kBalls;
    const std::vector<uint32_t> empty(static_cast<size_t>(n) * n * layers * 2, 0u);
    for (uint32_t* t : {&arrives_, &sends_}) {
        const bool levels = t == &sends_;
        if (*t) glDeleteTextures(1, t);
        glGenTextures(1, t), glBindTexture(GL_TEXTURE_2D_ARRAY, *t);
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, levels ? std::countr_zero(static_cast<unsigned>(n)) + 1 : 1, GL_RGBA16F, n, n, layers);
        glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, n, n, layers, GL_RGBA, GL_HALF_FLOAT, empty.data());
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, levels ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR), glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE), glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        if (levels) glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
    }
}

double RoomLight::Megabytes() const {
    const double tiles = static_cast<double>(Rooms.Tiles.size()), n = Rooms.Texels;
    return (tiles * (4096.0 + 768.0) * 4.0 + n * n * (kFaces + kBalls) * 8.0 * 2.33) / 1048576.0;
}

const se::ComputeShader& RoomLight::Use(const char* name, const std::string& head, std::initializer_list<const char*> parts) {
    auto& own = programs_[name + head];
    if (!own) {
        std::string source = kRoom;
        if (const char* x = std::getenv("XLAB")) {
            std::string defines(x), all;
            for (size_t at = 0; at < defines.size();) {
                const size_t end = std::min(defines.find(',', at), defines.size()), is = defines.find('=', at);
                all += "#define " + defines.substr(at, is - at) + " " + defines.substr(is + 1, end - is - 1) + "\n", at = end + 1;
            }
            source.insert(source.find('\n') + 1, all);
        }
        for (const char* p : parts) source += p == *(parts.end() - 1) ? head + p : p;
        own = std::make_unique<se::ComputeShader>(source);
        if (!own->IsValid()) std::printf("SHADER FAILED: %s\n", name);
    }
    own->Bind();
    return *own;
}

void RoomLight::Send() {
    Rooms.Data.count = {Rooms.Texels, static_cast<int>(Rooms.Tiles.size()), frame_, 0};
    glBindBuffer(GL_UNIFORM_BUFFER, block_), glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(Block), &Rooms.Data);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, block_);
    glActiveTexture(GL_TEXTURE1), glBindTexture(GL_TEXTURE_2D_ARRAY, sends_);
    glActiveTexture(GL_TEXTURE2), glBindTexture(GL_TEXTURE_2D_ARRAY, arrives_);
    glActiveTexture(GL_TEXTURE0);
}

void RoomLight::Update() {
    Rooms.Place();
    Send();
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, tiles_), glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, raw_), glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, fours_);
    glBindImageTexture(0, arrives_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F), glBindImageTexture(1, sends_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    const auto tiles = static_cast<uint32_t>(Rooms.Tiles.size());

    // While something moves or a light changes, and until that has gone round the rooms, every ray every frame.
    static_assert(offsetof(Block, count) + sizeof(glm::ivec4) == offsetof(Block, glow));
    const auto* now = reinterpret_cast<const std::byte*>(&Rooms.Data);
    auto*       was = reinterpret_cast<std::byte*>(&before_);
    const auto  same = [&](size_t from, size_t to) { return std::memcmp(now + from, was + from, to - from) == 0; };
    hurry_ = same(0, offsetof(Block, count)) && same(offsetof(Block, glow), sizeof(Block)) ? std::max(hurry_ - 1, 0) : kSettle;
    before_ = Rooms.Data;
    const int   every = every_ = hurry_ > 0 ? 1 : Every;
    const auto& rays  = Use("rays", "const int kEvery = " + std::to_string(every) + ";\n", {kRead, kKeep, kRays});
    rays.SetFloat("uFirst", First), rays.SetFloat("uClose", Close), rays.Dispatch(tiles, 1, 1);
    glMemoryBarrier(kBetween), Marks.Mark("GI: rays");
    for (int l = 1; l < 4; ++l) glBindImageTexture(static_cast<uint32_t>(1 + l), sends_, l, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    for (int c = 3; c >= 0; --c) {
        Use("join", "const int kCascade = " + std::to_string(c) + ";\n", {kLight, kKeep, kJoin}).Dispatch(tiles, 1, 1);
        glMemoryBarrier(kBetween), Marks.Mark(c ? "GI: joining" : "GI: lamp on the texels");
    }
    Use("balls", "const int kEvery = " + std::to_string(every) + ";\n", {kLight, kRead, kBallsLit}).Dispatch(5, 5, kBalls);
    glMemoryBarrier(kBetween), Marks.Mark("GI: balls");
    const auto& halve = Use("halve", "", {kHalve});
    for (int l = 4; (Rooms.Texels >> l) > 0; ++l) {
        glBindImageTexture(0, sends_, l - 1, GL_TRUE, 0, GL_READ_ONLY, GL_RGBA16F), glBindImageTexture(1, sends_, l, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        const auto groups = static_cast<uint32_t>(((Rooms.Texels >> l) + 7) / 8);
        halve.Dispatch(groups, groups, kFaces), glMemoryBarrier(kBetween);
    }
    Marks.Mark("GI: halving");
    ++frame_;
}

void RoomLight::Resize(int width, int height) {
    if (width == width_ && height == height_) return;
    width_ = width, height_ = height;
    Image(seen_, GL_RG32UI, width, height), Image(colour_, GL_RGBA16F, width, height), Image(shine_, GL_RGBA16F, width, height), Image(sum_, GL_RGBA32F, width, height);
}

void RoomLight::Look(uint32_t program, const Eye& eye) const {
    const glm::vec3 ahead = Ahead(eye);
    const glm::vec3 right = glm::normalize(glm::cross(ahead, glm::vec3(0.0f, 1.0f, 0.0f))), up = glm::cross(right, ahead) * eye.Half;
    const glm::vec3 wide = right * eye.Half * static_cast<float>(width_) / static_cast<float>(height_);
    const auto      at   = [&](const char* n) { return glGetUniformLocation(program, n); };
    glUniform3fv(at("uEye"), 1, &eye.At.x), glUniform3fv(at("uAhead"), 1, &ahead.x), glUniform3fv(at("uRight"), 1, &wide.x), glUniform3fv(at("uUp"), 1, &up.x);
    glUniform2i(at("uPixels"), width_, height_);
}

void RoomLight::View(const Eye& eye, int width, int height, int part) {
    Resize(width, height), eye_ = eye;
    Send();
    const uint32_t x = static_cast<uint32_t>(width + 7) / 8, y = static_cast<uint32_t>(height + 7) / 8;
    glBindImageTexture(0, seen_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RG32UI), glBindImageTexture(1, colour_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16F), glBindImageTexture(2, shine_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16F);
    const auto& first = Use("first hit", "", {kEye, kFirstHit});
    Look(first.GetID(), eye), first.Dispatch(x, y, 1), glMemoryBarrier(kBetween), Marks.Mark("view: first hit");
    Shade(eye, part);
}

// The probes in the world count in units of the room's side, which stands for 5 m.
void RoomLight::Draw(const Eye& eye, int width, int height, int part) {
    if (!World) return Update(), View(eye, width, height, part);
    Resize(width, height), eye_ = eye;
    Rooms.Place(), Send();
    ++frame_;
    const uint32_t x = static_cast<uint32_t>(width + 7) / 8, y = static_cast<uint32_t>(height + 7) / 8;
    glBindImageTexture(0, seen_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RG32UI);
    const auto& first = Use("first hit", "", {kEye, kFirstHit});
    Look(first.GetID(), eye), first.Dispatch(x, y, 1), glMemoryBarrier(kBetween), Marks.Mark("view: first hit");

    Grid.Marks = &Marks;
    if (Walls && frame_ == 1) {
        const std::string rooms(kRoom);
        Grid.Blocked(rooms.substr(rooms.find('\n') + 1) + "bool worldBlocked(vec3 a, vec3 b) { vec3 d = b - a; float t = length(d); int f; return t > 1e-6 && trace(a, d / t, f) < t; }\n", {});
    }
    if (!Grid.Begin({.Eye = eye.At, .PixelScale = 2.0f * eye.Half / static_cast<float>(height), .Width = width, .Height = height})) return;
    const char* own = se::gi::WorldCascades::Glsl().c_str();
    const auto& from = Use("world from", "", {own, kLight, kWorldSends, kEye, kWorldFrom});
    Grid.Bind(from, 5), Look(from.GetID(), eye);
    glBindImageTexture(0, Grid.Origins(0), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F), glBindImageTexture(1, Grid.Facing(0), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F), glBindImageTexture(5, seen_, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RG32UI);
    from.Dispatch(static_cast<uint32_t>(Grid.RayWidth(0) + 7) / 8, static_cast<uint32_t>(Grid.RayHeight(0) + 7) / 8, 1), glMemoryBarrier(kBetween);
    for (int set = 0; set < 2; ++set) {
        Grid.Aim(set);
        const auto& rays = set ? Use("world next", "", {own, kLight, kWorldSends, kWorldNext}) : Use("world first", "", {own, kLight, kWorldSends, kEye, kWorldFirst});
        Grid.Bind(rays, 5);
        if (!set) Look(rays.GetID(), eye);
        glBindImageTexture(0, Grid.Origins(set), 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA32F), glBindImageTexture(1, Grid.Facing(set), 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA16F);
        glBindImageTexture(5, Grid.Way(set), 0, GL_FALSE, 0, GL_READ_ONLY, GL_RG32UI);
        glBindImageTexture(2, Grid.Light(set), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        glBindImageTexture(6, Grid.Landed(), 0, GL_FALSE, 0, set ? GL_WRITE_ONLY : GL_READ_ONLY, GL_RGBA32F), glBindImageTexture(7, Grid.LandedFacing(), 0, GL_FALSE, 0, set ? GL_WRITE_ONLY : GL_READ_ONLY, GL_RGBA16F);
        if (!set) glBindImageTexture(3, Grid.Origins(1), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F), glBindImageTexture(4, Grid.Facing(1), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        rays.Dispatch(static_cast<uint32_t>(Grid.RayWidth(set) + 7) / 8, static_cast<uint32_t>(Grid.RayHeight(set) + 7) / 8, 1);
        glMemoryBarrier(kBetween), Marks.Mark(set ? "world: rays on from there" : "world: rays");
    }
    Grid.Finish();
    Send();  // (its textures were on the same units)
    glBindImageTexture(0, seen_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RG32UI), glBindImageTexture(1, colour_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16F), glBindImageTexture(2, shine_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16F);
    Shade(eye, part);
}

void RoomLight::Shade(const Eye& eye, int part) {
    const uint32_t x = static_cast<uint32_t>(width_ + 7) / 8, y = static_cast<uint32_t>(height_ + 7) / 8;
    const auto& shade = World ? Use("shade", "#define WORLD\n", {se::gi::WorldCascades::Glsl().c_str(), kLight, kWorldSends, kEye, kShade}) : Use("shade", "", {kLight, kRead, kEye, kShade});
    if (World) Grid.Bind(shade, 5);
    Look(shade.GetID(), eye), shade.SetInt("uPart", part), shade.Dispatch(x, y, 1), glMemoryBarrier(kBetween), Marks.Mark("view: lamp, reflections");
    const auto& smooth = Use("smooth", "", {kEye, kSmooth});
    Look(smooth.GetID(), eye), smooth.Dispatch(x, y, 1), glMemoryBarrier(kBetween), Marks.Mark("view: smoothing");
}

void RoomLight::Reference(const Eye& eye, int width, int height, int paths, bool again, int part) {
    Resize(width, height), eye_ = eye;
    if (again) begun_ = 0;
    Send();
    glBindImageTexture(0, sum_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F);
    const auto& follow = Use("paths", "", {kEye, kPaths});
    Look(follow.GetID(), eye), follow.SetInt("uPaths", paths), follow.SetInt("uBegun", begun_), follow.SetInt("uPart", part);
    follow.Dispatch(static_cast<uint32_t>(width + 7) / 8, static_cast<uint32_t>(height + 7) / 8, 1), glMemoryBarrier(kBetween);
    begun_ += paths;
}

std::vector<float> RoomLight::Colours() const {
    std::vector<float> v(static_cast<size_t>(width_) * height_ * 4);
    glBindTexture(GL_TEXTURE_2D, colour_), glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, v.data());
    return v;
}

bool RoomLight::KeepReference(const std::string& path) const {
    std::vector<float> v(static_cast<size_t>(width_) * height_ * 4);
    glBindTexture(GL_TEXTURE_2D, sum_), glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, v.data());
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size() * 4));
    return static_cast<bool>(out);
}

bool RoomLight::TakeReference(const std::string& path, int width, int height) {
    std::vector<float> v(static_cast<size_t>(width) * height * 4);
    std::ifstream      in(path, std::ios::binary);
    if (!in.read(reinterpret_cast<char*>(v.data()), static_cast<std::streamsize>(v.size() * 4))) return false;
    Resize(width, height);
    glBindTexture(GL_TEXTURE_2D, sum_), glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_FLOAT, v.data());
    begun_ = static_cast<int>(v[3]);
    return true;
}

RoomLight::Error RoomLight::Compare(const std::string& map) const {
    const std::vector<float> mine = Colours();
    std::vector<float>       paths(mine.size());
    std::vector<uint32_t>    seen(static_cast<size_t>(width_) * height_ * 2);
    glBindTexture(GL_TEXTURE_2D, sum_), glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, paths.data());
    glBindTexture(GL_TEXTURE_2D, seen_), glGetTexImage(GL_TEXTURE_2D, 0, GL_RG_INTEGER, GL_UNSIGNED_INT, seen.data());
    constexpr int       kBlock = 8;
    const int           w = width_ / kBlock, h = height_ / kBlock;
    std::vector<double> a(static_cast<size_t>(w) * h, -1.0), b(a.size());
    double              all = 0.0;
    int                 count = 0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            double one = 0.0, two = 0.0;
            int    n = 0;
            for (int i = 0; i < kBlock * kBlock; ++i) {
                const size_t at = static_cast<size_t>(y * kBlock + i / kBlock) * width_ + x * kBlock + i % kBlock;
                if (seen[2 * at] == 200u || paths[4 * at + 3] <= 0.0f) continue;  // (the lamp)
                for (int c = 0; c < 3; ++c) one += mine[4 * at + c], two += paths[4 * at + c] / paths[4 * at + 3];
                ++n;
            }
            if (n < kBlock * kBlock) continue;
            a[y * w + x] = one / (3 * n), b[y * w + x] = two / (3 * n), all += two / (3 * n), ++count;
        }
    if (!count) return {};
    const double        mean = all / count;
    std::vector<double> off, uneven;
    double              bias = 0.0, sum = 0.0;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i] < 0.0) continue;
        const double e = (a[i] - b[i]) / (b[i] + 0.05 * mean);
        off.push_back(std::abs(e)), bias += e, sum += std::abs(e);
        const int x = static_cast<int>(i) % w, y = static_cast<int>(i) / w;
        if (x < 1 || y < 1 || x + 1 >= w || y + 1 >= h) continue;
        double r = 0.0;
        bool   flat = true;
        for (const int o : {-1, 1, -w, w}) flat &= a[i + o] >= 0.0 && std::abs(b[i + o] / (b[i] + 1e-9) - 1.0) < 0.08, r += 0.25 * a[i + o];
        if (flat) uneven.push_back(std::abs(a[i] / (r + 1e-9) - 1.0));  // (beside places as bright, so an edge does not count)
    }
    const auto at = [](std::vector<double>& v, double share) {
        if (v.empty()) return 0.0;
        const auto n = v.begin() + static_cast<std::ptrdiff_t>(share * static_cast<double>(v.size() - 1));
        std::nth_element(v.begin(), n, v.end());
        return *n;
    };
    if (!map.empty()) {  // too dark blue, too bright red: full at 25 %
        if (FILE* f = std::fopen(map.c_str(), "wb")) {
            std::fprintf(f, "P6\n%d %d\n255\n", w, h);
            for (int y = h - 1; y >= 0; --y)
                for (int x = 0; x < w; ++x) {
                    const size_t  i = static_cast<size_t>(y) * w + x;
                    const double  e = a[i] < 0.0 ? 0.0 : std::clamp((a[i] - b[i]) / (b[i] + 0.05 * mean) / 0.25, -1.0, 1.0);
                    const uint8_t c[3] = {static_cast<uint8_t>(255 * (e < 0.0 ? 1.0 + e : 1.0)), static_cast<uint8_t>(255 * (1.0 - std::abs(e))), static_cast<uint8_t>(255 * (e > 0.0 ? 1.0 - e : 1.0))};
                    std::fwrite(c, 1, 3, f);
                }
            std::fclose(f);
        }
    }
    const double n = static_cast<double>(off.size());
    return {100.0 * sum / n, 100.0 * bias / n, 100.0 * at(off, 0.95), 100.0 * at(uneven, 0.5)};
}

void RoomLight::Picture(int x, int y, bool reference, float exposure) {
    Send();
    glUseProgram(picture_);
    Look(picture_, eye_);
    const auto at = [&](const char* n) { return glGetUniformLocation(picture_, n); };
    glUniform1i(at("uReference"), reference ? 1 : 0), glUniform1i(at("uSmoothEdges"), 1), glUniform1f(at("uExposure"), exposure), glUniform2i(at("uCorner"), x, y);
    glActiveTexture(GL_TEXTURE3), glBindTexture(GL_TEXTURE_2D, reference ? sum_ : colour_);
    glActiveTexture(GL_TEXTURE4), glBindTexture(GL_TEXTURE_2D, seen_);
    glActiveTexture(GL_TEXTURE0);
    glViewport(x, y, width_, height_);
    glBindVertexArray(none_), glDrawArrays(GL_TRIANGLES, 0, 3);
    Marks.Mark("view: to the screen");
}

}  // namespace room
