#include "UIWidgetTree.h"

#include <sstream>
#include <algorithm>
#include <cstdlib>
#include <set>
#include <cctype>

#include "RmlReader.h"
#include "engine/Log.h"

namespace ued {

bool UIWidgetNode::IsBlankText() const {
    return IsText() && std::all_of(textContent.begin(), textContent.end(),
                                   [](unsigned char c) { return std::isspace(c) != 0; });
}

bool UIWidgetNode::Contains(const UIWidgetNode* node) const {
    for (; node; node = node->parent)
        if (node == this) return true;
    return false;
}

se::Scope<UIWidgetNode> UIWidgetNode::Clone() const {
    auto copy         = se::CreateScope<UIWidgetNode>();
    copy->uid         = uid;
    copy->id          = id;
    copy->type        = type;
    copy->textContent = textContent;
    copy->glued       = glued;
    copy->attributes  = attributes;
    copy->styles      = styles;
    for (const auto& child : children) {
        copy->children.push_back(child->Clone());
        copy->children.back()->parent = copy.get();
    }
    return copy;
}

UIWidgetTree::UIWidgetTree() {
    Clear();
}

static UIWidgetNode* Find(UIWidgetNode* node, int uid) {
    if (node->uid == uid) return node;
    for (const auto& child : node->children)
        if (auto* found = Find(child.get(), uid)) return found;
    return nullptr;
}

void UIWidgetTree::SetRoot(se::Scope<UIWidgetNode> root) {
    const int selected = selected_ ? selected_->uid : 0;
    root_              = std::move(root);
    selected_          = selected ? Find(root_.get(), selected) : nullptr;
}

// Gives a tree that was read its numbers and parents, and keeps new names off the ones it has.
void UIWidgetTree::Number(UIWidgetNode& node) {
    node.uid = nextUid_++;
    if (node.id.starts_with("widget_")) nextId_ = std::max(nextId_, std::atoi(node.id.c_str() + 7) + 1);
    for (const auto& child : node.children) {
        child->parent = &node;
        Number(*child);
    }
}

bool UIWidgetTree::ReadRml(const std::string& rml, std::string* error) {
    RmlParts parts;
    if (!ReadRmlFile(rml, parts, error)) return false;
    head_     = std::move(parts.head);
    tail_     = std::move(parts.tail);
    root_     = std::move(parts.body);
    selected_ = nullptr;
    nextId_   = 1;
    Number(*root_);
    return true;
}

UIWidgetNode* UIWidgetTree::AddWidget(UIWidgetNode* parent, const std::string& type) {
    if (parent && (parent->IsText() || parent->IsRaw())) parent = parent->parent;
    if (!parent) parent = root_.get();
    
    auto node = se::CreateScope<UIWidgetNode>();
    node->uid = nextUid_++;
    node->id = "widget_" + std::to_string(nextId_++);
    node->type = type;
    node->parent = parent;
    
    UIWidgetNode* rawPtr = node.get();
    parent->children.push_back(std::move(node));
    
    SE_LOG_INFO("Added widget '{}' of type '{}' to parent '{}'", rawPtr->id, type, parent->id);
    return rawPtr;
}

void UIWidgetTree::RemoveWidget(UIWidgetNode* node) {
    if (!node || !node->parent) return;
    
    auto& siblings = node->parent->children;
    auto it = std::find_if(siblings.begin(), siblings.end(),
        [node](const se::Scope<UIWidgetNode>& ptr) { return ptr.get() == node; });
    
    if (it != siblings.end()) {
        if (node->Contains(selected_)) selected_ = nullptr;
        SE_LOG_INFO("Removed widget '{}'", node->id);
        siblings.erase(it);
    }
}

void UIWidgetTree::MoveWidget(UIWidgetNode* node, UIWidgetNode* newParent, int index) {
    if (!node || !node->parent || !newParent) return;
    if (node->Contains(newParent)) return;  // (into itself)
    
    auto& oldSiblings = node->parent->children;
    auto it = std::find_if(oldSiblings.begin(), oldSiblings.end(),
        [node](const se::Scope<UIWidgetNode>& ptr) { return ptr.get() == node; });
    
    if (it != oldSiblings.end()) {
        se::Scope<UIWidgetNode> nodePtr = std::move(*it);
        oldSiblings.erase(it);
        
        nodePtr->parent = newParent;
        
        if (index < 0 || index >= static_cast<int>(newParent->children.size())) {
            newParent->children.push_back(std::move(nodePtr));
        } else {
            newParent->children.insert(newParent->children.begin() + index, std::move(nodePtr));
        }
        
        SE_LOG_INFO("Moved widget '{}' to new parent '{}'", node->id, newParent->id);
    }
}

void UIWidgetTree::Clear() {
    root_       = se::CreateScope<UIWidgetNode>();
    root_->uid  = nextUid_++;
    root_->type = "body";
    selected_   = nullptr;
    nextId_     = 1;
    std::ostringstream ss;
    ss << "<rml>\n";
    ss << "<head>\n";
    ss << "  <title>Untitled</title>\n";
    ss << "  <style>\n";
    ss << "    body { display: block; width: 100%; height: 100%; background-color: #1e1e24; font-family: LatoLatin; font-size: 14px; }\n";
    ss << "    * { font-family: LatoLatin; }\n";
    ss << "    div { display: block; min-width: 50px; min-height: 30px; background-color: #2d2d35; padding: 8px; margin: 4px; border-width: 1px; border-color: #505060; }\n";
    ss << "    button { display: inline-block; min-width: 80px; min-height: 32px; background-color: #4a90d9; padding: 8px 16px; color: #ffffff; border-width: 0px; }\n";
    ss << "    button:hover { background-color: #5aa0e9; }\n";
    ss << "    h1, h2, h3, p, span { display: block; color: #eeeeee; min-height: 20px; }\n";
    ss << "    h1 { font-size: 24px; min-height: 30px; }\n";
    ss << "    h2 { font-size: 20px; min-height: 26px; }\n";
    ss << "    p { font-size: 14px; min-height: 18px; }\n";
    ss << "    input { display: block; min-width: 100px; min-height: 28px; background-color: #333340; border-width: 1px; border-color: #555565; padding: 6px; color: #ffffff; }\n";
    ss << "    input.range { min-width: 150px; min-height: 20px; background-color: #333340; }\n";
    ss << "    input.checkbox { min-width: 24px; min-height: 24px; max-width: 24px; max-height: 24px; }\n";
    ss << "    progress { display: block; min-width: 120px; min-height: 16px; background-color: #333340; }\n";
    ss << "    ul, ol { display: block; min-height: 40px; background-color: #252530; padding: 8px; margin: 4px; }\n";
    ss << "    li { display: block; min-height: 24px; padding: 4px; }\n";
    ss << "    img { width: 64px; height: 64px; background-color: #3a3a45; }\n";
    ss << "  </style>\n";
    ss << "</head>\n";
    head_ = ss.str();
    tail_ = "\n</rml>\n";
}

// Helper to check if string is a pure number (possibly with decimal)
static bool IsNumericValue(const std::string& val) {
    if (val.empty()) return false;
    bool hasDot = false;
    for (size_t i = 0; i < val.size(); i++) {
        char c = val[i];
        if (c == '.') {
            if (hasDot) return false;
            hasDot = true;
        } else if (!std::isdigit(c)) {
            return false;
        }
    }
    return true;
}

// Properties that need px units when given numeric values
static bool NeedsPxUnit(const std::string& prop) {
    static const std::set<std::string> pxProps = {
        "width", "height", "min-width", "min-height", "max-width", "max-height",
        "margin", "margin-top", "margin-right", "margin-bottom", "margin-left",
        "padding", "padding-top", "padding-right", "padding-bottom", "padding-left",
        "border", "border-width", "border-top-width", "border-right-width", "border-bottom-width", "border-left-width",
        "border-radius", "font-size", "top", "right", "bottom", "left"
    };
    return pxProps.find(prop) != pxProps.end();
}

// Format CSS value (add px if needed)
static std::string FormatCssValue(const std::string& prop, const std::string& val) {
    if (val.empty()) return val;
    
    // Skip if already has a unit or is a color/keyword
    if (val.find("px") != std::string::npos ||
        val.find("%") != std::string::npos ||
        val.find("em") != std::string::npos ||
        val.find("rem") != std::string::npos ||
        val.find("#") != std::string::npos ||
        val.find("rgb") != std::string::npos ||
        !IsNumericValue(val)) {
        return val;
    }
    
    // Add px to numeric values for properties that need it
    if (NeedsPxUnit(prop)) {
        return val + "px";
    }
    
    return val;
}

// Text as a file needs it. It may have entities already, and expressions in {{ }}.
static std::string EscapeText(const std::string& text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text.compare(i, 2, "{{") == 0) {
            const size_t end = text.find("}}", i);
            if (end != std::string::npos) {
                out += text.substr(i, end + 2 - i);
                i = end + 1;
                continue;
            }
        }
        if (text[i] == '<') {
            out += "&lt;";
        } else if (text[i] == '>') {
            out += "&gt;";
        } else if (text[i] == '&') {
            size_t end = i + 1;
            while (end < text.size() && (std::isalnum(static_cast<unsigned char>(text[end])) || text[end] == '#')) ++end;
            out += end > i + 1 && end < text.size() && text[end] == ';' ? "&" : "&amp;";
        } else {
            out += text[i];
        }
    }
    return out;
}

static void WriteAttribute(std::string& out, const std::string& key, const std::string& value) {
    if (key.empty()) return;
    out += " " + key + "=\"";
    for (const char c : value) {
        if (c == '"') {
            out += "&quot;";
        } else {
            out += c;
        }
    }
    out += "\"";
}

static void WriteNode(std::string& out, const UIWidgetNode& node, int indent) {
    if (node.IsRaw()) {
        out += node.textContent;
        return;
    }
    if (node.IsText()) {
        out += EscapeText(node.textContent);
        return;
    }
    // Two of the palette's types are kinds of <input>, with a class for their look.
    const bool        input = node.type == "range" || node.type == "checkbox";
    const std::string tag   = input ? "input" : node.type;
    out += "<" + tag;
    if (!node.id.empty()) WriteAttribute(out, "id", node.id);
    std::string classes = input ? node.type : "";
    if (input) WriteAttribute(out, "type", node.type);
    for (const auto& [key, value] : node.attributes)
        if (input && key == "class" && !value.empty()) classes += " " + value;
    if (input) WriteAttribute(out, "class", classes);
    for (const auto& [key, value] : node.attributes)
        if (!input || key != "class") WriteAttribute(out, key, value);
    std::string styles;
    for (const auto& [prop, value] : node.styles) {
        if (value.empty()) continue;
        styles += (styles.empty() ? "" : " ") + prop + ": " + FormatCssValue(prop, value) + ";";
    }
    if (!styles.empty()) WriteAttribute(out, "style", styles);

    if (node.children.empty() && node.textContent.empty()) {
        out += "/>";
        return;
    }
    out += ">";
    out += tag == "style" || tag == "script" ? node.textContent : EscapeText(node.textContent);
    // Beside text a new line would be a space that the player sees.
    bool written = !node.textContent.empty();
    for (const auto& child : node.children) written |= child->IsText();
    for (const auto& child : node.children) {
        if (!written && !child->glued) out += "\n" + std::string((indent + 1) * 2, ' ');
        WriteNode(out, *child, indent + 1);
    }
    if (!written && !node.children.empty() && !node.children.back()->glued)
        out += "\n" + std::string(indent * 2, ' ');
    out += "</" + tag + ">";
}

std::string UIWidgetTree::GenerateRml(const std::string* head) const {
    std::string out = head ? *head : head_;
    WriteNode(out, *root_, 0);
    return out + tail_;
}

}  // namespace ued
