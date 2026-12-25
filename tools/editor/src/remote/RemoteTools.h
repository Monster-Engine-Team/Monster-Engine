#pragma once
/**
 * RemoteTools.h - what an MCP client can do in the editor. The names, the descriptions and the
 * arguments are in tools/editor/mcp/ToolList.cpp.
 */
#include <rapidjson/document.h>

#include <functional>
#include <map>
#include <optional>
#include <string>

#include "../panels/Animation.h"
#include "../panels/Panels.h"

namespace mst {

class RemoteTools {
   public:
    using Json = rapidjson::Value;

    struct Result {
        std::string text;
        std::string png;  // the bytes of the file
        bool        failed = false;
    };
    // For what takes some frames: asked once a frame until it has the result.
    using Later = std::function<std::optional<Result>()>;

    RemoteTools(Editor& editor, ViewportPanel& viewport, InterfacePanel& interface,
                AnimationPanel& animation, ConsolePanel& console)
        : editor_(editor),
          viewport_(viewport),
          interface_(interface),
          animation_(animation),
          console_(console) {}

    // The result, or `later`. What goes wrong is a result with `failed`.
    Result                Run(const std::string& tool, const Json& arguments, Later& later);
    std::optional<Result> Ready(const Later& later);

   private:
    // The entities a request makes, by the key it gives them: "$door".
    using Keys = std::map<std::string, se::Entity>;

    Result Status();
    Result GetScene(const Json& a);
    Result GetEntities(const Json& a);
    Result ComponentTypes(const Json& a);
    Result Create(const Json& a);
    Result Update(const Json& a);
    Result Delete(const Json& a);
    Result Duplicate(const Json& a);
    Result Select(const Json& a);
    Result SceneFile(const Json& a);
    Result AnimationGraph(const Json& a);
    Result Undo(const Json& a);
    Result Play(const Json& a, Later& later);
    Result Compile(Later& later);
    Result Build(const Json& a, Later& later);
    Result ReadConsole(const Json& a);
    Result Command(const Json& a);
    Result Screenshot(const Json& a, Later& later);
    Result ClickUI(const Json& a);
    Result Extensions(const Json& a);
    Result EngineDocs(const Json& a);
    Result ListFiles(const Json& a);
    Result ReadFile(const Json& a);
    Result WriteFile(const Json& a);

    std::string Id(se::Entity entity);
    se::Entity  Find(const std::string& text);  // an id, or a name only one entity has
    se::Entity  Entity(const Json& value);
    std::string Describe(se::Entity entity);  // JSON
    void Tree(se::Entity entity, int depth, int deepest, const std::string& search, size_t& skip,
              size_t& left, std::string& out);
    std::string Rows(uint64_t after, int level, const std::string& contains, size_t limit);

    void       Check(const Json& components, const std::map<std::string, bool>& keys);
    void       CheckNew(const Json& entity, std::map<std::string, bool>& keys);
    se::Entity MakeNew(const Json& entity, se::Entity parent, Keys& keys);
    void       SetComponents(se::Entity entity, const Json& components, const Keys& keys);

    Editor&         editor_;
    ViewportPanel&  viewport_;
    InterfacePanel& interface_;
    AnimationPanel& animation_;
    ConsolePanel&   console_;
    // Made by the request, and the components still to be written.
    std::vector<std::pair<se::Entity, const Json*>> made_;
    std::string elsewhere_;  // of those, which went to another parent than was asked, and why
};

}  // namespace mst
