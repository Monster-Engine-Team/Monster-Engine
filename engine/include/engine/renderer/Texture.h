#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "engine/renderer/BlockTexture.h"
#include "engine/renderer/UsedTexels.h"

namespace se {

class StreamedPicture;

enum class TextureType {
    Albedo,
    Normal,
    Specular,
    AO,
    Emissive,
    Roughness,
    Metallic,
    Unknown
};

// How a picture read from a file is used, which says how it may be compressed.
enum class TextureUse {
    Colour,    // by its channels: BC4 for one, BC5 for two, BC7 for more
    NormalXY,  // a normal map whose shader reads x and y alone and works z out: BC5
    Fine,      // as Colour, with the encoder's best effort: what is looked at from close by
    Exact,     // never compressed
};

// A picture worked out in code. `recipe` names all it is made from, the version of that code too: its
// blocks are kept in the disk cache by it, and `rgba` is called (on a worker) only when they are not there.
struct MadePicture {
    std::string                           recipe;
    int                                   width = 0, height = 0;
    int                                   channels = 4;  // those that say something: 1 is read as red alone
    TextureUse                            use = TextureUse::Colour;
    std::function<std::vector<uint8_t>()> rgba;  // width x height, bottom row first
};

// What the textures read from files take on the graphics card now, and what they would uncompressed.
struct TextureMemory {
    uint64_t bytes = 0, uncompressedBytes = 0;
    int      textures = 0, compressed = 0;
};

// Textures read from files are decoded on the engine's worker threads (LoadJobs): Create returns
// at once (the file's header read: its size known, a file that is not a picture refused), and the
// picture goes to the GPU the first time the texture is used (Bind, GetId) or at FinishLoads,
// whichever comes first. A loader calls FinishLoads at the end of its step so that nothing is left
// for the first frame. SE_TEXTURE_ASYNC=0: each file read and sent when it is created, as before.
// A .dds file (BC1 to BC5) goes to the GPU still compressed, with the levels it holds; its rows are
// turned bottom first in the blocks themselves, as stb_image turns a PNG's. A BC7 one is decoded for
// it and compressed again.
// Any other picture is compressed the first time it is read and kept in the disk cache
// (BlockTextureCache), unless its use is Exact or its size does not suit blocks. SE_TEXTURE_BC=0:
// none is.
class Texture {
   public:
    Texture() = default;
    explicit Texture(const std::string& path, TextureUse use = TextureUse::Colour);
    ~Texture();

    Texture(const Texture&) = delete;
    Texture& operator=(const Texture&) = delete;
    Texture(Texture&& other) noexcept;
    Texture& operator=(Texture&& other) noexcept;

    static std::shared_ptr<Texture> Create(const std::string& path, TextureUse use = TextureUse::Colour);
    
    // The same for a picture of which a mesh shows only a part (UsedTexels.h): the rest stays out of its mip levels.
    // `light`: it is a colour. Not cached; null if it cannot be read.
    static std::shared_ptr<Texture> CreateUsed(const std::string& path, std::shared_ptr<const UsedTexels> used, bool light);

    static std::shared_ptr<Texture> CreateMade(const MadePicture& what);

    static std::shared_ptr<Texture> CreateFromMemory(
        const uint8_t* data,
        uint32_t width,
        uint32_t height,
        uint8_t channels,
        const std::string& debugName = "embedded"
    );

    // A colour map with its alpha from a second picture (a cut-out: leaves, grass), each mip level's
    // alpha scaled so that as much of it stays over `cutoff` as at full size (a cut-out mipmapped
    // the usual way thins away into nothing with distance), and the colour under the cut-away parts
    // spread in from the kept ones (no dark fringe where the filter reads across the edge).
    // Loaded once per (colour, alpha, cutoff); null if either picture cannot be read.
    static std::shared_ptr<Texture> CreateCutout(const std::string& colourPath, const std::string& alphaPath, float cutoff);
    // The same from pixels in memory (RGBA, `w` x `h`, bottom row first), not cached: a picture
    // made at run time (an impostor's). `repeat`: wrapped (else clamped at its edges).
    static std::shared_ptr<Texture> CreateCutoutFromPixels(std::vector<uint8_t> rgba, int w, int h, float cutoff, const std::string& name,
                                                           bool repeat = true);

    void Bind(uint32_t slot = 0) const;
    void Unbind() const;

    uint32_t GetId() const {
        if (pending_) Complete();
        return id_;
    }
    const std::string& GetPath() const { return path_; }
    int GetWidth() const { return width_; }
    int GetHeight() const { return height_; }
    int GetChannels() const { return channels_; }
    // A normal map kept as x and y alone: the shader works z out (uNormalFormat 1).
    bool HoldsXYOnly() const { return xyOnly_; }
    bool IsValid() const { return id_ != 0 || pending_; }
    bool IsPending() const { return pending_ != nullptr; }

    // Sends every texture still being decoded to the GPU (waiting for those not decoded yet).
    // From the thread that owns the GL context. Returns how many it sent.
    static int FinishLoads();
    // How many are still waiting to be sent.
    static int PendingLoads();

    // It is drawn this frame where a pixel covers so much of its width (TextureStreaming.h).
    void Ask(float uvPerPixel) const;

    static TextureMemory Memory();
    // The blocks it was compressed into when it was read; None for one that was not (or came as blocks).
    BlockFormat Compression() const;

   public:
    void SetFromGLHandle(uint32_t glHandle, int width, int height, int channels, const std::string& debugName);
    
   private:
    struct Pending;
    bool LoadFromFile(const std::string& path, TextureUse use);
    bool LoadFromMemory(const uint8_t* data, uint32_t width, uint32_t height, uint8_t channels);
    bool Start(std::shared_ptr<Pending> pending, bool streamed, std::function<void(Pending& into, bool onWorker)> read);
    void Release();
    void Complete() const;  // the pending picture to the GPU

    // What this one takes, counted in Memory().
    struct Held {
        uint64_t    bytes = 0, uncompressedBytes = 0;
        BlockFormat format = BlockFormat::None;
    };
    void CountMemory(const Held& now) const;

    mutable std::shared_ptr<Pending> pending_;
    mutable uint32_t id_ = 0;
    std::string path_;
    int width_ = 0;
    int height_ = 0;
    int channels_ = 0;
    bool xyOnly_ = false;
    std::shared_ptr<StreamedPicture> streamed_;  // null: all its levels stay
    mutable Held memory_;
};

}  // namespace se
