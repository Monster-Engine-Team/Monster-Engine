#pragma once

#include <string>
#include <vector>

#include "Engine.h"
#include "UIWidgetTree.h"

namespace ued {

// A .rml file and the .rcss of the same name beside it, with undo.
class UIDocument {
   public:
    UIDocument();

    void New();
    // On an error the document is as it was.
    bool Load(const std::string& filepath, std::string* error = nullptr);
    bool Save(std::string* error = nullptr);
    bool SaveAs(const std::string& filepath, std::string* error = nullptr);

    bool IsDirty() const {
        return dirty_;
    }
    // After every change. The changes up to the next Commit are one step to undo.
    void SetDirty() {
        dirty_ = changed_ = true;
    }
    void Commit();

    bool CanUndo() const {
        return at_ > 0 || changed_;
    }
    bool CanRedo() const {
        return at_ + 1 < steps_.size() && !changed_;
    }
    void Undo();
    void Redo();

    const std::string& GetFilePath() const {
        return filepath_;
    }
    const std::string& GetTitle() const {
        return title_;
    }

    UIWidgetTree& GetWidgetTree() {
        return widgetTree_;
    }
    const UIWidgetTree& GetWidgetTree() const {
        return widgetTree_;
    }

    std::string& GetStyleContent() {
        return styleContent_;
    }

    // The document with the style sheet as it is now, saved or not.
    std::string PreviewRml();

   private:
    struct Step {
        se::Scope<UIWidgetNode> root;
        std::string             style;
    };
    void Restore();
    void Restart();  // forgets the steps; the document as it is is the saved one
    void SetPath(const std::string& filepath);

    std::string filepath_;
    std::string title_   = "Untitled";
    bool        dirty_   = false;
    bool        changed_ = false;  // since the last step
    bool        crlf_    = false;  // the file's line ends

    UIWidgetTree widgetTree_;
    std::string  styleContent_;

    std::vector<Step> steps_;
    size_t            at_    = 0;
    ptrdiff_t         saved_ = 0;  // the step that is in the file; -1: none any more
};

}  // namespace ued
