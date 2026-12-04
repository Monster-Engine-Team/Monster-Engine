#include "engine/renderer/Texture.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <vector>

#include "engine/Log.h"
#include <stb_image.h>

namespace se {

Texture::Texture(const std::string& path) {
    LoadFromFile(path);
}

Texture::~Texture() {
    Release();
}

Texture::Texture(Texture&& other) noexcept
    : id_(other.id_),
      path_(std::move(other.path_)),
      width_(other.width_),
      height_(other.height_),
      channels_(other.channels_) {
    other.id_ = 0;
    other.width_ = 0;
    other.height_ = 0;
    other.channels_ = 0;
}

Texture& Texture::operator=(Texture&& other) noexcept {
    if (this != &other) {
        Release();
        id_ = other.id_;
        path_ = std::move(other.path_);
        width_ = other.width_;
        height_ = other.height_;
        channels_ = other.channels_;
        other.id_ = 0;
        other.width_ = 0;
        other.height_ = 0;
        other.channels_ = 0;
    }
    return *this;
}

std::shared_ptr<Texture> Texture::Create(const std::string& path) {
    auto texture = std::make_shared<Texture>(path);
    if (!texture->IsValid()) {
        return nullptr;
    }
    return texture;
}

void Texture::Bind(uint32_t slot) const {
    glActiveTexture(GL_TEXTURE0 + slot);
    glBindTexture(GL_TEXTURE_2D, id_);
}

void Texture::Unbind() const {
    glBindTexture(GL_TEXTURE_2D, 0);
}

bool Texture::LoadFromFile(const std::string& path) {
    path_ = path;

    stbi_set_flip_vertically_on_load(true);
    unsigned char* data = stbi_load(path.c_str(), &width_, &height_, &channels_, 0);

    if (!data) {
        SE_LOG_ERROR("Texture: Failed to load image '{}'", path);
        return false;
    }

    GLenum internalFormat = GL_RGB8;
    GLenum dataFormat = GL_RGB;

    if (channels_ == 4) {
        internalFormat = GL_RGBA8;
        dataFormat = GL_RGBA;
    } else if (channels_ == 3) {
        internalFormat = GL_RGB8;
        dataFormat = GL_RGB;
    } else if (channels_ == 1) {
        internalFormat = GL_R8;
        dataFormat = GL_RED;
    } else {
        SE_LOG_WARN("Texture: Unsupported channel count {} for '{}', treating as RGB", channels_, path);
        internalFormat = GL_RGB8;
        dataFormat = GL_RGB;
    }

    glGenTextures(1, &id_);
    glBindTexture(GL_TEXTURE_2D, id_);

    glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, width_, height_, 0, dataFormat, GL_UNSIGNED_BYTE, data);
    glGenerateMipmap(GL_TEXTURE_2D);

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    float maxAniso = 0.0f;
    glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &maxAniso);
    if (maxAniso > 1.0f) {
        glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, std::min(maxAniso, 8.0f));
    }

    glBindTexture(GL_TEXTURE_2D, 0);
    stbi_image_free(data);

    SE_LOG_INFO("Texture: Loaded '{}' ({}x{}, {} channels)", path, width_, height_, channels_);
    return true;
}

void Texture::Release() {
    if (id_ != 0) {
        glDeleteTextures(1, &id_);
        id_ = 0;
    }
}

std::shared_ptr<Texture> Texture::CreateFromMemory(
    const uint8_t* data,
    uint32_t width,
    uint32_t height,
    uint8_t channels,
    const std::string& debugName
) {
    if (!data || width == 0 || height == 0 || channels == 0) {
        SE_LOG_ERROR("Texture: Invalid parameters for CreateFromMemory");
        return nullptr;
    }
    
    auto texture = std::make_shared<Texture>();
    texture->path_ = debugName;
    
    if (!texture->LoadFromMemory(data, width, height, channels)) {
        return nullptr;
    }
    
    return texture;
}

bool Texture::LoadFromMemory(const uint8_t* data, uint32_t width, uint32_t height, uint8_t channels) {
    width_ = static_cast<int>(width);
    height_ = static_cast<int>(height);
    channels_ = static_cast<int>(channels);
    
    GLenum internalFormat = GL_RGBA8;
    GLenum dataFormat = GL_RGBA;
    
    switch (channels) {
        case 4:
            internalFormat = GL_RGBA8;
            dataFormat = GL_RGBA;
            break;
        case 3:
            internalFormat = GL_RGB8;
            dataFormat = GL_RGB;
            break;
        case 2:
            internalFormat = GL_RG8;
            dataFormat = GL_RG;
            break;
        case 1:
            internalFormat = GL_R8;
            dataFormat = GL_RED;
            break;
        default:
            SE_LOG_WARN("Texture: Unsupported channel count {} for memory texture, treating as RGBA", channels);
            internalFormat = GL_RGBA8;
            dataFormat = GL_RGBA;
            break;
    }
    
    glGenTextures(1, &id_);
    if (id_ == 0) {
        SE_LOG_ERROR("Texture: Failed to generate OpenGL texture for memory data");
        return false;
    }
    
    glBindTexture(GL_TEXTURE_2D, id_);
    
    glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, width_, height_, 0, dataFormat, GL_UNSIGNED_BYTE, data);
    glGenerateMipmap(GL_TEXTURE_2D);
    
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    
    float maxAniso = 0.0f;
    glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &maxAniso);
    if (maxAniso > 1.0f) {
        glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, std::min(maxAniso, 8.0f));
    }
    
    glBindTexture(GL_TEXTURE_2D, 0);
    
    SE_LOG_INFO("Texture: Created from memory '{}' ({}x{}, {} channels)", path_, width_, height_, channels_);
    return true;
}

void Texture::SetFromGLHandle(uint32_t glHandle, int width, int height, int channels, const std::string& debugName) {
    Release();
    id_ = glHandle;
    width_ = width;
    height_ = height;
    channels_ = channels;
    path_ = debugName;
}

namespace {

// The value v such that `share` of the texels have alpha >= v (256 steps).
float AlphaQuantile(const std::vector<uint8_t>& rgba, float share) {
    std::vector<size_t> hist(256, 0);
    for (size_t i = 3; i < rgba.size(); i += 4) ++hist[rgba[i]];
    const size_t want = static_cast<size_t>(share * static_cast<float>(rgba.size() / 4) + 0.5f);
    size_t       seen = 0;
    for (int v = 255; v >= 0; --v) {
        seen += hist[static_cast<size_t>(v)];
        if (seen >= want) return std::max(static_cast<float>(v), 0.5f) / 255.0f;
    }
    return 1.0f / 255.0f;
}

}  // namespace

std::shared_ptr<Texture> Texture::CreateCutoutFromPixels(std::vector<uint8_t> level, int w, int h, float cutoff, const std::string& name, bool repeat) {
    if (w < 1 || h < 1 || level.size() < static_cast<size_t>(w) * h * 4) return nullptr;
    // The colour of what is cut away: spread in from the kept texels round it, a ring at a time.
    {
        const uint8_t        edge = static_cast<uint8_t>(std::clamp(cutoff * 255.0f * 0.5f, 1.0f, 254.0f));
        std::vector<uint8_t> known(static_cast<size_t>(w) * h), next;
        for (size_t i = 0; i < known.size(); ++i) known[i] = level[i * 4 + 3] >= edge;
        for (int ring = 0; ring < 8; ++ring) {
            next = known;
            bool grew = false;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    const size_t i = static_cast<size_t>(y) * w + x;
                    if (known[i]) continue;
                    int sum[3] = {0, 0, 0}, count = 0;
                    for (int dy = -1; dy <= 1; ++dy)
                        for (int dx = -1; dx <= 1; ++dx) {
                            const int nx = x + dx, ny = y + dy;
                            if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                            const size_t j = static_cast<size_t>(ny) * w + nx;
                            if (!known[j]) continue;
                            for (int k = 0; k < 3; ++k) sum[k] += level[j * 4 + k];
                            ++count;
                        }
                    if (count == 0) continue;
                    for (int k = 0; k < 3; ++k) level[i * 4 + k] = static_cast<uint8_t>(sum[k] / count);
                    next[i] = 1, grew = true;
                }
            known.swap(next);
            if (!grew) break;
        }
    }
    size_t kept = 0;
    const uint8_t cut = static_cast<uint8_t>(std::clamp(cutoff * 255.0f, 1.0f, 255.0f));
    for (size_t i = 3; i < level.size(); i += 4) kept += level[i] >= cut;
    const float coverage = static_cast<float>(kept) / static_cast<float>(level.size() / 4);

    auto texture       = std::make_shared<Texture>();
    texture->path_     = name;
    texture->width_    = w;
    texture->height_   = h;
    texture->channels_ = 4;
    glGenTextures(1, &texture->id_);
    glBindTexture(GL_TEXTURE_2D, texture->id_);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    int lw = w, lh = h, mip = 0;
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, lw, lh, 0, GL_RGBA, GL_UNSIGNED_BYTE, level.data());
    while (lw > 1 || lh > 1) {
        const int            nw = std::max(lw / 2, 1), nh = std::max(lh / 2, 1);
        std::vector<uint8_t> down(static_cast<size_t>(nw) * nh * 4);
        for (int y = 0; y < nh; ++y)
            for (int x = 0; x < nw; ++x) {
                float c[3] = {0, 0, 0}, a = 0.0f, wsum = 0.0f;
                for (int dy = 0; dy < 2; ++dy)
                    for (int dx = 0; dx < 2; ++dx) {
                        const int    sx = std::min(x * 2 + dx, lw - 1), sy = std::min(y * 2 + dy, lh - 1);
                        const size_t j  = (static_cast<size_t>(sy) * lw + sx) * 4;
                        const float  wa = level[j + 3] / 255.0f + 1e-3f;  // (the colour weighted by what shows)
                        for (int k = 0; k < 3; ++k) c[k] += level[j + k] * wa;
                        wsum += wa;
                        a += level[j + 3];
                    }
                const size_t i = (static_cast<size_t>(y) * nw + x) * 4;
                for (int k = 0; k < 3; ++k) down[i + k] = static_cast<uint8_t>(std::clamp(c[k] / wsum, 0.0f, 255.0f));
                down[i + 3] = static_cast<uint8_t>(std::clamp(a * 0.25f, 0.0f, 255.0f));
            }
        // As much of it over the cut-off as at full size.
        if (coverage > 0.0f && coverage < 1.0f) {
            const float q     = AlphaQuantile(down, coverage);
            const float scale = std::clamp(cutoff / q, 0.25f, 8.0f);
            for (size_t i = 3; i < down.size(); i += 4) down[i] = static_cast<uint8_t>(std::clamp(down[i] * scale, 0.0f, 255.0f));
        }
        ++mip;
        glTexImage2D(GL_TEXTURE_2D, mip, GL_RGBA8, nw, nh, 0, GL_RGBA, GL_UNSIGNED_BYTE, down.data());
        level.swap(down);
        lw = nw, lh = nh;
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, mip);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    float maxAniso = 0.0f;
    glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &maxAniso);
    if (maxAniso > 1.0f) glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, std::min(maxAniso, 8.0f));
    glBindTexture(GL_TEXTURE_2D, 0);
    SE_LOG_INFO("Texture: cut-out '{}' ({}x{}, {:.0f}% kept, {} levels)", name, w, h, coverage * 100.0f, mip + 1);
    return texture;
}

std::shared_ptr<Texture> Texture::CreateCutout(const std::string& colourPath, const std::string& alphaPath, float cutoff) {
    static std::mutex                                            lock;
    static std::map<std::string, std::weak_ptr<Texture>>         made;
    const std::string key = colourPath + "|" + alphaPath + "|" + std::to_string(cutoff);
    {
        std::lock_guard<std::mutex> g(lock);
        auto it = made.find(key);
        if (it != made.end())
            if (auto t = it->second.lock()) return t;
    }
    stbi_set_flip_vertically_on_load(true);
    int            w = 0, h = 0, n = 0, aw = 0, ah = 0, an = 0;
    unsigned char* colour = stbi_load(colourPath.c_str(), &w, &h, &n, 4);
    unsigned char* alpha  = stbi_load(alphaPath.c_str(), &aw, &ah, &an, 1);
    if (!colour || !alpha || w < 1 || h < 1) {
        SE_LOG_ERROR("Texture: cut-out '{}' + '{}' could not be read", colourPath, alphaPath);
        if (colour) stbi_image_free(colour);
        if (alpha) stbi_image_free(alpha);
        return nullptr;
    }
    std::vector<uint8_t> level(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const size_t i  = (static_cast<size_t>(y) * w + x) * 4;
            const int    sx = std::min(x * aw / w, aw - 1), sy = std::min(y * ah / h, ah - 1);
            level[i] = colour[i], level[i + 1] = colour[i + 1], level[i + 2] = colour[i + 2];
            level[i + 3] = alpha[static_cast<size_t>(sy) * aw + sx];
        }
    stbi_image_free(colour);
    stbi_image_free(alpha);
    auto texture = CreateCutoutFromPixels(std::move(level), w, h, cutoff, colourPath);
    if (!texture) return nullptr;
    std::lock_guard<std::mutex> g(lock);
    made[key] = texture;
    return texture;
}

}  // namespace se
