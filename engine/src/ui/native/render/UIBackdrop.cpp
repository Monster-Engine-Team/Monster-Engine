#include "engine/ui/native/render/UIBackdrop.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>

#include "engine/Log.h"

namespace se::ui {

namespace {

// One triangle over the part of the target that the viewport leaves.
const char* kVertexShader = R"(
#version 330 core
void main() {
    gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0);
}
)";

// Without a reach: the picture at another size. With one: blurred along a line.
const char* kFragmentShader = R"(
#version 330 core
out vec4 FragColor;

uniform sampler2D uTexture;
uniform vec4  uPlace;  // from a pixel of the target to the picture's coordinates; the last that may be read
uniform vec2  uStep;
uniform int   uReach;
uniform float uSigma;

vec3 At(vec2 uv) {
    return texture(uTexture, min(uv, uPlace.zw)).rgb;
}

void main() {
    vec2  uv  = gl_FragCoord.xy * uPlace.xy;
    vec3  sum = At(uv);
    float all = 1.0;
    for (int i = 1; i <= uReach; i += 2) {
        // Two texels with one read, between them.
        float a = exp(-0.5 * float(i * i) / (uSigma * uSigma));
        float b = i < uReach ? exp(-0.5 * float((i + 1) * (i + 1)) / (uSigma * uSigma)) : 0.0;
        vec2  at = uStep * (float(i) + b / (a + b));
        sum += (At(uv + at) + At(uv - at)) * (a + b);
        all += 2.0 * (a + b);
    }
    FragColor = vec4(sum / all, 1.0);
}
)";

uint32_t Compile(GLenum type, const char* source) {
    const uint32_t shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    int done = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &done);
    if (!done) {
        char log[512];
        glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        SE_LOG_ERROR("UIBackdrop shader: {}", log);
    }
    return shader;
}

uint32_t Texture(const glm::ivec2& size, GLenum format, GLenum type) {
    uint32_t texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(format), size.x, size.y, 0, GL_RGBA, type,
                 nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return texture;
}

}  // namespace

bool UIBackdrop::Prepare(const glm::ivec2& size) {
    if (!program_) {
        const uint32_t vertex   = Compile(GL_VERTEX_SHADER, kVertexShader),
                       fragment = Compile(GL_FRAGMENT_SHADER, kFragmentShader);
        program_                = glCreateProgram();
        glAttachShader(program_, vertex);
        glAttachShader(program_, fragment);
        glLinkProgram(program_);
        glDeleteShader(vertex);
        glDeleteShader(fragment);
        glGenVertexArrays(1, &vao_);
        glGenFramebuffers(1, &frame_);
    }
    if (size != size_) {
        for (Level& level : levels_) {
            for (uint32_t* texture : {&level.texture, &level.other})
                if (*texture) glDeleteTextures(1, texture), *texture = 0;
        }
        size_ = size;
        for (int i = 0; i < kLevels; ++i) levels_[i].size = (size + (1 << i) - 1) >> i;
    }
    return size.x > 0 && size.y > 0;
}

// `area`: left, bottom, right and top, in pixels of the target. `valid`: the picture's size that
// has something in it.
void UIBackdrop::Pass(uint32_t from, const glm::ivec2& fromSize, uint32_t to,
                      const glm::ivec2& toSize, const glm::vec4& area, const glm::ivec2& valid,
                      const glm::vec2& step, int reach, float sigma) {
    const glm::ivec2 low  = glm::clamp(glm::ivec2(glm::floor(glm::vec2(area))), {0, 0}, toSize),
                     high = glm::clamp(glm::ivec2(glm::ceil(glm::vec2(area.z, area.w))), {0, 0},
                                       toSize);
    if (high.x <= low.x || high.y <= low.y) return;
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, to, 0);
    glViewport(low.x, low.y, high.x - low.x, high.y - low.y);
    glBindTexture(GL_TEXTURE_2D, from);
    const glm::vec2 texel = 1.0f / glm::vec2(fromSize), place = reach > 0 ? texel : texel * 2.0f,
                    last = (glm::vec2(valid) - 0.5f) * texel;
    glUniform4f(glGetUniformLocation(program_, "uPlace"), place.x, place.y, last.x, last.y);
    glUniform2f(glGetUniformLocation(program_, "uStep"), step.x * texel.x, step.y * texel.y);
    glUniform1i(glGetUniformLocation(program_, "uReach"), reach);
    glUniform1f(glGetUniformLocation(program_, "uSigma"), sigma);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

uint32_t UIBackdrop::Blur(const glm::vec4& region, float sigma, const glm::vec2& viewport,
                          glm::vec2& scale) {
    const glm::vec2 low  = glm::max(glm::vec2(region), glm::vec2(0.0f)),
                    high = glm::min(glm::vec2(region.z, region.w), viewport);
    if (high.x <= low.x || high.y <= low.y || sigma <= 0.0f) return 0;
    if (!Prepare(glm::ivec2(glm::ceil(viewport)))) return 0;

    // The smallest picture on which the blur is still a few texels wide.
    int level = 0;
    while (level + 1 < kLevels && sigma / static_cast<float>(1 << (level + 1)) >= 2.0f) ++level;
    for (int i = 0; i <= level; ++i) {
        Level& one = levels_[i];
        if (!one.texture)
            one.texture = i ? Texture(one.size, GL_RGBA16F, GL_HALF_FLOAT)
                            : Texture(one.size, GL_RGBA8, GL_UNSIGNED_BYTE);
        if (i == level && !one.other) one.other = Texture(one.size, GL_RGBA16F, GL_HALF_FLOAT);
    }

    GLint target = 0, source = 0, view[4] = {};
    glGetIntegerv(GL_VIEWPORT, view);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &target);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &source);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);

    // What is that far away still counts. Rows go up from here on.
    const glm::vec2 reach = glm::vec2(std::ceil(3.0f * sigma) + static_cast<float>(1 << level));
    const glm::vec2 from  = glm::floor(glm::max(low - reach, glm::vec2(0.0f))),
                    to    = glm::ceil(glm::min(high + reach, glm::vec2(size_)));
    const glm::vec4  area{from.x, static_cast<float>(size_.y) - to.y, to.x,
                         static_cast<float>(size_.y) - from.y};
    const glm::ivec4 copied(area);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(target));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, frame_);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           levels_[0].texture, 0);
    glBlitFramebuffer(copied.x, copied.y, copied.z, copied.w, copied.x, copied.y, copied.z,
                      copied.w, GL_COLOR_BUFFER_BIT, GL_NEAREST);

    glUseProgram(program_);
    glUniform1i(glGetUniformLocation(program_, "uTexture"), 0);
    glBindVertexArray(vao_);
    for (int i = 1; i <= level; ++i)
        Pass(levels_[i - 1].texture, levels_[i - 1].size, levels_[i].texture, levels_[i].size,
             area / static_cast<float>(1 << i), levels_[i - 1].size, glm::vec2(0.0f), 0, 1.0f);

    // Making it smaller and larger again has blurred it a little already.
    const float  factor = static_cast<float>(1 << level);
    const float  left   = level ? sigma * sigma - factor * factor * 0.25f : sigma * sigma;
    const float  narrow = std::max(std::sqrt(std::max(left, 0.0f)) / factor, 0.3f);
    const int    wide   = std::clamp(static_cast<int>(std::ceil(3.0f * narrow)), 1, 32);
    const Level& last   = levels_[level];
    Pass(last.texture, last.size, last.other, last.size, area / factor, last.size, {1.0f, 0.0f},
         wide, narrow);
    Pass(last.other, last.size, last.texture, last.size, area / factor, last.size, {0.0f, 1.0f},
         wide, narrow);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(source));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(target));
    glViewport(view[0], view[1], view[2], view[3]);
    scale = 1.0f / (glm::vec2(last.size) * factor);
    return last.texture;
}

void UIBackdrop::Release() {
    for (Level& level : levels_) {
        for (uint32_t* texture : {&level.texture, &level.other})
            if (*texture) glDeleteTextures(1, texture), *texture = 0;
    }
    if (program_)
        glDeleteProgram(program_), glDeleteVertexArrays(1, &vao_), glDeleteFramebuffers(1, &frame_);
    program_ = vao_ = frame_ = 0;
    size_                    = {0, 0};
}

}  // namespace se::ui
