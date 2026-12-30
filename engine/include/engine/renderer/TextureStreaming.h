#pragma once
/**
 * TextureStreaming.h - Of each picture, the mip levels its nearest use can show, and no finer ones.
 *
 * SceneRenderer asks, for every mesh it is given (TextureWants), for the detail its maps are seen in: from the distance
 * to the mesh's box, how densely its maps lie on it and the height of the picture, not from whether it is in view, so
 * turning round loads nothing. Before anything is drawn, Update sends what is missing: at once where this frame would
 * show it, read on a worker and within kBytesAFrame where only the margin (kAhead) wants it, so that a level is there
 * before it is seen. What nothing wanted for kIdleFrames goes, sooner over the pool's size (SE_TEXTURE_POOL, MB), and a
 * pool too small for what is wanted takes a level off everything.
 *
 * A level that comes or goes makes a new image under the same texture name, read again from where the texture came
 * from (the BlockTextureCache). Vulkan only: OpenGL refuses new storage for such a texture. A texture nobody asks
 * about (one drawn some other way) keeps every level. Off unless SE_TEXTURE_STREAM=1.
 */
#include <atomic>
#include <cstdint>
#include <functional>
#include <glm.hpp>
#include <limits>
#include <memory>
#include <vector>

#include "engine/renderer/BlockTextureCache.h"

namespace se {

struct TextureMaterial;
class VertexArray;

// The picture of one Texture whose levels come and go. Used from the thread that owns the graphics context.
class StreamedPicture {
   public:
    using Reader = std::function<BlockPicture()>;  // called on a worker

    explicit StreamedPicture(Reader read);
    ~StreamedPicture();
    StreamedPicture(const StreamedPicture&)            = delete;
    StreamedPicture& operator=(const StreamedPicture&) = delete;

    // Something is drawn with it on which a pixel covers so much of its width (0: too little to say, all of it).
    void Ask(float uvPerPixel) { asked_ = asked_ < uvPerPixel ? asked_ : uvPerPixel; }
    // The first level to send of `picture`, on its way to the GPU for the first time. `last`: the coarsest it may show.
    int FirstAtLoad(const BlockPicture& picture, int last);
    // It is on the GPU as `texture`, from FirstAtLoad's level on.
    void Loaded(uint32_t texture) { texture_ = texture; }

    int      First() const { return first_; }
    uint64_t Released() const { return Bytes(0) - Bytes(first_); }  // of the levels it is without

   private:
    friend class TextureStreaming;
    static constexpr float kNobody = std::numeric_limits<float>::infinity();
    struct Reading {
        std::atomic<bool> done{false};
        BlockPicture      picture;
    };

    int      LevelFor(float uvPerPixel) const;  // the finest level it reads at such a scale
    uint64_t Bytes(int first) const;            // of the levels from `first` on
    void     StartReading();
    void     Send(int first);

    Reader                   read_;
    std::shared_ptr<Reading> reading_;
    std::vector<uint32_t>    levelBytes_;
    BlockFormat              format_  = BlockFormat::None;
    uint32_t                 texture_ = 0;
    int                      w_ = 0, h_ = 0, first_ = 0, last_ = 0;
    int                      idle_  = 0;  // updates since its finest level was wanted
    float                    asked_ = kNobody;
    bool                     managed_ = false;  // asked for at least once
};

class TextureStreaming {
   public:
    struct Totals {
        uint64_t released = 0, sent = 0;           // bytes: not on the GPU now; sent since the start
        uint32_t pictures = 0, grown = 0, atOnce = 0, shrunk = 0;  // atOnce: of `grown`, those a frame waited for
        int      bias = 0;
    };

    static bool   Enabled();
    static Totals Now();
    // Once a frame, after everything is submitted and before anything is drawn.
    static void Update();
    // (Tests.) In place of SE_TEXTURE_POOL, in bytes.
    static void SetPool(uint64_t bytes);

   private:
    static int  BiasFor(uint64_t pool);
    static bool Step(StreamedPicture& p, int bias, bool crowded, uint64_t& left);
};

// What the meshes submitted this frame want of their maps.
class TextureWants {
   public:
    void BeginFrame(const glm::vec3& eye, const glm::mat4& projection, int pictureHeight);
    void Ask(VertexArray& mesh, const TextureMaterial* look, const glm::mat4* worlds, size_t copies) const;
    bool On() const { return on_; }
    // The uv a pixel covers on the nearest of the copies, and the least it can be on any within `sphere` no larger than `scale`.
    float Wanted(VertexArray& mesh, const glm::mat4* worlds, size_t copies) const;
    float Least(VertexArray& mesh, const glm::vec4& sphere, float scale) const;
    static void AskAll(const TextureMaterial& look, float uvPerPixel);
    // A mesh of a character standing at `feet`, seen or not (it may turn up from one frame to the next). `uvPerMetre`: 0, cannot say.
    void AskFigure(const TextureMaterial* look, float uvPerMetre, const glm::vec3& feet) const;

   private:
    float Distance(const VertexArray& mesh, const glm::mat4& world, float scale) const;

    glm::vec3 eye_{0.0f};
    float     spread_ = 0.0f;  // how much of a metre a pixel covers a metre away; 0: ask for everything
    bool      on_     = false;
};

}  // namespace se
