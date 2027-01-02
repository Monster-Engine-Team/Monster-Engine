#pragma once

#include <se_pch.h>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <memory>

// Forward declare FreeType types
typedef struct FT_LibraryRec_* FT_Library;

namespace se::ui {

class UIFont;

/**
 * @class UIFontManager
 * @brief Singleton managing font loading and caching
 *
 * Uses FreeType for glyph rasterization. Caches fonts by path+size.
 */
class UIFontManager {
public:
    static UIFontManager& Get();
    
    // Lifecycle
    bool Initialize();
    void Shutdown();
    bool IsInitialized() const { return initialized_; }
    // Another number once the fonts, and so their textures, were thrown away.
    uint32_t Generation() const { return generation_; }
    
    // Font loading
    std::shared_ptr<UIFont> LoadFont(const std::string& path, float fontSize, float outline = 0.0f, float blur = 0.0f);
    std::shared_ptr<UIFont> GetDefaultFont(float fontSize = 16.0f, float outline = 0.0f, float blur = 0.0f);

    // A font file under a stable id for UICanvas2D::DrawText (0 is the default font). The same
    // path gives the same id. A file that fails to load falls back to the default font.
    uint32_t RegisterFont(const std::string& path);
    std::shared_ptr<UIFont> GetFont(uint32_t fontId, float fontSize, float outline = 0.0f, float blur = 0.0f);
    
    // Set default font path
    void SetDefaultFontPath(const std::string& path) { defaultFontPath_ = path; }
    
    // FreeType access
    FT_Library GetFTLibrary() const { return ftLibrary_; }
    
private:
    UIFontManager() = default;
    ~UIFontManager();
    
    UIFontManager(const UIFontManager&) = delete;
    UIFontManager& operator=(const UIFontManager&) = delete;
    
    std::string MakeCacheKey(const std::string& path, float size, float outline, float blur) const;
    
private:
    FT_Library ftLibrary_ = nullptr;
    bool initialized_ = false;
    uint32_t generation_ = 0;
    
    std::string defaultFontPath_ = "assets/fonts/Roboto-Regular.ttf";
    
    // Cache: "path|size" -> Font
    std::unordered_map<std::string, std::shared_ptr<UIFont>> fontCache_;
    std::vector<std::string> registeredPaths_;  // index + 1 = font id
    std::unordered_set<std::string> failedKeys_;  // loads that failed, so they are not retried every frame
};

}  // namespace se::ui
