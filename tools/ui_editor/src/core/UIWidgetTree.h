#pragma once

#include <string>
#include <utility>
#include <vector>

#include "Engine.h"

namespace ued {

struct UIWidgetNode {
    int         uid = 0;  // its own in the document, also after an undo
    std::string id;
    std::string type;           // the tag: "div", "button"... "range" and "checkbox" are <input>s
    std::string textContent;    // before the first child, as written in the file: "a &lt; b"
    bool        glued = false;  // no space before it in the file

    std::vector<std::pair<std::string, std::string>> attributes;
    std::vector<std::pair<std::string, std::string>> styles;

    std::vector<se::Scope<UIWidgetNode>> children;
    UIWidgetNode*                        parent = nullptr;

    // Two kinds are no elements: text between children, and a comment, written back as it was.
    bool IsText() const {
        return type == "#text";
    }
    bool IsRaw() const {
        return type == "#raw";
    }
    bool                    IsBlankText() const;
    bool                    Contains(const UIWidgetNode* node) const;  // itself too
    se::Scope<UIWidgetNode> Clone() const;
};

class UIWidgetTree {
   public:
    UIWidgetTree();

    UIWidgetNode* GetRoot() {
        return root_.get();
    }
    const UIWidgetNode* GetRoot() const {
        return root_.get();
    }
    // Keeps the selection if the new tree has that node too.
    void SetRoot(se::Scope<UIWidgetNode> root);

    UIWidgetNode* GetSelected() {
        return selected_;
    }
    void SetSelected(UIWidgetNode* node) {
        selected_ = node;
    }

    UIWidgetNode* AddWidget(UIWidgetNode* parent, const std::string& type);
    void          RemoveWidget(UIWidgetNode* node);
    void          MoveWidget(UIWidgetNode* node, UIWidgetNode* newParent, int index = -1);

    void Clear();

    // Reads a whole .rml file. On an error the tree is as it was, and `error` has the line.
    bool ReadRml(const std::string& rml, std::string* error);
    // The whole file: what is around the body is as it was read. `head` stands in for the part
    // before the body.
    std::string GenerateRml(const std::string* head = nullptr) const;

    // From the start of the file to <body>.
    std::string& GetHead() {
        return head_;
    }

   private:
    void Number(UIWidgetNode& node);

    int nextId_  = 1;
    int nextUid_ = 1;

    std::string             head_, tail_;
    se::Scope<UIWidgetNode> root_;
    UIWidgetNode*           selected_ = nullptr;
};

}  // namespace ued
