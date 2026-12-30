#pragma once
/**
 * StillModels.h - The models of a scene in blocks of kBlock, in their storage's order. A block none of whose models
 * changed for kSettled frames is kept as it was placed (StillParts.h) and placed again whole. SE_STILL_BLOCKS=0: none are.
 */
#include <array>
#include <cstdint>
#include <glm.hpp>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

#include "engine/renderer/StillParts.h"

namespace se {

class Model;
class SceneRenderer;
class Shader;
class SubMesh;

class StillModels {
   public:
    static constexpr size_t   kBlock   = 64;
    static constexpr uint32_t kSettled = 8;   // frames
    static constexpr uint32_t kAgain   = 32;  // ... between two tries of a block that could not be kept

    // A model as it is submitted.
    struct Seen {
        const Model* model = nullptr;  // null: nothing drawn
        glm::mat4    world{1.0f};
        bool         casts = true, receives = true, posed = false;
        bool         operator==(const Seen&) const = default;
    };
    // The part whose look a shader is left with (RenderSystem::SubmitModels).
    using LastLooks = std::vector<std::pair<std::shared_ptr<Shader>, const SubMesh*>>;

    static bool On();
    void        Begin(size_t models);
    // The models of block `b` this frame (from any thread, a block each).
    void Look(size_t b, const std::array<Seen, kBlock>& now);
    const std::array<Seen, kBlock>& Models(size_t b) const { return blocks_[b].was; }
    // True: placed as they were, nothing to submit.
    bool Place(size_t b, SceneRenderer& renderer, LastLooks& looks);
    // Between the two, the block's models are submitted. `owners`: held while the block is kept.
    void BeginSubmit(size_t b, SceneRenderer& renderer);
    void EndSubmit(size_t b, SceneRenderer& renderer, const std::vector<std::shared_ptr<Model>>& owners, const LastLooks& looks);
    size_t Kept() const { return kept_; }  // blocks placed as they were this frame

   private:
    struct Block {
        std::array<Seen, kBlock>                                 was;
        uint32_t                                                 same = 0;  // frames in a row
        bool                                                     kept = false, keeping = false;
        StillParts                                               parts;
        std::vector<std::pair<std::shared_ptr<Model>, uint64_t>> models;  // and what their parts were (Parts)
        LastLooks                                                looks;
    };
    uint64_t Parts(const Model& model);  // a number for a model's meshes and materials, worked out once a frame

    std::vector<Block>                         blocks_;
    std::unordered_map<const Model*, uint64_t> partsOf_;
    size_t                                     kept_ = 0;
};

}  // namespace se
