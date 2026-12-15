#include "engine/renderer/StageDump.h"

#include <glad/glad.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <gtc/packing.hpp>
#include <vector>

namespace se::StageDump {
namespace {
std::string pending, active;
int         written = 0;
}  // namespace

void Arm(const std::string& dir) { pending = dir; }

void BeginFrame() {
    if (pending.empty()) return;
    active = pending;
    pending.clear();
    written = 0;
    std::error_code ec;
    std::filesystem::create_directories(active, ec);
}

bool               Active() { return !active.empty(); }
const std::string& Dir() { return active; }

void EndFrame() {
    if (active.empty()) return;
    std::printf("## stages: %d layers written to %s\n", written, active.c_str());
    active.clear();
}

void Write(const char* name, uint32_t texture, uint32_t target, int first, int count, bool depth) {
    if (active.empty() || texture == 0 || count <= 0) return;
    const GLenum binding = target == GL_TEXTURE_2D_ARRAY ? GL_TEXTURE_BINDING_2D_ARRAY : GL_TEXTURE_BINDING_2D;
    GLint        was     = 0;
    glGetIntegerv(binding, &was);
    glBindTexture(target, texture);
    GLint w = 0, h = 0, layers = 1, format = 0;
    glGetTexLevelParameteriv(target, 0, GL_TEXTURE_WIDTH, &w);
    glGetTexLevelParameteriv(target, 0, GL_TEXTURE_HEIGHT, &h);
    glGetTexLevelParameteriv(target, 0, GL_TEXTURE_INTERNAL_FORMAT, &format);
    if (target == GL_TEXTURE_2D_ARRAY) glGetTexLevelParameteriv(target, 0, GL_TEXTURE_DEPTH, &layers);
    if (w <= 0 || h <= 0 || layers <= 0) {
        glBindTexture(target, static_cast<GLuint>(was));
        return;
    }
    const int          stride = depth ? 1 : 4;
    const size_t       texels = static_cast<size_t>(w) * h * layers;
    std::vector<float> all(texels * stride);
    glGetTexImage(target, 0, depth ? GL_DEPTH_COMPONENT : GL_RGBA, GL_FLOAT, all.data());
    glBindTexture(target, static_cast<GLuint>(was));
    if (depth) first = 0, count = 1;
    count = std::min(count, stride - first);
    // (16-bit floats hold a 16-bit float or 8-bit texture's values; depth and 32-bit ones need 32.)
    const bool wide = depth || format == GL_R32F || format == GL_RG32F || format == GL_RGB32F || format == GL_RGBA32F;
    const std::string path = active + "/" + name + ".bin";
    FILE*             f    = std::fopen(path.c_str(), "wb");
    if (!f) return;
    std::fprintf(f, "SE_LAYER %d %d %d %d %d\n", w, h, layers, count, wide ? 32 : 16);
    if (wide) {
        std::vector<float> out(texels * count);
        for (size_t i = 0; i < texels; ++i)
            for (int c = 0; c < count; ++c) out[i * count + c] = all[i * stride + first + c];
        std::fwrite(out.data(), sizeof(float), out.size(), f);
    } else {
        std::vector<uint16_t> out(texels * count);
        for (size_t i = 0; i < texels; ++i)
            for (int c = 0; c < count; ++c) out[i * count + c] = static_cast<uint16_t>(glm::packHalf1x16(all[i * stride + first + c]));
        std::fwrite(out.data(), sizeof(uint16_t), out.size(), f);
    }
    std::fclose(f);
    ++written;
}

}  // namespace se::StageDump
