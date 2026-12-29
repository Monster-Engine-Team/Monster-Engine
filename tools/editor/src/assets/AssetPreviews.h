#pragma once
/**
 * AssetPreviews.h - small pictures of the project's files, made in the background as they are
 * shown and kept in the project's cache (saved/cache/preview).
 */
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "AssetFile.h"

namespace mst {

struct AssetPreview {
    bool                   ready   = false;
    uint32_t               texture = 0;  // the top row first; 0: nothing to show but its icon
    int                    width = 0, height = 0;
    std::string            kind;  // as in AssetFile
    std::vector<AssetFact> facts;
};

class AssetPreviews {
   public:
    AssetPreviews();
    ~AssetPreviews();

    // Asked again each frame it is shown: what is no longer asked for is not made.
    const AssetPreview& Get(const std::filesystem::path& path);

    // The picture of a scene, which only the viewport has: RGBA, the bottom row first.
    void Keep(const std::filesystem::path& path, const std::vector<uint8_t>& rgba, int width,
              int height);

    void Update();  // once a frame: what is done goes to the GPU

   private:
    struct State;
    std::unique_ptr<State> state_;
};

// A texture with the pixels in it: a new one for 0.
uint32_t ToTexture(uint32_t texture, const Pixels& pixels);

// The largest that keeps the picture's shape, in the middle of the room.
void DrawFitted(ImDrawList* list, uint32_t texture, int width, int height, ImVec2 low, ImVec2 high,
                float rounding = 0.0f, float alpha = 1.0f);

}  // namespace mst
