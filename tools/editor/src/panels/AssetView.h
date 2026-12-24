#pragma once
/**
 * AssetView.h - what the Inspector shows of a file: a preview one can turn, play or listen to, and
 * facts about it.
 */
#include <filesystem>
#include <memory>

#include "../Editor.h"

namespace mst {

class AssetView {
   public:
    AssetView();
    ~AssetView();

    void Draw(Editor& editor, const std::filesystem::path& path);
    void Close();  // the file is no longer shown: its sound stops, its model leaves the memory

   private:
    struct State;
    void Picture(Editor& editor);
    void Clips();
    void SoundBar(ImVec2 low, ImVec2 high);
    void Buttons(Editor& editor);
    void Facts(Editor& editor);

    std::unique_ptr<State> state_;
};

}  // namespace mst
