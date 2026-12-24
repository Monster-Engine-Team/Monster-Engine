#include "UIDocument.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>

#include "engine/Log.h"

namespace fs = std::filesystem;

namespace ued {
namespace {

constexpr size_t kMostSteps = 200;

bool Fail(std::string* error, const std::string& what) {
    SE_LOG_ERROR("{}", what);
    if (error) *error = what;
    return false;
}

bool ReadFile(const fs::path& path, std::string& text, bool* crlf) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    std::stringstream all;
    all << file.rdbuf();
    text = all.str();
    if (crlf) *crlf = text.find("\r\n") != std::string::npos;
    std::erase(text, '\r');
    return true;
}

bool WriteFile(const fs::path& path, const std::string& text, bool crlf) {
    std::string out;
    for (const char c : text) {
        if (c == '\n' && crlf) out += '\r';
        out += c;
    }
    std::ofstream file(path, std::ios::binary);
    file << out;
    file.close();
    return !file.fail();
}

fs::path SheetOf(const std::string& filepath) {
    return fs::path(filepath).replace_extension(".rcss");
}

bool IsBlank(const std::string& text) {
    return text.find_first_not_of(" \t\n") == std::string::npos;
}

// Changes the <link> to that sheet; without one, puts `text` at the end of the head.
std::string WithSheet(std::string head, const std::string& sheet, const std::string& text,
                      const std::string& newName = "") {
    static const std::regex link("<link\\b[^>]*\\bhref\\s*=\\s*[\"']([^\"']*)[\"'][^>]*>");
    if (!sheet.empty())
        for (std::sregex_iterator it(head.begin(), head.end(), link), end; it != end; ++it) {
            if ((*it)[1] != sheet && (*it)[1] != "./" + sheet) continue;
            const int part = newName.empty() ? 0 : 1;  // the whole link, or only the name in it
            return head.replace(static_cast<size_t>(it->position(part)),
                                static_cast<size_t>(it->length(part)), part ? newName : text);
        }
    const size_t end = head.rfind("</head>");
    if (end != std::string::npos) return head.insert(end, "  " + text + "\n");
    return head + "<head>\n  " + text + "\n</head>\n";
}

}  // namespace

UIDocument::UIDocument() {
    New();
}

void UIDocument::New() {
    filepath_.clear();
    title_ = "Untitled";
    crlf_  = false;
    widgetTree_.Clear();
    styleContent_ = R"(/* Default styles */
body {
    font-family: LatoLatin;
    font-size: 16px;
    color: #ffffff;
}

.button {
    background-color: #4a90d9;
    padding: 10px 20px;
    border-radius: 4px;
}

.button:hover {
    background-color: #5a9fe9;
}
)";
    Restart();
}

void UIDocument::SetPath(const std::string& filepath) {
    filepath_ = filepath;
    title_    = fs::path(filepath).filename().string();
}

bool UIDocument::Load(const std::string& filepath, std::string* error) {
    std::string rml, why;
    bool        crlf = false;
    if (!ReadFile(filepath, rml, &crlf)) return Fail(error, "Cannot open " + filepath);
    if (!widgetTree_.ReadRml(rml, &why)) return Fail(error, "Cannot read " + filepath + ", " + why);
    crlf_ = crlf;
    styleContent_.clear();
    ReadFile(SheetOf(filepath), styleContent_, nullptr);
    SetPath(filepath);
    Restart();
    SE_LOG_INFO("Loaded UI document: {}", filepath);
    return true;
}

bool UIDocument::Save(std::string* error) {
    if (filepath_.empty()) return Fail(error, "The document has no file yet");
    return SaveAs(filepath_, error);
}

bool UIDocument::SaveAs(const std::string& filepath, std::string* error) {
    const fs::path sheet = SheetOf(filepath);
    // The document names its sheet: under a new name, the new one.
    std::string head = widgetTree_.GetHead();
    if (!IsBlank(styleContent_))
        head = WithSheet(head, filepath_.empty() ? "" : SheetOf(filepath_).filename().string(),
                         "<link type=\"text/rcss\" href=\"" + sheet.filename().string() + "\"/>",
                         sheet.filename().string());
    if (!WriteFile(filepath, widgetTree_.GenerateRml(&head), crlf_))
        return Fail(error, "Cannot write " + filepath);
    std::error_code ec;
    if ((!IsBlank(styleContent_) || fs::exists(sheet, ec)) &&
        !WriteFile(sheet, styleContent_, crlf_))
        return Fail(error, "Cannot write " + sheet.string());
    widgetTree_.GetHead() = head;
    SetPath(filepath);
    Commit();
    saved_ = static_cast<ptrdiff_t>(at_);
    dirty_ = false;
    SE_LOG_INFO("Saved UI document: {}", filepath);
    return true;
}

std::string UIDocument::PreviewRml() {
    const std::string head = WithSheet(
        widgetTree_.GetHead(), filepath_.empty() ? "" : SheetOf(filepath_).filename().string(),
        "<style>\n" + styleContent_ + "\n</style>");
    return widgetTree_.GenerateRml(&head);
}

void UIDocument::Restart() {
    steps_.clear();
    steps_.push_back({widgetTree_.GetRoot()->Clone(), styleContent_});
    at_ = 0, saved_ = 0;
    dirty_ = changed_ = false;
}

void UIDocument::Commit() {
    if (!changed_) return;
    changed_ = false;
    if (saved_ > static_cast<ptrdiff_t>(at_)) saved_ = -1;
    steps_.resize(at_ + 1);
    steps_.push_back({widgetTree_.GetRoot()->Clone(), styleContent_});
    ++at_;
    if (steps_.size() > kMostSteps) {
        steps_.erase(steps_.begin());
        --at_;
        saved_ = std::max<ptrdiff_t>(saved_ - 1, -1);
    }
}

void UIDocument::Restore() {
    widgetTree_.SetRoot(steps_[at_].root->Clone());
    styleContent_ = steps_[at_].style;
    dirty_        = static_cast<ptrdiff_t>(at_) != saved_;
}

void UIDocument::Undo() {
    Commit();
    if (at_ == 0) return;
    --at_;
    Restore();
}

void UIDocument::Redo() {
    Commit();
    if (at_ + 1 >= steps_.size()) return;
    ++at_;
    Restore();
}

}  // namespace ued
