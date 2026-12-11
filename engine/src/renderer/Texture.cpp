#include "engine/renderer/Texture.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <future>
#include <map>
#include <mutex>
#include <set>
#include <vector>

#include "engine/Log.h"
#include "engine/core/Jobs.h"
#include "engine/core/LoadProfile.h"
#include <stb_image.h>

namespace se {

namespace {

bool AsyncLoads() {
    static const bool on = [] {
        const char* v = std::getenv("SE_TEXTURE_ASYNC");
        return !(v && v[0] == '0');
    }();
    return on;
}

// The textures waiting to be sent to the GPU (FinishLoads goes through them).
std::mutex                 g_pendingLock;
std::set<const Texture*>   g_pending;

void Register(const Texture* t) {
    std::lock_guard<std::mutex> g(g_pendingLock);
    g_pending.insert(t);
}
void Unregister(const Texture* t) {
    std::lock_guard<std::mutex> g(g_pendingLock);
    g_pending.erase(t);
}

// stb_image's vertical flip, for the thread doing the decoding: on a worker its own flag (the
// global one is the main thread's, and other loaders change it), on the caller's thread the
// global one as every loader of the engine sets it.
void FlipRowsOnLoad(bool onWorker) {
    if (onWorker) stbi_set_flip_vertically_on_load_thread(1);
    else stbi_set_flip_vertically_on_load(true);
}

void Formats(int channels, GLenum& internalFormat, GLenum& dataFormat) {
    switch (channels) {
        case 4: internalFormat = GL_RGBA8, dataFormat = GL_RGBA; break;
        case 3: internalFormat = GL_RGB8, dataFormat = GL_RGB; break;
        case 2: internalFormat = GL_RG8, dataFormat = GL_RG; break;
        case 1: internalFormat = GL_R8, dataFormat = GL_RED; break;
        default: internalFormat = GL_RGB8, dataFormat = GL_RGB; break;
    }
}

void Anisotropy(GLenum target) {
    float maxAniso = 0.0f;
    glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &maxAniso);
    if (maxAniso > 1.0f) glTexParameterf(target, GL_TEXTURE_MAX_ANISOTROPY, std::min(maxAniso, 8.0f));
}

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

// A cut-out's mip levels (see Texture::CreateCutout), finest first; `coverage`: the share of
// texels kept at full size.
std::vector<std::vector<uint8_t>> CutoutLevels(std::vector<uint8_t> level, int w, int h, float cutoff, float& coverage) {
    SE_LOAD_SCOPE("texture: cut-out mips (cpu)");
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
    size_t        kept = 0;
    const uint8_t cut  = static_cast<uint8_t>(std::clamp(cutoff * 255.0f, 1.0f, 255.0f));
    for (size_t i = 3; i < level.size(); i += 4) kept += level[i] >= cut;
    coverage = static_cast<float>(kept) / static_cast<float>(level.size() / 4);

    std::vector<std::vector<uint8_t>> levels;
    int                               lw = w, lh = h;
    levels.push_back(std::move(level));
    while (lw > 1 || lh > 1) {
        const std::vector<uint8_t>& above = levels.back();
        const int                   nw = std::max(lw / 2, 1), nh = std::max(lh / 2, 1);
        std::vector<uint8_t>        down(static_cast<size_t>(nw) * nh * 4);
        for (int y = 0; y < nh; ++y)
            for (int x = 0; x < nw; ++x) {
                float c[3] = {0, 0, 0}, a = 0.0f, wsum = 0.0f;
                for (int dy = 0; dy < 2; ++dy)
                    for (int dx = 0; dx < 2; ++dx) {
                        const int    sx = std::min(x * 2 + dx, lw - 1), sy = std::min(y * 2 + dy, lh - 1);
                        const size_t j  = (static_cast<size_t>(sy) * lw + sx) * 4;
                        const float  wa = above[j + 3] / 255.0f + 1e-3f;  // (the colour weighted by what shows)
                        for (int k = 0; k < 3; ++k) c[k] += above[j + k] * wa;
                        wsum += wa;
                        a += above[j + 3];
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
        levels.push_back(std::move(down));
        lw = nw, lh = nh;
    }
    return levels;
}

// The levels of a cut-out into a new GL texture (bound to the current unit, then unbound).
uint32_t UploadLevels(const std::vector<std::vector<uint8_t>>& levels, int w, int h, bool repeat) {
    SE_LOAD_SCOPE("texture: gpu upload");
    uint32_t id = 0;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    int lw = w, lh = h;
    for (size_t mip = 0; mip < levels.size(); ++mip) {
        glTexImage2D(GL_TEXTURE_2D, static_cast<GLint>(mip), GL_RGBA8, lw, lh, 0, GL_RGBA, GL_UNSIGNED_BYTE, levels[mip].data());
        lw = std::max(lw / 2, 1), lh = std::max(lh / 2, 1);
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(levels.size()) - 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    Anisotropy(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0);
    return id;
}

// A picture as decoded (rows bottom first) into a new GL texture with mip levels made by the GPU.
uint32_t UploadPlain(const uint8_t* data, int w, int h, int channels) {
    GLenum internalFormat = GL_RGB8, dataFormat = GL_RGB;
    Formats(channels, internalFormat, dataFormat);
    uint32_t id = 0;
    glGenTextures(1, &id);
    if (id == 0) return 0;
    glBindTexture(GL_TEXTURE_2D, id);
    {
        SE_LOAD_SCOPE("texture: gpu upload");
        GLint align = 4;
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);  // (stb_image's rows are packed)
        glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, w, h, 0, dataFormat, GL_UNSIGNED_BYTE, data);
        glPixelStorei(GL_UNPACK_ALIGNMENT, align);
    }
    {
        SE_LOAD_SCOPE("texture: mip generation");
        glGenerateMipmap(GL_TEXTURE_2D);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    Anisotropy(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0);
    return id;
}

}  // namespace

// A picture being read on a worker: what the worker leaves for the GPU.
struct Texture::Pending {
    // Set by the worker when it is done. (Not the pool's own future: the job holds this, and the
    // pool's future holds the job until it is gone.)
    std::promise<void>       done;
    std::shared_future<void> job = done.get_future().share();
    bool                     ok  = false;
    // A plain picture: as decoded (the GPU makes its mip levels).
    std::unique_ptr<unsigned char, void (*)(void*)> raw{nullptr, stbi_image_free};
    int                                             w = 0, h = 0, channels = 0;
    // A cut-out: every level, RGBA.
    bool                              cutout   = false;
    float                             coverage = 0.0f;
    std::vector<std::vector<uint8_t>> levels;

    void DecodePlain(const std::string& path, bool onWorker) {
        SE_LOAD_SCOPE("texture: decode image");
        FlipRowsOnLoad(onWorker);
        unsigned char* d = stbi_load(path.c_str(), &w, &h, &channels, 0);
        raw.reset(d);
        ok = d != nullptr;
    }

    void DecodeCutout(const std::string& colourPath, const std::string& alphaPath, float cutoff, bool onWorker) {
        cutout = true;
        int                  aw = 0, ah = 0, an = 0, n = 0;
        unsigned char *      colour = nullptr, *alpha = nullptr;
        {
            SE_LOAD_SCOPE("texture: decode image");
            FlipRowsOnLoad(onWorker);
            colour = stbi_load(colourPath.c_str(), &w, &h, &n, 4);
            alpha  = stbi_load(alphaPath.c_str(), &aw, &ah, &an, 1);
        }
        if (!colour || !alpha || w < 1 || h < 1) {
            if (colour) stbi_image_free(colour);
            if (alpha) stbi_image_free(alpha);
            return;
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
        channels = 4;
        levels   = CutoutLevels(std::move(level), w, h, cutoff, coverage);
        ok       = true;
    }
};

Texture::Texture(const std::string& path) {
    LoadFromFile(path);
}

Texture::~Texture() {
    Release();
}

Texture::Texture(Texture&& other) noexcept
    : pending_(std::move(other.pending_)),
      id_(other.id_),
      path_(std::move(other.path_)),
      width_(other.width_),
      height_(other.height_),
      channels_(other.channels_) {
    if (pending_) Unregister(&other), Register(this);
    other.id_ = 0;
    other.width_ = 0;
    other.height_ = 0;
    other.channels_ = 0;
}

Texture& Texture::operator=(Texture&& other) noexcept {
    if (this != &other) {
        Release();
        pending_ = std::move(other.pending_);
        if (pending_) Unregister(&other), Register(this);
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
    if (pending_) Complete();
    glActiveTexture(GL_TEXTURE0 + slot);
    glBindTexture(GL_TEXTURE_2D, id_);
}

void Texture::Unbind() const {
    glBindTexture(GL_TEXTURE_2D, 0);
}

bool Texture::LoadFromFile(const std::string& path) {
    SE_LOAD_SCOPE("texture: file");
    path_ = path;
    auto p = std::make_shared<Pending>();
    if (!AsyncLoads()) {
        p->DecodePlain(path, false);
        p->done.set_value();
        if (!p->ok) {
            SE_LOG_ERROR("Texture: Failed to load image '{}'", path);
            return false;
        }
        width_ = p->w, height_ = p->h, channels_ = p->channels;
        pending_ = std::move(p);
        Register(this);
        Complete();
        return id_ != 0;
    }
    // The header now (the size, and whether it is a picture at all); the rest on a worker.
    {
        SE_LOAD_SCOPE("texture: read header");
        if (!stbi_info(path.c_str(), &width_, &height_, &channels_)) {
            SE_LOG_ERROR("Texture: Failed to load image '{}'", path);
            width_ = height_ = channels_ = 0;
            return false;
        }
    }
    LoadJobs().Submit([p, path] {
        try {
            p->DecodePlain(path, true);
        } catch (...) {
            p->ok = false;  // (out of memory: a texture that failed, not a wait for ever)
        }
        p->done.set_value();
    });
    pending_ = std::move(p);
    Register(this);
    return true;
}

void Texture::Complete() const {
    std::shared_ptr<Pending> p = std::move(pending_);
    pending_.reset();
    Unregister(this);
    if (!p) return;
    {
        SE_LOAD_SCOPE("texture: wait for decode");
        p->job.wait();
    }
    if (!p->ok) {
        SE_LOG_ERROR("Texture: Failed to load image '{}'", path_);
        return;
    }
    // (Sent at its first use, possibly in the middle of a draw: the texture bound to the unit in
    // use is left as it was.)
    GLint bound = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    if (p->cutout) {
        id_ = UploadLevels(p->levels, p->w, p->h, true);
        SE_LOG_INFO("Texture: cut-out '{}' ({}x{}, {:.0f}% kept, {} levels)", path_, p->w, p->h, p->coverage * 100.0f, p->levels.size());
    } else {
        id_ = UploadPlain(p->raw.get(), p->w, p->h, p->channels);
        if (p->channels < 1 || p->channels > 4) SE_LOG_WARN("Texture: Unsupported channel count {} for '{}', treating as RGB", p->channels, path_);
        SE_LOG_INFO("Texture: Loaded '{}' ({}x{}, {} channels)", path_, p->w, p->h, p->channels);
    }
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(bound));
}

int Texture::FinishLoads() {
    std::vector<const Texture*> waiting;
    {
        std::lock_guard<std::mutex> g(g_pendingLock);
        waiting.assign(g_pending.begin(), g_pending.end());
    }
    int sent = 0;
    for (const Texture* t : waiting) {
        bool still = false;
        {
            std::lock_guard<std::mutex> g(g_pendingLock);
            still = g_pending.count(t) != 0;
        }
        if (still && t->pending_) t->Complete(), ++sent;
    }
    return sent;
}

int Texture::PendingLoads() {
    std::lock_guard<std::mutex> g(g_pendingLock);
    return static_cast<int>(g_pending.size());
}

void Texture::Release() {
    if (pending_) {
        // (A worker still decoding keeps what it writes into alive itself.)
        Unregister(this);
        pending_.reset();
    }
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
    if (channels < 1 || channels > 4) SE_LOG_WARN("Texture: Unsupported channel count {} for memory texture, treating as RGB", channels);
    id_ = UploadPlain(data, width_, height_, channels_);
    if (id_ == 0) {
        SE_LOG_ERROR("Texture: Failed to generate OpenGL texture for memory data");
        return false;
    }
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

std::shared_ptr<Texture> Texture::CreateCutoutFromPixels(std::vector<uint8_t> level, int w, int h, float cutoff, const std::string& name, bool repeat) {
    if (w < 1 || h < 1 || level.size() < static_cast<size_t>(w) * h * 4) return nullptr;
    float coverage = 0.0f;
    const std::vector<std::vector<uint8_t>> levels = CutoutLevels(std::move(level), w, h, cutoff, coverage);
    auto texture       = std::make_shared<Texture>();
    texture->path_     = name;
    texture->width_    = w;
    texture->height_   = h;
    texture->channels_ = 4;
    texture->id_       = UploadLevels(levels, w, h, repeat);
    SE_LOG_INFO("Texture: cut-out '{}' ({}x{}, {:.0f}% kept, {} levels)", name, w, h, coverage * 100.0f, levels.size());
    return texture;
}

std::shared_ptr<Texture> Texture::CreateCutout(const std::string& colourPath, const std::string& alphaPath, float cutoff) {
    SE_LOAD_SCOPE("texture: cut-out file");
    static std::mutex                                    lock;
    static std::map<std::string, std::weak_ptr<Texture>> made;
    const std::string key = colourPath + "|" + alphaPath + "|" + std::to_string(cutoff);
    {
        std::lock_guard<std::mutex> g(lock);
        auto it = made.find(key);
        if (it != made.end())
            if (auto t = it->second.lock()) return t;
    }
    auto texture   = std::make_shared<Texture>();
    texture->path_ = colourPath;
    auto p         = std::make_shared<Pending>();
    if (!AsyncLoads()) {
        p->DecodeCutout(colourPath, alphaPath, cutoff, false);
        p->done.set_value();
        if (!p->ok) {
            SE_LOG_ERROR("Texture: cut-out '{}' + '{}' could not be read", colourPath, alphaPath);
            return nullptr;
        }
        texture->width_ = p->w, texture->height_ = p->h, texture->channels_ = 4;
        texture->pending_ = std::move(p);
        Register(texture.get());
        texture->Complete();
    } else {
        int w = 0, h = 0, n = 0, aw = 0, ah = 0, an = 0;
        {
            SE_LOAD_SCOPE("texture: read header");
            if (!stbi_info(colourPath.c_str(), &w, &h, &n) || !stbi_info(alphaPath.c_str(), &aw, &ah, &an) || w < 1 || h < 1) {
                SE_LOG_ERROR("Texture: cut-out '{}' + '{}' could not be read", colourPath, alphaPath);
                return nullptr;
            }
        }
        texture->width_ = w, texture->height_ = h, texture->channels_ = 4;
        LoadJobs().Submit([p, colourPath, alphaPath, cutoff] {
            try {
                p->DecodeCutout(colourPath, alphaPath, cutoff, true);
            } catch (...) {
                p->ok = false;
            }
            p->done.set_value();
        });
        texture->pending_ = std::move(p);
        Register(texture.get());
    }
    std::lock_guard<std::mutex> g(lock);
    made[key] = texture;
    return texture;
}

}  // namespace se
