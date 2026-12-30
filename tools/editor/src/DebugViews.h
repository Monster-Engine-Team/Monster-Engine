#pragma once
// The renderer's debug views, by category: what the viewport's Debug menu offers. One at a time.
#include <algorithm>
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
        Gi,        // ScreenProbeConfig::DebugView
        Overdraw   // OverdrawView, coloured over the finished picture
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
    // The viewport does not show the final picture as it is.
    bool Changes(se::SceneRenderer& renderer) const;
    // Overdraw is shown: nothing of the editor's own is to be drawn into the picture.
    bool Counting() const {
        return counts_;
    }
    // The one with this id; null: there is none.
    static const DebugView* Find(const std::string& id);

    // Around the drawing of the viewport alone: thumbnails and previews use the same renderer.
    // The picture is width x height, into the framebuffer that is bound.
    void Begin(se::SceneRenderer& renderer, int width, int height);
    void End(se::SceneRenderer& renderer, int width, int height) const;

    void Menu(se::SceneRenderer& renderer);  // what is in the popup
    void MeterWindow(se::SceneRenderer& renderer);  // the picture meter's scopes, if it is open
    // debug_view in the engine's console: chooses one by its id, or lists them.
    void AddCommand();
    // How far debug_fly takes the camera forward in a frame of `seconds`.
    float Flown(float seconds) {
        const float now = std::min(seconds, flyFor_);
        flyFor_ -= now;
        return now * flySpeed_;
    }

   private:
    void             PassMenu();  // which pass's overdraw is shown
    void             DetailMenu(se::SceneRenderer& renderer);
    static void      Set(se::SceneRenderer& renderer, const DebugView& view, bool on);
    const DebugView* chosen_ = nullptr;
    float            voxel_  = 0.0f;  // m, on its slider
    float            flySpeed_ = 0.0f, flyFor_ = 0.0f;  // m/s, and the seconds left of it
    bool             meter_  = false;  // the picture meter is open
    bool             counts_ = false;  // overdraw is counted for a view chosen here
};

}  // namespace mst
