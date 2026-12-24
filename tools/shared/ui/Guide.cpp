#include "Guide.h"

#include <imgui.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <utility>

#include "Platform.h"
#include "Widgets.h"
#include "engine/Log.h"
#include "engine/core/Project.h"
#include "engine/ui/ImGuiTheme.h"

namespace fs    = std::filesystem;
namespace theme = se::theme;

namespace mst::ui {
namespace {

constexpr ImVec4 kWhite{1, 1, 1, 1};

fs::path ChoiceFile() {
    return UserDataFolder() / "guide-language";
}

std::string Trim(const std::string& text) {
    const size_t from = text.find_first_not_of(" \t"), to = text.find_last_not_of(" \t");
    return from == std::string::npos ? "" : text.substr(from, to - from + 1);
}

struct Piece {
    std::string text;
    char        style = 0;      // '*' a menu, 'b' bold, '`' code
    bool        apart = false;  // a space before it
};

std::vector<Piece> Pieces(const std::string& text) {
    std::vector<Piece> out;
    Piece              now;
    const auto         end = [&](bool apart) {
        const char style = now.style;
        if (!now.text.empty()) out.push_back(std::move(now)), now = {};
        now.style = style, now.apart = apart || (now.text.empty() && now.apart);
    };
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (now.style == '`' ? c == '`' : c == '`' || c == '*') {
            const bool two  = c == '*' && i + 1 < text.size() && text[i + 1] == '*';
            const char mark = two ? 'b' : c;
            end(false);
            now.style = now.style == mark ? 0 : mark;
            i += two ? 1 : 0;
        } else if (c == ' ' && now.style != '`') {
            end(true);
        } else {
            now.text += c;
        }
    }
    end(false);
    return out;
}

// Text over as many lines as it takes, from the cursor.
void Flow(const std::string& text, float width, const ImVec4& color) {
    const auto   pieces = Pieces(text);
    const ImVec2 at     = ImGui::GetCursorScreenPos();
    const float  space = ImGui::CalcTextSize(" ").x, pad = Em(0.25f), high = Em(1.5f);
    auto*        list = ImGui::GetWindowDrawList();
    const auto   wide = [&](const Piece& piece) {
        return ImGui::CalcTextSize(piece.text.c_str()).x + (piece.style == '`' ? pad * 2 : 0);
    };
    float x = 0, y = 0;
    for (size_t i = 0; i < pieces.size();) {
        // What has no space inside stays on one line.
        size_t end  = i + 1;
        float  word = wide(pieces[i]);
        while (end < pieces.size() && !pieces[end].apart) word += wide(pieces[end++]);
        if (x > 0) x += space;
        if (x > 0 && x + word > width) x = 0, y += high;
        for (; i < end; ++i) {
            const Piece& piece = pieces[i];
            const ImVec2 to(at.x + x, at.y + y + (high - Em()) * 0.5f);
            const bool   code = piece.style == '`';
            if (code)
                list->AddRectFilled({to.x, to.y - Em(0.12f)},
                                    {to.x + wide(piece), to.y + Em(1.14f)},
                                    ImGui::GetColorU32(theme::Control), Em(0.2f));
            const ImVec4 paint = piece.style == '*'   ? theme::Accent
                                 : piece.style == 'b' ? kWhite
                                                      : color;
            list->AddText({to.x + (code ? pad : 0), to.y}, ImGui::GetColorU32(paint),
                          piece.text.c_str());
            x += wide(piece);
        }
    }
    ImGui::Dummy({width, y + high});
}

}  // namespace

void Guide::Load() {
    if (std::exchange(loaded_, true)) return;
    std::error_code ec;
    for (fs::directory_iterator it(se::EngineRoot() / "guide", ec), end; !ec && it != end;
         it.increment(ec)) {
        if (it->path().extension() != ".md") continue;
        Language language;
        language.code = ToUtf8(it->path().stem());
        std::ifstream in(it->path(), std::ios::binary);
        bool          code = false;
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (language.pages.empty() && !line.starts_with("# ")) {
                if (const size_t colon = line.find(": "); colon != std::string::npos)
                    language.words[line.substr(0, colon)] = Trim(line.substr(colon + 1));
                continue;
            }
            if (line.starts_with("# ") && !code) {
                language.pages.push_back({line.substr(2), {}});
                continue;
            }
            auto& blocks = language.pages.back().blocks;
            if (line.starts_with("```")) {
                code = !code;
                if (code) blocks.push_back({Kind::Code, "", ""});
            } else if (code) {
                auto& text = blocks.back().text;
                text += (text.empty() ? "" : "\n") + line;
            } else if (const size_t mark = line.find("](action:");
                       line.starts_with("[") && mark != std::string::npos) {
                blocks.push_back({Kind::Button, line.substr(1, mark - 1),
                                  line.substr(mark + 9, line.find(')', mark) - mark - 9)});
            } else if (line.starts_with("## ")) {
                blocks.push_back({Kind::Heading, line.substr(3), ""});
            } else if (line.starts_with("- ")) {
                blocks.push_back({Kind::Item, line.substr(2), ""});
            } else if (line.starts_with("> ")) {
                blocks.push_back({Kind::Quote, line.substr(2), ""});
            } else if (const size_t bar = line.find('|', 1);
                       line.starts_with("|") && bar != std::string::npos) {
                blocks.push_back({Kind::Row, Trim(line.substr(1, bar - 1)),
                                  Trim(line.substr(bar + 1, line.rfind('|') - bar - 1))});
            } else if (const size_t dot = line.find(". ");
                       dot != std::string::npos && dot > 0 &&
                       line.find_first_not_of("0123456789") == dot) {
                blocks.push_back({Kind::Item, line.substr(dot + 2), line.substr(0, dot)});
            } else if (!line.empty()) {
                blocks.push_back({Kind::Text, line, ""});
            }
        }
        if (!language.pages.empty()) languages_.push_back(std::move(language));
    }
    // English first: it is the one for whoever has no other.
    std::sort(languages_.begin(), languages_.end(), [](const Language& a, const Language& b) {
        return std::pair(a.code != "en", a.code) < std::pair(b.code != "en", b.code);
    });
    std::string wanted;
    if (!(std::ifstream(ChoiceFile()) >> wanted)) wanted = SystemLanguage();
    for (size_t i = 0; i < languages_.size(); ++i)
        if (languages_[i].code == wanted) language_ = i;
}

void Guide::Choose(size_t language) {
    language_ = language;
    page_     = std::min(page_, languages_[language].pages.size() - 1);
    std::error_code ec;
    fs::create_directories(ChoiceFile().parent_path(), ec);
    std::ofstream out(ChoiceFile());
    out << languages_[language].code << '\n';
    out.close();
    if (!out) SE_LOG_WARN("Cannot write {}", ToUtf8(ChoiceFile()));
}

std::string Guide::Word(const char* key) const {
    const auto& words = languages_[language_].words;
    const auto  found = words.find(key);
    return found == words.end() ? key : found->second;
}

const std::string& Guide::Title() {
    static const std::string plain = "Getting started";
    Load();
    if (languages_.empty()) return plain;
    const auto& words = languages_[language_].words;
    const auto  found = words.find("title");
    return found == words.end() ? plain : found->second;
}

void Guide::Draw() {
    Load();
    if (languages_.empty()) {
        ImGui::TextWrapped("The guide was not found beside the program. Build it again.");
        return;
    }
    const float side = Em(13), gap = Em(2);
    ImGui::BeginChild("Pages", {side, 0});
    const auto& pages = languages_[language_].pages;
    for (size_t i = 0; i < pages.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.0f, 0.5f));
        ImGui::PushStyleColor(ImGuiCol_Text, page_ == i ? kWhite : theme::TextMuted);
        if (ImGui::Selectable(("  " + pages[i].title).c_str(), page_ == i, 0, {0, Em(2)}))
            page_ = i, top_ = true;
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::SameLine(0, gap);
    ImGui::BeginGroup();
    size_t chosen = language_;
    for (size_t i = 0; i < languages_.size(); ++i) {
        const auto& words = languages_[i].words;
        const auto  name  = words.find("language");
        const auto& label = name == words.end() ? languages_[i].code : name->second;
        if (i > 0) ImGui::SameLine(0, Em(0.3f));
        if (TextButton(label.c_str(), Icon::None, language_ == i)) chosen = i;
    }
    if (chosen != language_) Choose(chosen);
    ImGui::Dummy({0, Em(0.4f)});
    if (std::exchange(top_, false)) copied_ = -1, ImGui::SetNextWindowScroll({0, 0});
    ImGui::BeginChild("Page", {0, 0});
    DrawPage(languages_[language_].pages[page_]);
    ImGui::EndChild();
    ImGui::EndGroup();
}

void Guide::CopyButton(const std::string& label, int id, const std::function<std::string()>& text) {
    const bool done = copied_ == id && ImGui::GetTime() < until_;
    if (!ImGui::Button(((done ? Word("copied") : label) + "###copy").c_str())) return;
    const std::string copy = text();
    if (copy.empty()) return;
    ImGui::SetClipboardText(copy.c_str());
    copied_ = id, until_ = ImGui::GetTime() + 2;
}

void Guide::DrawPage(const Page& page) {
    const float width = std::min(ImGui::GetContentRegionAvail().x - Em(0.8f), Em(52));
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.7f);
    ImGui::TextColored(kWhite, "%s", page.title.c_str());
    ImGui::PopFont();
    ImGui::Dummy({0, Em(0.3f)});

    // The first column of the page's tables is as wide as its longest text.
    float first = 0;
    for (const Block& block : page.blocks)
        if (block.kind == Kind::Row)
            first = std::max(first, ImGui::CalcTextSize(block.text.c_str()).x + Em(1.6f));

    auto* list = ImGui::GetWindowDrawList();
    for (size_t i = 0; i < page.blocks.size(); ++i) {
        const Block& block = page.blocks[i];
        const bool   again = i > 0 && page.blocks[i - 1].kind == block.kind;
        if (i > 0 && page.blocks[i - 1].kind == Kind::Row && !again) ImGui::Dummy({0, Em(0.3f)});
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float  x  = ImGui::GetCursorPosX();
        ImGui::PushID(static_cast<int>(i));
        switch (block.kind) {
            case Kind::Heading:
                ImGui::Dummy({0, Em(0.6f)});
                ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.25f);
                ImGui::TextColored(kWhite, "%s", block.text.c_str());
                ImGui::PopFont();
                break;
            case Kind::Text:
                Flow(block.text, width, theme::Text);
                break;
            case Kind::Item: {
                const std::string mark = block.more.empty() ? "-" : block.more + ".";
                list->AddText({at.x + Em(0.4f), at.y + Em(0.25f)},
                              ImGui::GetColorU32(theme::TextMuted), mark.c_str());
                ImGui::SetCursorPosX(x + Em(1.8f));
                Flow(block.text, width - Em(1.8f), theme::Text);
                break;
            }
            case Kind::Quote:
                ImGui::SetCursorPosX(x + Em(1.1f));
                Flow(block.text, width - Em(1.1f), theme::TextMuted);
                list->AddRectFilled(at, {at.x + Em(0.2f), ImGui::GetItemRectMax().y},
                                    ImGui::GetColorU32(theme::Accent));
                break;
            case Kind::Row:
                if (!again)
                    list->AddLine(at, {at.x + width, at.y}, ImGui::GetColorU32(theme::Border));
                ImGui::SetCursorScreenPos({at.x + Em(0.4f), at.y + Em(0.2f)});
                Flow("**" + block.text + "**", first, theme::Text);
                ImGui::SetCursorScreenPos({at.x + first, at.y + Em(0.2f)});
                Flow(block.more, width - first, theme::TextMuted);
                list->AddLine({at.x, ImGui::GetItemRectMax().y + Em(0.2f)},
                              {at.x + width, ImGui::GetItemRectMax().y + Em(0.2f)},
                              ImGui::GetColorU32(theme::Border));
                ImGui::SetCursorScreenPos({at.x, ImGui::GetItemRectMax().y + Em(0.2f)});
                ImGui::Dummy({0, 0});
                break;
            case Kind::Code: {
                const ImVec2 size = ImGui::CalcTextSize(block.text.c_str());
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Em(1), Em(0.8f)));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Bar);
                const float bar = size.x + Em(2) > width ? ImGui::GetStyle().ScrollbarSize : 0.0f;
                ImGui::BeginChild("code", {width, size.y + Em(1.6f) + bar},
                                  ImGuiChildFlags_AlwaysUseWindowPadding,
                                  ImGuiWindowFlags_HorizontalScrollbar);
                const ImVec2 from   = ImGui::GetCursorPos();
                const float  button = std::max(ButtonWidth(Word("copy").c_str()),
                                               ButtonWidth(Word("copied").c_str()));
                ImGui::SetCursorPos({ImGui::GetScrollX() + width - button - Em(0.5f), Em(0.5f)});
                CopyButton(Word("copy"), static_cast<int>(i), [&] { return block.text; });
                ImGui::SetCursorPos(from);
                ImGui::TextUnformatted(block.text.c_str());
                ImGui::EndChild();
                ImGui::PopStyleColor();
                ImGui::PopStyleVar();
                break;
            }
            case Kind::Button: {
                const auto action = actions.find(block.more);
                if (action == actions.end()) break;
                CopyButton(block.text, static_cast<int>(i), action->second);
                break;
            }
        }
        ImGui::PopID();
    }
    ImGui::Dummy({0, Em(1)});
    const auto& pages = languages_[language_].pages;
    if (page_ + 1 < pages.size() &&
        PrimaryButton((Word("next") + " " + pages[page_ + 1].title).c_str()))
        ++page_, top_ = true;
    ImGui::Dummy({0, Em(1)});
}

}  // namespace mst::ui
