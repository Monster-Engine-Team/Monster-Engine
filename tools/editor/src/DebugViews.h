#pragma once
// The renderer's debug views, by category: what the viewport's Debug menu offers. One at a time.
#include <string>
#include <vector>

namespace se {
class SceneRenderer;
}

namespace mst {

struct DebugView {
    enum class Source {
        Surface,   // SceneRenderer::SetDebugMode
        Unlit,     // SceneRenderer::SetUnlit
        Cascades,  // SceneRenderer::SetVisualizeCascades
        Clusters,  // ClusterRenderer::View
        Gi         // ScreenProbeConfig::DebugView
    };
    const char* id;    // for the console: debug_view <id>
    const char* name;  // in the menu
    const char* legend;
    Source      source;
    int         number;
};

struct DebugCategory {
    const char*            name;
    std::vector<DebugView> views;
};

const std::vector<DebugCategory>& DebugCategories();

class DebugViews {
   public:
    void Choose(const DebugView* view) {
        chosen_ = view;
    }  // null: the picture as it is
    const DebugView* Chosen() const {
        return chosen_;
    }
    // The one with this id; null: there is none.
    static const DebugView* Find(const std::string& id);

    // Around the drawing of the viewport alone: thumbnails and previews use the same renderer.
    void Begin(se::SceneRenderer& renderer) const;
    void End(se::SceneRenderer& renderer) const;

    void Menu(se::SceneRenderer& renderer);  // what is in the popup
    // debug_view in the engine's console: chooses one by its id, or lists them.
    void AddCommand();

   private:
    void             DetailMenu(se::SceneRenderer& renderer);
    static void      Set(se::SceneRenderer& renderer, const DebugView& view, bool on);
    const DebugView* chosen_ = nullptr;
    float            voxel_  = 0.0f;  // m, on its slider
};

}  // namespace mst
