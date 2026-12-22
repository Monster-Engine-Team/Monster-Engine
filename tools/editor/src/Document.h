#pragma once
/**
 * Document.h - the open scene: the one being edited, its undo steps and its file, and the copy of
 * it that runs while the game plays.
 */
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "engine/ecs/Scene.h"

namespace mst {

class Document {
   public:
    Document();
    ~Document();

    // The scene on screen: the running one while the game plays, else the edited one.
    se::Scene& Scene() {
        return play_ ? *play_ : *edit_;
    }

    // ---- file
    void                         New();
    bool                         Open(const std::filesystem::path& path,
                                      std::string*                 error);  // a scene, or a .mstmap to turn into one
    bool                         Save(const std::filesystem::path& path, std::string* error);
    const std::filesystem::path& Path() const {  // empty until saved
        return path_;
    }
    std::string Name() const;
    bool        Unsaved() const {
        return touched_ || history_[at_].text != saved_;
    }

    // ---- editing
    se::Entity Selected() const;
    void       Select(se::Entity entity);
    // Something in the scene was changed. The step to undo is made once the change ends: a drag is
    // one.
    void Touch() {
        touched_ = !play_;
    }
    void EndFrame(bool stillChanging);
    bool CanUndo() const {
        return !play_ && (at_ > 0 || touched_);
    }
    bool CanRedo() const {
        return !play_ && at_ + 1 < history_.size();
    }
    void Undo();
    void Redo();

    se::Entity Duplicate(se::Entity entity);  // with its children, beside it

    // ---- playing
    bool Playing() const {
        return play_ != nullptr;
    }
    bool Paused() const {
        return paused_;
    }
    void Play();
    void Stop();
    void SetPaused(bool paused) {
        paused_ = paused;
    }
    void StepOnce() {
        step_ = true;
    }
    void Update(float dt);

    // Around a change of the game's code: no component of it may be alive meanwhile.
    void LetGo();
    void TakeBack();

   private:
    struct Snapshot {
        std::string text;
        int         selected = 0;  // the entity's id in the text; 0 for none
    };
    Snapshot Take();
    void     Commit();
    void     Restore(const Snapshot& snapshot);
    void     Reset(std::unique_ptr<se::Scene> scene);  // a scene with no past
    void     Show();

    std::unique_ptr<se::Scene> edit_, play_;
    std::filesystem::path      path_;
    se::Entity                 selected_;
    std::vector<Snapshot>      history_;  // history_[at_] is the scene as it is, unless touched_
    size_t                     at_      = 0;
    bool                       touched_ = false;
    std::string                saved_;  // the text in the file
    bool                       paused_ = false, step_ = false;
    Snapshot                   letGo_;
};

}  // namespace mst
