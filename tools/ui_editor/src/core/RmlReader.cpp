#include "RmlReader.h"

#include <algorithm>
#include <cctype>
#include <sstream>

namespace ued {
namespace {

bool IsSpace(char c) {
    return std::isspace(static_cast<unsigned char>(c)) != 0;
}

bool IsBlank(const std::string& text) {
    return std::all_of(text.begin(), text.end(), IsSpace);
}

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string Trim(const std::string& text) {
    size_t from = 0, to = text.size();
    while (from < to && IsSpace(text[from])) ++from;
    while (to > from && IsSpace(text[to - 1])) --to;
    return text.substr(from, to - from);
}

// "width: 10px; decorator: image( a;b )" has two.
std::vector<std::pair<std::string, std::string>> ReadStyles(const std::string& text) {
    std::vector<std::pair<std::string, std::string>> styles;
    std::string                                      one;
    int                                              depth = 0;
    char                                             quote = 0;
    const auto                                       add   = [&] {
        const size_t colon = one.find(':');
        if (colon != std::string::npos)
            styles.push_back({Trim(one.substr(0, colon)), Trim(one.substr(colon + 1))});
        one.clear();
    };
    for (const char c : text) {
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '\'' || c == '"') {
            quote = c;
        } else if (c == '(') {
            ++depth;
        } else if (c == ')') {
            --depth;
        } else if (c == ';' && depth <= 0) {
            add();
            continue;
        }
        one += c;
    }
    add();
    return styles;
}

// <input type="range" class="range big"> is the palette's "range" with the class "big". One without
// that class was not made here, and stays an input.
void NameInput(UIWidgetNode& node) {
    if (Lower(node.type) != "input") return;
    auto&      all  = node.attributes;
    const auto find = [&](const char* key) {
        return std::find_if(all.begin(), all.end(), [&](const auto& a) { return a.first == key; });
    };
    const auto kind = find("type"), classes = find("class");
    if (kind == all.end() || classes == all.end()) return;
    const std::string type = kind->second;
    if (type != "range" && type != "checkbox") return;
    std::istringstream words(classes->second);
    std::string        rest;
    bool               ours = false;
    for (std::string word; words >> word;) {
        if (word == type && !ours) {
            ours = true;
        } else {
            rest += (rest.empty() ? "" : " ") + word;
        }
    }
    if (!ours) return;
    node.type       = type;
    classes->second = rest;
    if (rest.empty()) all.erase(classes);
    all.erase(find("type"));
}

class Reader {
   public:
    explicit Reader(const std::string& text) : text_(text) {}

    bool Read(RmlParts& parts) {
        if (!FindBody()) return false;
        parts.head = text_.substr(0, at_);
        parts.body = se::CreateScope<UIWidgetNode>();
        if (!Element(*parts.body)) return false;
        parts.tail            = text_.substr(at_);
        const std::string end = Lower(parts.tail);
        return end.find("</" + root_) != std::string::npos || Fail("<" + root_ + "> is not closed");
    }
    const std::string& Error() const {
        return error_;
    }

   private:
    bool Fail(const std::string& what) {
        const auto end = text_.begin() + static_cast<std::ptrdiff_t>(std::min(at_, text_.size()));
        error_ = "line " + std::to_string(1 + std::count(text_.begin(), end, '\n')) + ": " + what;
        return false;
    }
    bool At(const char* what) const {
        return text_.compare(at_, std::char_traits<char>::length(what), what) == 0;
    }
    bool More() const {
        return at_ < text_.size();
    }
    void Spaces() {
        while (More() && IsSpace(text_[at_])) ++at_;
    }
    bool Past(const char* what) {
        const size_t end = text_.find(what, at_);
        if (end == std::string::npos) return false;
        at_ = end + std::char_traits<char>::length(what);
        return true;
    }
    std::string Word(const char* ends) {
        const size_t from = at_;
        while (More() && !IsSpace(text_[at_]) && !std::char_traits<char>::find(ends, 3, text_[at_]))
            ++at_;
        return text_.substr(from, at_ - from);
    }

    // Leaves the place at "<body".
    bool FindBody() {
        while (More()) {
            if (text_[at_] != '<') {
                ++at_;
                continue;
            }
            if (At("<!--")) {
                if (!Past("-->")) return Fail("a comment is not closed");
                continue;
            }
            const size_t from = at_++;
            if (At("!") || At("?") || At("/")) continue;
            const std::string name = Lower(Word("/>>"));
            if (root_.empty()) {
                if (name != "rml" && name != "template") return Fail("this is not an RML document");
                root_ = name;
            } else if (name == "body") {
                at_ = from;
                return true;
            } else if (name == "style" || name == "script") {
                if (!Past(("</" + name).c_str())) return Fail("<" + name + "> is not closed");
            }
        }
        return Fail(root_.empty() ? "this is not an RML document" : "there is no <body>");
    }

    // From "<name" to after "</name>" or "/>".
    bool Element(UIWidgetNode& node) {
        const size_t start = at_++;
        node.type          = Word("/>>");
        if (node.type.empty()) return Fail("a '<' that starts no tag");
        const std::string tag   = Lower(node.type);
        bool              empty = false;
        if (!Attributes(node, empty)) return false;
        if (!empty && !Content(node, tag, start)) return false;
        NameInput(node);
        return true;
    }

    bool Attributes(UIWidgetNode& node, bool& empty) {
        while (true) {
            Spaces();
            if (!More()) return Fail("<" + node.type + "> is not finished");
            if (At("/>")) {
                at_ += 2, empty = true;
                return true;
            }
            if (text_[at_] == '>') {
                ++at_;
                return true;
            }
            std::string name = Word("=/>"), value;
            if (name.empty())
                return Fail("a stray '" + std::string(1, text_[at_]) + "' in <" + node.type + ">");
            Spaces();
            if (At("=")) {
                ++at_;
                Spaces();
                const char quote = More() ? text_[at_] : ' ';
                if (quote == '"' || quote == '\'') {
                    const size_t end = text_.find(quote, ++at_);
                    if (end == std::string::npos)
                        return Fail("the value of '" + name + "' is not closed");
                    value = text_.substr(at_, end - at_);
                    at_   = end + 1;
                } else {
                    value = Word(">>>");
                }
            }
            if (name == "id") {
                node.id = value;
            } else if (name == "style") {
                node.styles = ReadStyles(value);
            } else {
                node.attributes.push_back({name, value});
            }
        }
    }

    // The text up to the next tag. What is in {{ }} is an expression: "a < b" there is no tag.
    std::string Text() {
        const size_t from = at_;
        while (More() && text_[at_] != '<')
            if (!At("{{") || !Past("}}")) ++at_;
        return text_.substr(from, at_ - from);
    }

    bool Content(UIWidgetNode& node, const std::string& tag, size_t start) {
        if (tag == "script" || tag == "style") {
            const size_t end = Lower(text_).find("</" + tag, at_);
            if (end == std::string::npos) return Fail("<" + tag + "> is not closed");
            node.textContent = text_.substr(at_, end - at_);
            at_              = end;
            return Past(">") || Fail("</" + tag + "> is not finished");
        }
        std::vector<se::Scope<UIWidgetNode>> all;  // with every text, also the blank ones
        const auto                           add = [&](const char* type) -> UIWidgetNode& {
            all.push_back(se::CreateScope<UIWidgetNode>());
            all.back()->type = type;
            return *all.back();
        };
        bool written = false;  // some text, not only the spaces between tags
        while (true) {
            if (const std::string text = Text(); !text.empty()) {
                add("#text").textContent = text;
                written |= !IsBlank(text);
            }
            if (!More()) {
                at_ = start;
                return Fail("<" + node.type + "> is not closed");
            }
            const size_t from = at_;
            if (At("</")) {
                at_ += 2;
                const std::string name = Word("/>>");
                if (Lower(name) != tag)
                    return Fail("</" + name + "> where <" + node.type + "> should close");
                if (!Past(">")) return Fail("</" + name + "> is not finished");
                break;
            }
            if (At("<!--") || At("<![CDATA[")) {
                if (!Past(At("<!--") ? "-->" : "]]>")) return Fail("a comment is not closed");
                add("#raw").textContent = text_.substr(from, at_ - from);
            } else if (!Element(add(""))) {
                return false;
            }
        }
        bool space = false;
        for (auto& one : all) {
            if (one->IsText() && !written) {
                space = true;  // (only the layout of the file)
                continue;
            }
            if (one->IsText() && &one == &all.front()) {
                node.textContent = one->textContent;
                continue;
            }
            one->glued = !space, space = false;
            node.children.push_back(std::move(one));
        }
        return true;
    }

    const std::string& text_;
    size_t             at_ = 0;
    std::string        root_, error_;
};

}  // namespace

bool ReadRmlFile(const std::string& rml, RmlParts& parts, std::string* error) {
    Reader reader(rml);
    if (reader.Read(parts)) return true;
    if (error) *error = reader.Error();
    return false;
}

}  // namespace ued
