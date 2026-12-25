#include "RemoteTools.h"

#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>

#include "../InterfaceTools.h"
#include "EngineFolder.h"
#include "Picture.h"
#include "engine/Application.h"
#include "engine/Log.h"
#include "engine/core/Build.h"
#include "engine/core/Project.h"
#include "engine/ecs/SceneFile.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/gfx/VkGl.h"
#include "engine/input/InputManager.h"

#ifdef _WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#undef GetObject  // (a macro of Windows, and a function of rapidjson)
#endif

namespace fs = std::filesystem;

namespace mst {
namespace {

using Json   = RemoteTools::Json;
using Result = RemoteTools::Result;
using Writer = rapidjson::Writer<rapidjson::StringBuffer, rapidjson::UTF8<>, rapidjson::UTF8<>,
                                 rapidjson::CrtAllocator, rapidjson::kWriteNanAndInfFlag>;

// What the client did wrong, or what cannot be done: the text of a failed result.
struct Wrong : std::runtime_error {
    using std::runtime_error::runtime_error;
};

std::string Text(const Json& v) {
    return {v.GetString(), v.GetStringLength()};
}

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool Contains(const std::string& text, const std::string& part) {
    return Lower(text).find(Lower(part)) != std::string::npos;
}

template <typename List>
std::string Joined(const List& list, const char* between = ", ") {
    std::string out;
    for (const auto& one : list) out += (out.empty() ? "" : between) + std::string(one);
    return out;
}

// ---- arguments

const Json* Get(const Json& a, const char* key) {
    const auto it = a.FindMember(key);
    return it == a.MemberEnd() || it->value.IsNull() ? nullptr : &it->value;
}

const Json& Need(const Json& a, const char* key) {
    const Json* v = Get(a, key);
    if (!v) throw Wrong(std::string("'") + key + "' is missing");
    return *v;
}

std::string String(const Json& a, const char* key, const char* otherwise = nullptr) {
    const Json* v = otherwise ? Get(a, key) : &Need(a, key);
    if (!v) return otherwise;
    if (!v->IsString()) throw Wrong(std::string("'") + key + "' must be a string");
    return Text(*v);
}

int Int(const Json& a, const char* key, int otherwise, int min, int max) {
    const Json* v = Get(a, key);
    if (!v) return otherwise;
    if (!v->IsNumber()) throw Wrong(std::string("'") + key + "' must be a number");
    return static_cast<int>(std::clamp(v->GetDouble(), double(min), double(max)));
}

bool Bool(const Json& a, const char* key, bool otherwise) {
    const Json* v = Get(a, key);
    if (!v) return otherwise;
    if (!v->IsBool()) throw Wrong(std::string("'") + key + "' must be true or false");
    return v->GetBool();
}

const Json& Array(const Json& a, const char* key) {
    const Json& v = Need(a, key);
    if (!v.IsArray()) throw Wrong(std::string("'") + key + "' must be an array");
    return v;
}

bool Numbers(const Json& v, rapidjson::SizeType count) {
    return v.IsArray() && v.Size() == count &&
           std::all_of(v.Begin(), v.End(), [](const Json& n) { return n.IsNumber(); });
}

se::Vector3 Vector(const Json& a, const char* key) {
    const Json& v = Need(a, key);
    if (!Numbers(v, 3)) throw Wrong(std::string("'") + key + "' must be [x, y, z]");
    return {v[0].GetFloat(), v[1].GetFloat(), v[2].GetFloat()};
}

void Only(const Json& a, std::initializer_list<const char*> known) {
    if (!a.IsObject()) throw Wrong("an object was expected");
    for (const auto& member : a.GetObject())
        if (std::none_of(known.begin(), known.end(),
                         [&](const char* k) { return Text(member.name) == k; }))
            throw Wrong("unknown argument '" + Text(member.name) + "'; there are " + Joined(known));
}

// ---- components

const char* Name(se::FieldType type) {
    switch (type) {
        case se::FieldType::Bool:
            return "bool";
        case se::FieldType::Int:
            return "int";
        case se::FieldType::Float:
            return "float";
        case se::FieldType::Vector2:
            return "vector2";
        case se::FieldType::Vector3:
            return "vector3";
        case se::FieldType::Vector4:
            return "vector4";
        case se::FieldType::String:
            return "string";
        case se::FieldType::Enum:
            return "enum";
        case se::FieldType::Entity:
            return "entity";
    }
    return "";
}

// What the field takes, when `v` is not it.
std::string Expected(const se::ComponentField& f, const Json& v) {
    const bool ranged = f.max > f.min;
    const auto range  = [&] {
        std::ostringstream text;
        text << " from " << f.min << " to " << f.max;
        return ranged ? text.str() : std::string();
    };
    const auto outside = [&] { return ranged && (v.GetDouble() < f.min || v.GetDouble() > f.max); };
    switch (f.type) {
        case se::FieldType::Bool:
            return v.IsBool() ? "" : "true or false";
        case se::FieldType::Int:
            return v.IsInt64() && !outside() ? "" : "a whole number" + range();
        case se::FieldType::Float:
            return v.IsNumber() && !outside() ? "" : "a number" + range();
        case se::FieldType::Vector2:
            return Numbers(v, 2) ? "" : "[x, y]";
        case se::FieldType::Vector3:
            return Numbers(v, 3) ? "" : f.isColor ? "[r, g, b] from 0 to 1" : "[x, y, z]";
        case se::FieldType::Vector4:
            return Numbers(v, 4) ? "" : f.isColor ? "[r, g, b, a] from 0 to 1" : "[x, y, z, w]";
        case se::FieldType::String:
            return v.IsString() ? "" : "a string";
        case se::FieldType::Enum:
            return v.IsString() &&
                           std::find(f.options.begin(), f.options.end(), Text(v)) != f.options.end()
                       ? ""
                       : "one of " + Joined(f.options);
        case se::FieldType::Entity:
            return v.IsString() || v.IsNull() ? "" : "an entity's id, or null";
    }
    return "";
}

const se::ComponentType& TypeOf(const std::string& name) {
    const auto* type = se::ComponentRegistry::Get().Find(name);
    if (!type) {
        std::vector<std::string> close;
        for (const auto& one : se::ComponentRegistry::Get().All())
            if (Contains(one->name, name) || Contains(name, one->name)) close.push_back(one->name);
        throw Wrong("there is no component type '" + name + "'" +
                    (close.empty() ? "; list_component_types gives them"
                                   : "; did you mean " + Joined(close) + "?"));
    }
    return *type;
}

const std::string& NameOf(se::Entity entity) {
    return entity.GetComponent<se::NameComponent>().Name;
}

// ---- files

// A file of the project, as a path from its folder.
fs::path Inside(const std::string& given) {
    if (given.empty()) throw Wrong("the path is empty");
    std::error_code ec;
    const fs::path  root = fs::weakly_canonical(se::Project::Root(), ec);
    const fs::path  full = fs::weakly_canonical(root / FromUtf8(given), ec);
    const fs::path  path = full.lexically_relative(root);
    if (ec || path.empty() || *path.begin() == ".." || path.is_absolute())
        throw Wrong("'" + given + "' is outside the project's folder");
    const std::string first = Lower(ToUtf8(*path.begin()));
    if (first == "saved" || first == ".git")
        throw Wrong("'" + given + "': saved/ and .git/ are not for this tool");
    return path;
}

std::string Slashes(const fs::path& path) {
    std::string text = ToUtf8(path);
    std::replace(text.begin(), text.end(), '\\', '/');
    return text;
}

bool IsText(const std::string& data) {
    if (data.find('\0') != std::string::npos) return false;
    rapidjson::StringBuffer out;
    rapidjson::Writer<rapidjson::StringBuffer, rapidjson::UTF8<>, rapidjson::UTF8<>,
                      rapidjson::CrtAllocator, rapidjson::kWriteValidateEncodingFlag>
        w(out);
    return w.String(data.data(), static_cast<rapidjson::SizeType>(data.size()));
}

// The lines of a text file that `a` asks for with from_line and lines.
std::string Part(const fs::path& path, const std::string& name, const Json& a) {
    std::error_code ec;
    if (fs::file_size(path, ec) > 16u << 20) throw Wrong("the file is larger than 16 MB");
    std::stringstream all;
    all << std::ifstream(path, std::ios::binary).rdbuf();
    if (!IsText(all.str())) throw Wrong("'" + name + "' is not text");
    const int   from = Int(a, "from_line", 1, 1, 1 << 30), count = Int(a, "lines", 2000, 1, 10000);
    std::string out;
    int         line = 0;
    for (std::string text; std::getline(all, text);) {
        ++line;
        if (line < from) continue;
        if (line >= from + count || out.size() > 200000) {
            out += "(there is more: from_line " + std::to_string(line) + ")\n";
            break;
        }
        out += text + "\n";
    }
    return out.empty() ? "(empty)" : out;
}

// The editor's window as it is on screen, also when another covers it.
bool WindowPixels(std::vector<uint8_t>& rgba, int& width, int& height) {
#ifdef _WIN32
    GLFWwindow* window = se::Application::Get().GetWindow().GetNativeWindow();
    glfwGetFramebufferSize(window, &width, &height);
    if (width <= 0 || height <= 0) return false;
    rgba.resize(static_cast<size_t>(width) * height * 4);
    if (!se::vkgl::Active()) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadBuffer(GL_FRONT);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        glReadBuffer(GL_BACK);
        return true;
    }
    const HDC        screen = GetDC(nullptr);
    const HDC        memory = CreateCompatibleDC(screen);
    const HBITMAP    bitmap = CreateCompatibleBitmap(screen, width, height);
    const HGDIOBJ    before = SelectObject(memory, bitmap);
    const bool       drawn  = PrintWindow(glfwGetWin32Window(window), memory, 3) != 0;
    BITMAPINFOHEADER info{sizeof(info), width, height, 1, 32, BI_RGB};
    SelectObject(memory, before);
    GetDIBits(memory, bitmap, 0, static_cast<UINT>(height), rgba.data(),
              reinterpret_cast<BITMAPINFO*>(&info), DIB_RGB_COLORS);
    DeleteObject(bitmap), DeleteDC(memory), ReleaseDC(nullptr, screen);
    for (size_t i = 0; i < rgba.size(); i += 4) std::swap(rgba[i], rgba[i + 2]);
    return drawn;
#else
    (void)rgba, (void)width, (void)height;
    return false;
#endif
}

}  // namespace

// ---- entities

std::string RemoteTools::Id(se::Entity entity) {
    return "e" + std::to_string(entt::to_integral(entity.GetHandle())) + "." +
           std::to_string(editor_.document.Number());
}

se::Entity RemoteTools::Find(const std::string& text) {
    auto&    scene  = editor_.document.Scene();
    unsigned handle = 0, number = 0;
    int      used = 0;
    if (std::sscanf(text.c_str(), "e%u.%u%n", &handle, &number, &used) == 2 &&
        used == static_cast<int>(text.size())) {
        if (number != editor_.document.Number())
            throw Wrong("'" + text +
                        "' is of a scene that is no longer there (after an undo, a file opened, "
                        "Play or Stop the entities have other ids): call get_scene again");
        const auto entity = static_cast<entt::entity>(handle);
        if (!scene.GetRegistry().valid(entity)) throw Wrong("'" + text + "' was deleted");
        return {entity, &scene};
    }
    std::vector<std::string> ids;
    se::Entity               found;
    for (se::Entity e : se::SceneFile::InOrder(scene))
        if (NameOf(e) == text) ids.push_back(Id(e)), found = e;
    if (ids.empty()) throw Wrong("there is no entity '" + text + "'");
    if (ids.size() > 1)
        throw Wrong("several entities are called '" + text + "': " + Joined(ids) + "; use the id");
    return found;
}

se::Entity RemoteTools::Entity(const Json& value) {
    if (!value.IsString()) throw Wrong("an entity is given by its id, a string");
    return Find(Text(value));
}

std::string RemoteTools::Describe(se::Entity entity) {
    auto&                   scene = editor_.document.Scene();
    rapidjson::StringBuffer json;
    Writer                  w(json);
    w.StartObject();
    w.Key("id"), w.String(Id(entity).c_str());
    w.Key("name"), w.String(NameOf(entity).c_str());
    if (entity.HasParent()) w.Key("parent"), w.String(Id(entity.GetParent()).c_str());
    if (entity.HasChildren()) {
        w.Key("children"), w.StartArray();
        for (se::Entity child : entity.GetChildren()) w.String(Id(child).c_str());
        w.EndArray();
    }
    if (IsUI(entity)) {
        const auto nodes = scene.GetUI().Layout(scene, editor_.uiScreen);
        for (const auto& node : nodes) {
            if (node.entity != entity) continue;
            glm::vec2 low(1e9f), high(-1e9f);
            for (const glm::vec2 corner :
                 {glm::vec2(0, 0), glm::vec2(1, 0), glm::vec2(0, 1), glm::vec2(1, 1)}) {
                const glm::vec2 at = node.ToScreen(corner * node.size);
                low = glm::min(low, at), high = glm::max(high, at);
            }
            w.Key("onScreen"), w.StartObject();
            w.Key("screen"), w.StartArray(), w.Double(editor_.uiScreen.x),
                w.Double(editor_.uiScreen.y), w.EndArray();
            for (const auto& [key, value] :
                 {std::pair("left", low.x), std::pair("top", low.y),
                  std::pair("width", high.x - low.x), std::pair("height", high.y - low.y)})
                w.Key(key), w.Double(std::round(value * 10.0) / 10.0);
            w.EndObject();
        }
    } else {
        const glm::vec3 at(entity.ComputeWorldMatrix()[3]);
        w.Key("worldPosition"), w.StartArray();
        for (int i = 0; i < 3; ++i) w.Double(std::round(at[i] * 1000.0) / 1000.0);
        w.EndArray();
    }
    w.Key("components"), w.StartObject();
    for (const auto& type : se::ComponentRegistry::Get().All()) {
        void* component = type->get(entity);
        if (!component || (type->name == "Transform" && IsUI(entity))) continue;
        rapidjson::Document fields;
        fields.Parse(se::SceneFile::WriteComponent(*type, component).c_str());
        w.Key(type->name.c_str()), w.StartObject();
        for (const auto& field : type->fields) {
            if (field.type == se::FieldType::Entity) {
                const auto& other = *static_cast<se::Entity*>(field.at(component));
                w.Key(field.name.c_str());
                if (other.IsValid() && scene.GetRegistry().valid(other.GetHandle())) {
                    w.String(Id(other).c_str());
                } else {
                    w.Null();
                }
            } else if (const auto it = fields.FindMember(field.name.c_str());
                       it != fields.MemberEnd()) {
                w.Key(field.name.c_str()), it->value.Accept(w);
            }
        }
        w.EndObject();
    }
    if (entity.HasComponent<se::UnknownComponents>())
        for (const auto& one : entity.GetComponent<se::UnknownComponents>().list)
            w.Key((one.name + " (its code is not loaded)").c_str()),
                w.RawValue(one.json.data(), one.json.size(), rapidjson::kObjectType);
    w.EndObject(), w.EndObject();
    return json.GetString();
}

void RemoteTools::Tree(se::Entity entity, int depth, int deepest, const std::string& search,
                       size_t& skip, size_t& left, std::string& out) {
    std::string parts;
    for (const auto& type : se::ComponentRegistry::Get().All())
        if (type->get(entity) && type->name != "Transform")
            parts += (parts.empty() ? "" : ", ") + type->name +
                     (type->module.empty() ? "" : " (game code)");
    const auto children = entity.GetChildren();
    if (search.empty() || Contains(NameOf(entity), search) || Contains(parts, search)) {
        if (skip) {
            --skip;
        } else if (left) {
            --left;
            out += std::string(search.empty() ? static_cast<size_t>(depth) * 2 : 0, ' ') +
                   Id(entity) + "  " + NameOf(entity) + (parts.empty() ? "" : "  [" + parts + "]") +
                   (depth >= deepest && !children.empty()
                        ? "  (" + std::to_string(children.size()) + " children)"
                        : "") +
                   "\n";
        } else {
            ++skip, left = 0;  // (nothing more is shown; `skip` tells the caller)
        }
    }
    if (depth < deepest)
        for (se::Entity child : children) Tree(child, depth + 1, deepest, search, skip, left, out);
}

Result RemoteTools::GetScene(const Json& a) {
    Only(a, {"entity", "depth", "search", "offset"});
    auto&             scene   = editor_.document.Scene();
    const int         deepest = Int(a, "depth", 100, 0, 100);
    const std::string search  = String(a, "search", "");
    const size_t      offset  = static_cast<size_t>(Int(a, "offset", 0, 0, 1 << 30));
    size_t            skip = offset, left = 400;
    std::string       out;
    if (const Json* root = Get(a, "entity")) {
        Tree(Entity(*root), 0, deepest, search, skip, left, out);
    } else {
        for (se::Entity e : se::SceneFile::InOrder(scene))
            if (!e.HasParent()) Tree(e, 0, deepest, search, skip, left, out);
    }
    if (out.empty()) return {search.empty() ? "The scene is empty" : "Nothing found"};
    if (!left && skip)
        out += "(there are more: ask again with offset " + std::to_string(offset + 400) + ")\n";
    return {"Scene '" + editor_.document.Name() + "'" +
            (editor_.document.Playing() ? ", the running copy" : "") + "\n" + out};
}

Result RemoteTools::GetEntities(const Json& a) {
    Only(a, {"entities"});
    std::string out;
    for (const Json& one : Array(a, "entities").GetArray())
        out += (out.empty() ? "" : "\n") + Describe(Entity(one));
    return {out};
}

Result RemoteTools::ComponentTypes(const Json& a) {
    Only(a, {"names"});
    const auto& all = se::ComponentRegistry::Get().All();
    if (!Get(a, "names")) {
        std::map<std::string, std::vector<std::string>> groups;
        for (const auto& type : all)
            groups[type->module.empty() ? type->category : type->category + " (game code)"]
                .push_back(type->name);
        std::string out;
        for (const auto& [group, names] : groups) out += group + ": " + Joined(names) + "\n";
        return {out + "Ask with names for their fields."};
    }
    // A component of each, in a scene of its own, has the values they start with.
    se::Scene scratch("Types", se::SceneSettings{.EnablePhysics = false, .RunComponents = false});
    rapidjson::StringBuffer json;
    Writer                  w(json);
    w.StartArray();
    for (const Json& one : Array(a, "names").GetArray()) {
        if (!one.IsString()) throw Wrong("'names' must be strings");
        const auto&         type   = TypeOf(Text(one));
        se::Entity          entity = scratch.CreateEntity("Type");
        rapidjson::Document start;
        start.Parse(se::SceneFile::WriteComponent(type, type.add(entity, {})).c_str());
        w.StartObject();
        w.Key("name"), w.String(type.name.c_str());
        if (!type.module.empty()) w.Key("gameCode"), w.Bool(true);
        w.Key("fields"), w.StartObject();
        for (const auto& f : type.fields) {
            w.Key(f.name.c_str()), w.StartObject();
            w.Key("type"), w.String(f.isColor ? "color" : Name(f.type));
            if (f.max > f.min) w.Key("min"), w.Double(f.min), w.Key("max"), w.Double(f.max);
            if (!f.options.empty()) {
                w.Key("options"), w.StartArray();
                for (const auto& option : f.options) w.String(option.c_str());
                w.EndArray();
            }
            if (!f.files.empty()) w.Key("files"), w.String(f.files.c_str());
            if (const auto it = start.FindMember(f.name.c_str()); it != start.MemberEnd())
                w.Key("default"), it->value.Accept(w);
            w.EndObject();
        }
        w.EndObject(), w.EndObject();
    }
    w.EndArray();
    return {json.GetString()};
}

// Everything a request asks for is checked before the scene is touched: it is carried out whole, or
// not at all.
void RemoteTools::Check(const Json& components, const std::map<std::string, bool>& keys) {
    if (!components.IsObject())
        throw Wrong("'components' must be an object: {\"Light\": {\"intensity\": 2}}");
    for (const auto& one : components.GetObject()) {
        const auto& type = TypeOf(Text(one.name));
        if (!one.value.IsObject())
            throw Wrong(type.name + " must be an object with its fields, {} for the usual ones");
        for (const auto& member : one.value.GetObject()) {
            const std::string name  = Text(member.name);
            const auto*       field = type.FindField(name);
            if (!field) {
                std::vector<std::string> names;
                for (const auto& f : type.fields) names.push_back(f.name);
                throw Wrong(type.name + " has no field '" + name + "'; it has " + Joined(names));
            }
            const std::string expected = Expected(*field, member.value);
            if (!expected.empty()) throw Wrong(type.name + "." + name + " takes " + expected);
            if (field->type == se::FieldType::Entity && member.value.IsString()) {
                const std::string id = Text(member.value);
                if (!keys.contains(id)) Find(id);
            }
        }
    }
}

void RemoteTools::CheckNew(const Json& e, std::map<std::string, bool>& keys) {
    Only(e, {"name", "key", "kind", "asset", "components", "children"});
    const std::string kind = String(e, "kind", ""), asset = String(e, "asset", "");
    if (!kind.empty() && !asset.empty()) throw Wrong("give 'kind' or 'asset', not both");
    if (!kind.empty()) {
        std::vector<std::string> all;
        for (const auto& one : KindsOfEntity()) all.push_back(one.name);
        for (const auto& one : KindsOfUI()) all.push_back(one);
        if (std::find(all.begin(), all.end(), kind) == all.end())
            throw Wrong("there is no kind '" + kind + "'; there are " + Joined(all));
    }
    if (!asset.empty()) {
        std::error_code   ec;
        const fs::path    file = Inside(asset);
        const std::string types =
            se::ComponentRegistry::Get().Find("Model")->FindField("file")->files;
        if (!fs::is_regular_file(file, ec)) throw Wrong("there is no file '" + asset + "'");
        if ((" " + types + " ").find(" " + Lower(ToUtf8(file.extension())) + " ") ==
            std::string::npos)
            throw Wrong("'" + asset + "' is not a model (" + types + ")");
    }
    if (const Json* components = Get(e, "components")) Check(*components, keys);
    if (Get(e, "children"))
        for (const Json& child : Array(e, "children").GetArray()) CheckNew(child, keys);
}

se::Entity RemoteTools::MakeNew(const Json& e, se::Entity parent, Keys& keys) {
    auto&             scene = editor_.document.Scene();
    const std::string kind = String(e, "kind", ""), asset = String(e, "asset", "");
    const auto&       ui = KindsOfUI();
    se::Entity        made;
    if (std::find(ui.begin(), ui.end(), kind) != ui.end()) {
        made = CreateUI(scene, kind, parent);
        if (kind == "Canvas" && parent.IsValid()) made.SetParent(parent);
    } else {
        if (!asset.empty()) {
            made = editor_.CreateFromAsset(Inside(asset), {0, 0, 0});
        } else if (!kind.empty()) {
            // (At the origin, not where the viewport happens to look.)
            const auto at = std::exchange(editor_.newEntityAt, se::Vector3(0.0f));
            for (const auto& one : KindsOfEntity())
                if (kind == one.name) made = editor_.Create(one.name, one.component, one.mesh);
            editor_.newEntityAt = at;
        } else {
            made = scene.CreateEntity("Entity");
        }
        if (parent.IsValid()) made.SetParent(parent);
    }
    const std::string name = String(e, "name", "");
    if (!name.empty()) made.GetComponent<se::NameComponent>().Name = name;
    if (parent.IsValid() && made.GetParent() != parent)
        elsewhere_ += "Note: '" + NameOf(made) + "' is in '" + NameOf(made.GetParent()) + "': '" +
                      NameOf(parent) + "' is no part of an interface, as it has no RectTransform\n";
    // What makes it a part of an interface comes before its children, which look for that.
    if (const Json* components = Get(e, "components"))
        for (const char* part : {"Canvas", "RectTransform"})
            if (components->HasMember(part) && !TypeOf(part).get(made)) TypeOf(part).add(made, {});
    if (const std::string key = String(e, "key", ""); !key.empty()) keys["$" + key] = made;
    made_.push_back({made, Get(e, "components")});
    if (const Json* children = Get(e, "children"))
        for (const Json& child : children->GetArray()) MakeNew(child, made, keys);
    return made;
}

void RemoteTools::SetComponents(se::Entity entity, const Json& components, const Keys& keys) {
    for (const auto& one : components.GetObject()) {
        const auto& type = TypeOf(Text(one.name));
        const auto  fill = [&](void* component) {
            rapidjson::Document plain(rapidjson::kObjectType);
            for (const auto& member : one.value.GetObject()) {
                const auto* field = type.FindField(Text(member.name));
                if (field->type != se::FieldType::Entity) {
                    plain.AddMember(Json(member.name, plain.GetAllocator()),
                                     Json(member.value, plain.GetAllocator()), plain.GetAllocator());
                    continue;
                }
                se::Entity other;
                if (member.value.IsString()) {
                    const auto it = keys.find(Text(member.value));
                    other         = it != keys.end() ? it->second : Entity(member.value);
                }
                *static_cast<se::Entity*>(field->at(component)) = other;
            }
            rapidjson::StringBuffer                    text;
            rapidjson::Writer<rapidjson::StringBuffer> w(text);
            plain.Accept(w);
            se::SceneFile::ReadComponent(type, component, text.GetString());
        };
        // A new behaviour gets its values before it wakes up.
        bool filled = false;
        if (!type.get(entity))
            type.add(entity, [&](void* fresh) {
                if (type.behaviour) fill(fresh), filled = true;
            });
        if (!filled) fill(type.get(entity));
        if (type.changed) type.changed(entity, type.get(entity));
    }
}

Result RemoteTools::Create(const Json& a) {
    Only(a, {"entities", "parent", "select"});
    const Json& list = Array(a, "entities");
    // The keys first: an entity may name one that comes after it.
    std::map<std::string, bool> known;
    const auto                  collect = [&](const auto& self, const Json& e) -> void {
        if (!e.IsObject()) throw Wrong("each of 'entities' must be an object");
        if (const std::string key = String(e, "key", "");
            !key.empty() && !known.emplace("$" + key, true).second)
            throw Wrong("two entities have the key '" + key + "'");
        if (const Json* children = Get(e, "children"); children && children->IsArray())
            for (const Json& child : children->GetArray()) self(self, child);
    };
    for (const Json& e : list.GetArray()) collect(collect, e);
    for (const Json& e : list.GetArray()) CheckNew(e, known);
    const se::Entity parent = Get(a, "parent") ? Entity(*Get(a, "parent")) : se::Entity();

    const se::Entity selected = editor_.document.Selected();
    Keys             keys;
    made_.clear(), elsewhere_.clear();
    std::vector<se::Entity> roots;
    for (const Json& e : list.GetArray()) roots.push_back(MakeNew(e, parent, keys));
    const auto made = std::exchange(made_, {});
    for (const auto& [entity, components] : made)
        if (components) SetComponents(entity, *components, keys);
    editor_.document.Touch();
    editor_.document.Select(Bool(a, "select", true) && !roots.empty() ? roots.back() : selected);

    std::string out  = "Made:\n";
    size_t      skip = 0, left = 400;
    for (se::Entity root : roots) {
        // (With the canvas that was made for them.)
        if (!parent.IsValid() && root.HasParent())
            out += "in " + Id(root.GetParent()) + "  " + NameOf(root.GetParent()) + "\n";
        Tree(root, 0, 100, "", skip, left, out);
    }
    return {out + elsewhere_};
}

Result RemoteTools::Update(const Json& a) {
    Only(a, {"changes"});
    auto&       scene = editor_.document.Scene();
    const Json& list  = Array(a, "changes");
    for (const Json& c : list.GetArray()) {
        Only(c, {"entity", "name", "parent", "index", "components", "remove"});
        const se::Entity entity = Entity(Need(c, "entity"));
        if (Get(c, "name") && String(c, "name").empty()) throw Wrong("a name cannot be empty");
        Int(c, "index", 0, 0, 1 << 20);
        if (const Json* parent = Get(c, "parent"))
            for (se::Entity e = Entity(*parent); e.IsValid(); e = e.GetParent())
                if (e == entity)
                    throw Wrong("'" + NameOf(entity) + "' cannot go inside itself or its children");
        if (const Json* components = Get(c, "components")) Check(*components, {});
        if (Get(c, "remove"))
            for (const Json& name : Array(c, "remove").GetArray()) {
                if (!name.IsString()) throw Wrong("'remove' takes names of components");
                const auto& type = TypeOf(Text(name));
                if (!type.removable) throw Wrong(type.name + " cannot be removed");
                if (!type.get(entity)) throw Wrong("'" + NameOf(entity) + "' has no " + type.name);
            }
    }
    std::string out;
    for (const Json& c : list.GetArray()) {
        se::Entity entity = Entity(Need(c, "entity"));
        // The name last: another change may look the entity up by it.
        if (Get(c, "remove"))
            for (const Json& name : Array(c, "remove").GetArray()) {
                const auto& type = TypeOf(Text(name));
                if (type.get(entity)) type.remove(entity);
            }
        const auto parent = c.FindMember("parent");
        if (parent != c.MemberEnd() || Get(c, "index")) {
            const se::Entity to = parent == c.MemberEnd()  ? entity.GetParent()
                                  : parent->value.IsNull() ? se::Entity()
                                                           : Entity(parent->value);
            Reparent(scene, editor_.uiScreen, entity, to, Int(c, "index", -1, 0, 1 << 20));
        }
        if (const Json* components = Get(c, "components")) SetComponents(entity, *components, {});
        out += "Changed " + Id(entity) + "  " + NameOf(entity) + "\n";
    }
    std::vector<std::pair<se::Entity, std::string>> names;
    for (const Json& c : list.GetArray())
        if (Get(c, "name")) names.push_back({Entity(Need(c, "entity")), String(c, "name")});
    for (auto& [entity, name] : names) entity.GetComponent<se::NameComponent>().Name = name;
    editor_.document.Touch();
    if (editor_.document.Playing()) out += "The game is playing: Stop throws this away.\n";
    return {out};
}

Result RemoteTools::Delete(const Json& a) {
    Only(a, {"entities"});
    std::vector<se::Entity> list;
    for (const Json& one : Array(a, "entities").GetArray()) list.push_back(Entity(one));
    auto& registry = editor_.document.Scene().GetRegistry();
    int   count    = 0;
    for (se::Entity entity : list)
        if (registry.valid(entity.GetHandle()))  // (else it went with its parent)
            editor_.Delete(entity), ++count;
    return {"Deleted " + std::to_string(count) + ", with their children"};
}

Result RemoteTools::Duplicate(const Json& a) {
    Only(a, {"entity"});
    const se::Entity copy = editor_.document.Duplicate(Entity(Need(a, "entity")));
    editor_.document.Select(copy);
    return {"Made " + Id(copy) + "  " + NameOf(copy)};
}

Result RemoteTools::Select(const Json& a) {
    Only(a, {"entity", "focus"});
    const Json* which = Get(a, "entity");
    editor_.document.Select(which ? Entity(*which) : se::Entity());
    if (which && Bool(a, "focus", false)) editor_.focusSelected = true;
    return {which ? "Selected" : "Nothing is selected"};
}

// ---- the scene's file, undo, play

Result RemoteTools::Status() {
    auto&                   document = editor_.document;
    const auto&             project  = se::Project::Info();
    const se::Entity        selected = document.Selected();
    rapidjson::StringBuffer json;
    Writer                  w(json);
    w.StartObject();
    w.Key("project"), w.String(project.name.c_str());
    w.Key("folder"), w.String(ToUtf8(se::Project::Root()).c_str());
    w.Key("engine"), w.String(se::BuildName());
    w.Key("startScene"), w.String(project.startScene.c_str());
    w.Key("scene"), w.String(document.Path().empty() ? "" : Slashes(document.Path()).c_str());
    w.Key("unsaved"), w.Bool(document.Unsaved());
    w.Key("state"), w.String(!document.Playing() ? "editing"
                             : document.Paused() ? "paused"
                                                 : "playing");
    w.Key("selected");
    if (selected.IsValid()) {
        w.String(Id(selected).c_str());
    } else {
        w.Null();
    }
    w.Key("gameCode"), w.String(editor_.game.Status().c_str());
    w.Key("renderer"), w.String(se::vkgl::Active() ? "Vulkan" : "OpenGL");
    w.EndObject();
    return {json.GetString()};
}

Result RemoteTools::AnimationGraph(const Json& a) {
    Only(a, {"path", "discard", "states_of", "values"});
    if (Get(a, "path")) {
        const fs::path  path = Inside(String(a, "path"));
        std::error_code ec;
        std::string     error;
        if (!fs::is_regular_file(path, ec)) throw Wrong("there is no file '" + Slashes(path) + "'");
        if (animation_.Unsaved() && !Bool(a, "discard", false))
            throw Wrong("'" + Slashes(editor_.graph) +
                        "' has changes that are not saved: pass discard true to lose them");
        if (!animation_.Load(editor_, path, &error)) throw Wrong(error);
    }
    if (editor_.graph.empty()) throw Wrong("no graph is open: pass path");
    if (const Json* node = Get(a, "states_of")) {
        if (!node->IsInt()) throw Wrong("'states_of' is the id of a node, or 0");
        if (!animation_.Enter(node->GetInt()))
            throw Wrong("node " + std::to_string(node->GetInt()) + " is no state machine");
    }
    const auto& parameters = animation_.Asset().parameters;
    if (const Json* values = Get(a, "values")) {
        if (!values->IsObject()) throw Wrong("'values' is an object: {\"speed\": 2.5}");
        for (const auto& [key, value] : values->GetObject()) {
            const std::string name = key.GetString();
            if (std::none_of(parameters.begin(), parameters.end(),
                             [&](const auto& p) { return p.name == name; }))
                throw Wrong("the graph has no parameter '" + name + "'");
            if (!value.IsNumber() && !value.IsBool())
                throw Wrong("'" + name + "' is a number, or true or false");
            animation_.Set(name, value.IsNumber()  ? value.GetFloat()
                                 : value.GetBool() ? 1.0f
                                                   : 0.0f);
        }
    }
    std::string out = "In the Animation panel: " + Slashes(editor_.graph);
    if (animation_.Unsaved()) out += " (not saved)";
    for (const auto& p : parameters) {
        char value[32];
        std::snprintf(value, sizeof(value), "%g", animation_.Value(p.name));
        out += "\n" + p.name + " = " + value;
    }
    for (const auto& n : animation_.Asset().nodes)
        if (const std::string state = animation_.StateOf(n.id); !state.empty())
            out += "\nNode " + std::to_string(n.id) + " is in the state '" + state + "'";
    return {out};
}
Result RemoteTools::SceneFile(const Json& a) {
    Only(a, {"action", "path", "discard"});
    const std::string action   = String(a, "action");
    auto&             document = editor_.document;
    std::string       error;
    const auto        path = [&] {
        fs::path file = Inside(String(a, "path"));
        if (file.extension().empty()) file += se::SceneFile::kExtension;
        return file;
    };
    if (action == "new" || action == "open") {
        const fs::path  file = action == "open" ? path() : fs::path();
        std::error_code ec;
        if (action == "open" && !fs::is_regular_file(file, ec))
            throw Wrong("there is no file '" + Slashes(file) + "'");
        if (document.Unsaved() && !Bool(a, "discard", false))
            throw Wrong("'" + document.Name() +
                        "' has changes that are not saved: save it, or pass discard true to lose "
                        "them");
        if (action == "new") {
            document.New();
        } else if (!document.Open(file, &error)) {
            throw Wrong(error);
        }
        return {"The scene is now '" + document.Name() + "'"};
    }
    if (action == "save") {
        if (document.Playing()) throw Wrong("stop the game first");
        const fs::path file = Get(a, "path") ? path() : document.Path();
        if (file.empty())
            throw Wrong(
                "the scene has no file yet: pass path, such as assets/scenes/level.mstscene");
        std::error_code ec;
        fs::create_directories(file.parent_path(), ec);
        if (!editor_.saveScene(file, &error)) throw Wrong(error);
        return {"Saved " + Slashes(file)};
    }
    if (action == "set_start") {
        const std::string file = Slashes(Get(a, "path") ? path() : document.Path());
        std::error_code   ec;
        if (file.empty() || !fs::is_regular_file(FromUtf8(file), ec))
            throw Wrong("save the scene first");
        if (!se::Project::SetStartScene(file, &error)) throw Wrong(error);
        return {"The project now starts with " + file};
    }
    throw Wrong("'action' is one of new, open, save, set_start");
}

Result RemoteTools::Undo(const Json& a) {
    Only(a, {"steps", "redo"});
    auto& document = editor_.document;
    if (document.Playing()) throw Wrong("stop the game first");
    const int  steps = Int(a, "steps", 1, 1, 200);
    const bool redo  = Bool(a, "redo", false);
    int        done  = 0;
    for (; done < steps && (redo ? document.CanRedo() : document.CanUndo()); ++done)
        redo ? document.Redo() : document.Undo();
    if (!done) throw Wrong(redo ? "there is nothing to redo" : "there is nothing to undo");
    return {std::to_string(done) + (redo ? " redone" : " undone") +
            ". The entities have new ids: call get_scene."};
}

namespace {
// Down for as long as this lives, also when the client goes away meanwhile.
struct HeldKeys {
    HeldKeys(Editor& e, std::vector<se::KeyCode> k) : editor(e), keys(std::move(k)) {
        editor.gameHasKeys = !keys.empty();
        for (const auto key : keys) se::InputManager::Get().OnKeyPressed(key);
    }
    ~HeldKeys() {
        editor.gameHasKeys = false;
        for (const auto key : keys) se::InputManager::Get().OnKeyReleased(key);
    }
    Editor&                  editor;
    std::vector<se::KeyCode> keys;
};
}  // namespace

Result RemoteTools::Play(const Json& a, Later& later) {
    Only(a, {"action", "frames", "keys"});
    const std::string action   = String(a, "action");
    auto&             document = editor_.document;
    if (Get(a, "keys") && action != "step") throw Wrong("'keys' goes with step");
    if (action == "play") {
        if (document.Playing()) {
            document.SetPaused(false);
        } else {
            document.Play();
            if (!document.Playing()) throw Wrong("the scene cannot play: see read_console");
        }
        return {"Playing. The entities of the running copy have ids of their own: call get_scene."};
    }
    if (action == "stop") {
        document.Stop();
        return {"Stopped. The scene is as it was before Play."};
    }
    if (!document.Playing()) throw Wrong("the game is not playing");
    if (action == "pause") {
        document.SetPaused(true);
        return {"Paused"};
    }
    if (action != "step") throw Wrong("'action' is one of play, stop, pause, step");
    const int                frames = Int(a, "frames", 1, 1, 3600);
    std::vector<se::KeyCode> keys;
    if (Get(a, "keys"))
        for (const Json& name : Array(a, "keys").GetArray())
            if (!name.IsString() ||
                !se::InputManager::TryParseKey(Text(name), &keys.emplace_back()))
                throw Wrong("'keys' are names such as W, Space, Left, LeftShift, F1");
    document.SetPaused(true);
    document.StepOnce();
    later = [this, frames, held = std::make_shared<HeldKeys>(editor_, std::move(keys)),
             left = frames - 1]() mutable -> std::optional<Result> {
        if (!editor_.document.Playing()) return Result{"The game stopped", "", true};
        if (left-- <= 0)
            return Result{"Paused after " + std::to_string(frames) + " frames of 1/60 s"};
        editor_.document.StepOnce();
        return std::nullopt;
    };
    return {};
}

Result RemoteTools::ClickUI(const Json& a) {
    Only(a, {"entity"});
    if (!editor_.document.Playing()) throw Wrong("only while the game plays: call play first");
    auto&            scene  = editor_.document.Scene();
    const se::Entity entity = Entity(Need(a, "entity"));
    if (!scene.GetUI().Click(scene, entity))
        throw Wrong("'" + NameOf(entity) +
                    "' cannot be clicked: it is no control, or it is hidden or turned off");
    return {"Clicked '" + NameOf(entity) + "'"};
}

// ---- code, console

Result RemoteTools::Compile(Later& later) {
    auto& game = editor_.game;
    if (!GameCode::Supported())
        throw Wrong("this editor cannot load game code: it was built without SE_ENGINE_SHARED");
    if (!game.HasSource()) throw Wrong("the project has no CMakeLists.txt");
    if (editor_.build.Running()) throw Wrong("the game is being built: wait for it");
    editor_.Compile();
    later = [this]() -> std::optional<Result> {
        if (editor_.game.Compiling()) return std::nullopt;
        const auto& errors = editor_.game.Errors();
        if (errors.empty()) return Result{"Compiled and loaded. The entities have new ids."};
        std::string out = "The code did not compile; the code that was loaded stays.\n";
        for (size_t i = 0; i < errors.size() && i < 50; ++i) out += errors[i] + "\n";
        return Result{out, "", true};
    };
    return {};
}

Result RemoteTools::Build(const Json& a, Later& later) {
    Only(a, {"folder"});
    auto& build    = editor_.build;
    auto& document = editor_.document;
    if (build.Running()) throw Wrong("the game is being built already");
    if (editor_.game.Compiling()) throw Wrong("the game code is being compiled: wait for it");
    if (document.Unsaved())
        throw Wrong("'" + document.Name() +
                    "' has changes that are not saved, and a build has only what is in the "
                    "files: call scene_file save first");
    const fs::path folder = Get(a, "folder")
                                ? se::Project::Root() / Inside(String(a, "folder"))
                                : fs::path();
    const auto     why    = [this] {
        std::string out    = "The game was not built.\n";
        const auto& errors = editor_.build.Errors();
        for (size_t i = 0; i < errors.size() && i < 50; ++i) out += errors[i] + "\n";
        return out;
    };
    if (!build.Start(se::Project::Root(), folder, LogBuild)) throw Wrong(why());
    later = [this, why]() -> std::optional<Result> {
        if (editor_.build.Running()) return std::nullopt;
        if (editor_.build.Ended() != GameBuild::Result::Done) return Result{why(), "", true};
        return Result{"Built. The game runs with " + ToUtf8(editor_.build.Program())};
    };
    return {};
}

std::string RemoteTools::Rows(uint64_t after, int level, const std::string& contains,
                              size_t limit) {
    static const char*       names[] = {"info", "warning", "error"};
    std::vector<std::string> rows;
    for (const auto& row : console_.Rows())
        if (row.number > after && row.level >= level &&
            (contains.empty() || Contains(row.text, contains)))
            rows.push_back(row.time + " " + names[row.level] + ": " + row.text);
    std::string out;
    for (size_t i = rows.size() > limit ? rows.size() - limit : 0; i < rows.size(); ++i)
        out += rows[i] + "\n";
    return out;
}

Result RemoteTools::ReadConsole(const Json& a) {
    Only(a, {"level", "after", "contains", "limit"});
    static const std::vector<std::string> levels = {"info", "warning", "error"};
    const auto it = std::find(levels.begin(), levels.end(), String(a, "level", "info"));
    if (it == levels.end()) throw Wrong("'level' is one of info, warning, error");
    const Json* after = Get(a, "after");
    if (after && !after->IsUint64()) throw Wrong("'after' must be a whole number");
    const std::string rows =
        Rows(after ? after->GetUint64() : 0, static_cast<int>(it - levels.begin()),
             String(a, "contains", ""), static_cast<size_t>(Int(a, "limit", 100, 1, 1000)));
    return {(rows.empty() ? "Nothing\n" : rows) + "(for what comes next: after " +
            std::to_string(console_.Last()) + ")"};
}

Result RemoteTools::Command(const Json& a) {
    Only(a, {"command"});
    const std::string command = String(a, "command");
    console_.Rows();
    const uint64_t before = console_.Last();
    console_.Run(command);
    return {Rows(before, 0, "", 200)};
}

// ---- pictures

Result RemoteTools::Screenshot(const Json& a, Later& later) {
    Only(a, {"view", "max_size", "camera", "screen"});
    const std::string view    = String(a, "view", "viewport");
    const int         longest = Int(a, "max_size", 1024, 64, 4096);
    const auto        picture = [longest](const std::vector<uint8_t>& rgba, int w, int h) {
        const std::string png = PictureAsPng(rgba, w, h, longest);
        if (png.empty()) throw Wrong("the picture cannot be made");
        return Result{"", png};
    };
    if (view == "ui") {
        const auto kept = editor_.uiScreen;
        if (const Json* screen = Get(a, "screen")) {
            if (!Numbers(*screen, 2) || (*screen)[0].GetFloat() < 16 ||
                (*screen)[1].GetFloat() < 16 || (*screen)[0].GetFloat() > 8192 ||
                (*screen)[1].GetFloat() > 8192)
                throw Wrong("'screen' is [width, height] in pixels, from 16 to 8192");
            editor_.uiScreen = {(*screen)[0].GetFloat(), (*screen)[1].GetFloat()};
        }
        std::vector<uint8_t> rgba;
        int                  width = 0, height = 0;
        interface_.SavePicture(editor_, rgba, width, height);
        editor_.uiScreen = kept;
        return picture(rgba, width, height);
    }
    if (view != "viewport" && view != "window")
        throw Wrong("'view' is one of viewport, ui, window");
    if (const Json* camera = Get(a, "camera")) {
        if (view != "viewport") throw Wrong("'camera' is for the viewport");
        Only(*camera, {"position", "target"});
        if (editor_.document.Playing()) throw Wrong("while the game plays, the camera is its own");
        viewport_.Look(Vector(*camera, "position"), Vector(*camera, "target"));
        editor_.throughCamera = false;
    }
    // Drawn once more with all that was changed; the window a few times: its panels need it.
    later = [this, picture, view,
             left = view == "window" ? 3 : 1]() mutable -> std::optional<Result> {
        if (--left > 0) return std::nullopt;
        std::vector<uint8_t> rgba;
        int                  width = 0, height = 0;
        if (view == "window" ? !WindowPixels(rgba, width, height)
                             : !viewport_.Pixels(rgba, width, height))
            throw Wrong("the picture cannot be read");
        return picture(rgba, width, height);
    };
    return {};
}

// ---- the project's own windows and menu entries

Result RemoteTools::Extensions(const Json& a) {
    Only(a, {"menu", "window"});
    auto& extensions = editor_.extensions;
    if (Get(a, "menu")) {
        const std::string path = String(a, "menu");
        if (!extensions.RunMenu(path))
            throw Wrong("there is no menu entry '" + path + "', or it is off now");
        return {"Runs before the next frame; read_console has what it logs"};
    }
    if (Get(a, "window")) {
        const std::string title = String(a, "window");
        const auto&       all   = extensions.All().windows;
        if (std::none_of(all.begin(), all.end(), [&](const auto& w) { return w.title == title; }))
            throw Wrong("the project has no window '" + title + "'");
        extensions.OpenWindow(title);
        return {"Open; screenshot with view window shows it"};
    }
    std::string out;
    for (const auto& window : extensions.All().windows) out += "window: " + window.title + "\n";
    for (const auto& entry : extensions.All().menus)
        out += "menu: " + entry.path + (entry.shortcut.empty() ? "" : "  " + entry.shortcut) + "\n";
    for (const auto& one : extensions.All().inspectors) out += "inspector: " + one.component + "\n";
    return {out.empty() ? "The project's code adds nothing to the editor (SE_GAME_EDITOR)" : out};
}

// ---- the engine's documentation and headers

Result RemoteTools::EngineDocs(const Json& a) {
    Only(a, {"read", "search", "from_line", "lines"});
    // Pages are named docs/..., headers as a game includes them: engine/...
    const fs::path  root = EngineFolder();
    std::error_code ec;
    if (!fs::is_directory(root / "docs", ec))
        throw Wrong("the engine's folder is not at " + ToUtf8(root) + " any more");
    std::map<std::string, fs::path> files;
    for (const auto& [folder, base] :
         {std::pair(root / "docs", root),
          std::pair(root / "engine/include/engine", root / "engine/include")})
        for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end;
             it.increment(ec)) {
            const std::string name = Slashes(it->path().lexically_relative(base));
            const auto        type = it->path().extension();
            // (Plans and notes say what may never have been made.)
            if (name == "docs/planning" || name == "docs/notes" || name == "docs/adr")
                it.disable_recursion_pending();
            else if (type == ".md" || type == ".h")
                files[name] = it->path();
        }
    if (Get(a, "read")) {
        const std::string name = String(a, "read");
        const auto        it   = files.find(name);
        if (it == files.end()) throw Wrong("there is no '" + name + "'; search finds the names");
        return {Part(it->second, name, a)};
    }
    std::string out;
    if (!Get(a, "search")) {
        out =
            "To write game code: docs/GameCode.md. Interfaces of the game: docs/systems/GameUI.md. "
            "Windows and menus in the editor: docs/EditorExtensions.md.\n";
        for (const auto& [name, path] : files)
            if (name.starts_with("docs/")) out += name + "\n";
        return {out};
    }
    const std::string search = String(a, "search");
    if (search.empty()) throw Wrong("'search' is empty");
    int found = 0;
    for (const auto& [name, path] : files) {
        std::ifstream in(path);
        int           line = 0;
        for (std::string text; std::getline(in, text);) {
            ++line;
            if (!Contains(text, search) || ++found > 100) continue;
            out += name + ":" + std::to_string(line) + ": " +
                   text.substr(std::min(text.find_first_not_of(" \t"), text.size())) + "\n";
        }
    }
    if (found > 100) out += "(" + std::to_string(found) + " in all; the first 100 are here)\n";
    return {out.empty() ? "Nothing found" : out};
}

// ---- files

Result RemoteTools::ListFiles(const Json& a) {
    Only(a, {"folder", "contains"});
    const std::string folder = String(a, "folder", "."), contains = String(a, "contains", "");
    const fs::path    start = folder == "." || folder.empty() ? fs::path(".") : Inside(folder);
    std::error_code   ec;
    if (!fs::is_directory(start, ec)) throw Wrong("there is no folder '" + folder + "'");
    std::vector<std::string> files;
    size_t                   total = 0;
    for (fs::recursive_directory_iterator
             it(start, fs::directory_options::skip_permission_denied, ec),
         end;
         !ec && it != end; it.increment(ec)) {
        const fs::path    path = it->path().lexically_normal();
        const std::string name = Slashes(path);
        std::error_code   ignored;
        if (it->is_directory(ignored)) {
            if (name == "saved" || name == ".git") it.disable_recursion_pending();
            continue;
        }
        if (!contains.empty() && !Contains(name, contains)) continue;
        if (++total <= 500)
            files.push_back(name + "  " + std::to_string(it->file_size(ignored)) + " bytes");
    }
    std::sort(files.begin(), files.end());
    std::string out = files.empty() ? "Nothing found" : Joined(files, "\n");
    if (total > files.size())
        out += "\n(" + std::to_string(total) + " in all: ask for a folder, or with contains)";
    return {out};
}

Result RemoteTools::ReadFile(const Json& a) {
    Only(a, {"path", "from_line", "lines"});
    const fs::path  path = Inside(String(a, "path"));
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) throw Wrong("there is no file '" + Slashes(path) + "'");
    return {Part(path, Slashes(path), a)};
}

Result RemoteTools::WriteFile(const Json& a) {
    Only(a, {"path", "text"});
    const fs::path    path = Inside(String(a, "path"));
    const std::string text = String(a, "text");
    if (path.lexically_normal() == editor_.document.Path().lexically_normal())
        throw Wrong("that scene is open in the editor: change its entities, then save it");
    std::error_code ec;
    const bool      existed = fs::exists(path, ec);
    if (existed && !fs::is_regular_file(path, ec)) throw Wrong("that is a folder");
    if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
    // Written beside and renamed: the old one stays whole if this fails.
    fs::path part = path;
    part += ".new";
    std::ofstream out(part, std::ios::binary);
    out << text;
    out.close();
    if (out) fs::rename(part, path, ec);
    if (!out || ec) {
        std::error_code ignored;
        fs::remove(part, ignored);
        throw Wrong("cannot write '" + Slashes(path) + "'");
    }
    return {(existed ? "Written over " : "Made ") + Slashes(path)};
}

// ----

Result RemoteTools::Run(const std::string& tool, const Json& a, Later& later) {
    try {
        if (!a.IsObject()) throw Wrong("the arguments must be an object");
        if (tool == "editor_status") return Status();
        if (tool == "get_scene") return GetScene(a);
        if (tool == "get_entities") return GetEntities(a);
        if (tool == "list_component_types") return ComponentTypes(a);
        if (tool == "create_entities") return Create(a);
        if (tool == "update_entities") return Update(a);
        if (tool == "delete_entities") return Delete(a);
        if (tool == "duplicate_entity") return Duplicate(a);
        if (tool == "select_entity") return Select(a);
        if (tool == "scene_file") return SceneFile(a);
        if (tool == "animation_graph") return AnimationGraph(a);
        if (tool == "undo") return Undo(a);
        if (tool == "play") return Play(a, later);
        if (tool == "click_ui") return ClickUI(a);
        if (tool == "compile_game_code") return Compile(later);
        if (tool == "build_game") return Build(a, later);
        if (tool == "read_console") return ReadConsole(a);
        if (tool == "run_console_command") return Command(a);
        if (tool == "screenshot") return Screenshot(a, later);
        if (tool == "editor_extensions") return Extensions(a);
        if (tool == "engine_docs") return EngineDocs(a);
        if (tool == "list_files") return ListFiles(a);
        if (tool == "read_file") return ReadFile(a);
        if (tool == "write_file") return WriteFile(a);
        throw Wrong("this editor has no tool '" + tool + "': it may be of another version");
    } catch (const std::exception& e) {
        later = nullptr;
        return {e.what(), "", true};
    }
}

std::optional<Result> RemoteTools::Ready(const Later& later) {
    try {
        return later();
    } catch (const std::exception& e) { return Result{e.what(), "", true}; }
}

}  // namespace mst
