#pragma once
/**
 * Guide.h - the getting started guide, in the window it is called from. One file a language in
 * tools/editor/guide/, copied beside the programs: a few "key: value" lines, then Markdown in which
 * each "# " starts a page. It knows paragraphs, "## ", "1. ", "- ", "> ", "| a | b |", code blocks,
 * **bold**, *menus*, `code`, and buttons: [Label](action:name).
 */
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace mst::ui {

class Guide {
   public:
    // What the buttons do, by name. One that returns text has it copied.
    std::map<std::string, std::function<std::string()>> actions;

    void               Draw();
    const std::string& Title();  // in the reader's language

   private:
    enum class Kind { Text, Heading, Item, Quote, Row, Code, Button };
    struct Block {
        Kind        kind = Kind::Text;
        std::string text, more;  // more: an item's mark, a row's second cell, a button's action
    };
    struct Page {
        std::string        title;
        std::vector<Block> blocks;
    };
    struct Language {
        std::string                        code;  // "en"
        std::map<std::string, std::string> words;
        std::vector<Page>                  pages;
    };

    void        Load();
    void        Choose(size_t language);  // kept for the next time
    std::string Word(const char* key) const;
    void        DrawPage(const Page& page);
    void CopyButton(const std::string& label, int id, const std::function<std::string()>& text);

    std::vector<Language> languages_;
    bool                  loaded_   = false;
    size_t                language_ = 0, page_ = 0;
    bool                  top_    = false;  // scroll back up
    int                   copied_ = -1;     // the button that says so, for a moment
    double                until_  = 0;
};

}  // namespace mst::ui
