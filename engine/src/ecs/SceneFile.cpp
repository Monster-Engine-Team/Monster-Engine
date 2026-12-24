#include "engine/ecs/SceneFile.h"

#include <rapidjson/document.h>
#include <rapidjson/error/en.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <sstream>
#include <unordered_map>

#include "engine/Log.h"
#include "engine/ecs/ComponentRegistry.h"
#include "engine/ecs/SimpleComponents.h"

// (windows.h, by way of the precompiled header, makes it GetObjectA.)
#undef GetObject

namespace fs = std::filesystem;

namespace se {
namespace {

constexpr int kFormat = 1;

using Json = rapidjson::Value;
using Ids  = std::unordered_map<entt::entity, int>;

bool Fail(std::string* error, const std::string& why) {
    if (error) *error = why;
    return false;
}

std::string_view Text(const Json& v) {
    return {v.GetString(), v.GetStringLength()};
}

// ---- writing

template <typename W>
void PutFloat(W& w, float v) {
    // The shortest text that reads back as the same float. JSON has no infinity or NaN.
    char       text[32];
    const auto end = std::to_chars(text, text + sizeof(text), std::isfinite(v) ? v : 0.0f).ptr;
    w.RawValue(text, static_cast<size_t>(end - text), rapidjson::kNumberType);
}

template <typename W>
void PutFloats(W& w, const float* v, int count) {
    // On one line, whatever the writer's style.
    std::string text = "[";
    for (int i = 0; i < count; ++i) {
        rapidjson::StringBuffer                    one;
        rapidjson::Writer<rapidjson::StringBuffer> plain(one);
        PutFloat(plain, v[i]);
        text += (i ? ", " : "") + std::string(one.GetString());
    }
    text += ']';
    w.RawValue(text.data(), text.size(), rapidjson::kArrayType);
}

template <typename W>
void PutField(W& w, const ComponentField& f, void* component, const Ids* ids) {
    const void* p = f.at(component);
    if (f.type == FieldType::Entity && !ids) return;
    w.Key(f.name.c_str());
    switch (f.type) {
        case FieldType::Bool:
            w.Bool(*static_cast<const bool*>(p));
            break;
        case FieldType::Int:
            w.Int64(f.GetInt(component));
            break;
        case FieldType::Float:
            PutFloat(w, *static_cast<const float*>(p));
            break;
        case FieldType::Vector2:
            PutFloats(w, static_cast<const float*>(p), 2);
            break;
        case FieldType::Vector3:
            PutFloats(w, static_cast<const float*>(p), 3);
            break;
        case FieldType::Vector4:
            PutFloats(w, static_cast<const float*>(p), 4);
            break;
        case FieldType::String: {
            const auto& s = *static_cast<const std::string*>(p);
            w.String(s.data(), static_cast<rapidjson::SizeType>(s.size()));
            break;
        }
        case FieldType::Enum: {
            const int64_t v = f.GetInt(component);
            if (v >= 0 && v < static_cast<int64_t>(f.options.size())) {
                w.String(f.options[static_cast<size_t>(v)].c_str());
            } else {
                w.Int64(v);
            }
            break;
        }
        case FieldType::Entity: {
            const auto it = ids->find(static_cast<const Entity*>(p)->GetHandle());
            w.Int(it == ids->end() ? 0 : it->second);
            break;
        }
    }
}

template <typename W>
void PutComponent(W& w, const ComponentType& type, void* component, const Ids* ids) {
    w.StartObject();
    for (const auto& f : type.fields) PutField(w, f, component, ids);
    w.EndObject();
}

// The entity's registered components: the data ones in the registry's order, then the behaviours in
// the order they were added, which is the order their Awake runs in.
std::vector<std::pair<const ComponentType*, void*>> ComponentsOf(Entity entity) {
    std::vector<std::pair<const ComponentType*, void*>> found, behaviours;
    for (const auto& type : ComponentRegistry::Get().All())
        if (void* c = type->get(entity))
            (type->behaviour ? behaviours : found).push_back({type.get(), c});
    if (behaviours.empty()) return found;
    const auto& order = entity.GetComponent<ScriptComponent>().components;
    const auto  place = [&](void* c) {
        // (dynamic_cast to void*: the whole object's address, however its bases are laid out.)
        return std::find_if(order.begin(), order.end(),
                             [&](const auto& s) { return dynamic_cast<void*>(s.get()) == c; });
    };
    std::stable_sort(behaviours.begin(), behaviours.end(), [&](const auto& a, const auto& b) {
        return place(a.second) < place(b.second);
    });
    found.insert(found.end(), behaviours.begin(), behaviours.end());
    return found;
}

// ---- reading

bool GetFloats(const Json& v, float* out, rapidjson::SizeType count) {
    if (!v.IsArray() || v.Size() != count) return false;
    for (const auto& one : v.GetArray())
        if (!one.IsNumber()) return false;
    for (rapidjson::SizeType i = 0; i < count; ++i) out[i] = v[i].GetFloat();
    return true;
}

// Writes one field. False if the value is not of the field's type; the field keeps what it had.
bool GetField(const Json& v, const ComponentField& f, void* component,
              const std::vector<Entity>* byId) {
    void* p = f.at(component);
    switch (f.type) {
        case FieldType::Bool:
            if (!v.IsBool()) return false;
            *static_cast<bool*>(p) = v.GetBool();
            return true;
        case FieldType::Int:
            if (!v.IsInt64()) return false;
            f.SetInt(component, v.GetInt64());
            return true;
        case FieldType::Float:
            if (!v.IsNumber()) return false;
            *static_cast<float*>(p) = v.GetFloat();
            return true;
        case FieldType::Vector2:
            return GetFloats(v, static_cast<float*>(p), 2);
        case FieldType::Vector3:
            return GetFloats(v, static_cast<float*>(p), 3);
        case FieldType::Vector4:
            return GetFloats(v, static_cast<float*>(p), 4);
        case FieldType::String:
            if (!v.IsString()) return false;
            *static_cast<std::string*>(p) = Text(v);
            return true;
        case FieldType::Enum: {
            if (v.IsInt64()) {
                f.SetInt(component, v.GetInt64());
                return true;
            }
            if (!v.IsString()) return false;
            const auto it = std::find(f.options.begin(), f.options.end(), Text(v));
            if (it == f.options.end()) return false;
            f.SetInt(component, it - f.options.begin());
            return true;
        }
        case FieldType::Entity: {
            if (!v.IsInt() || !byId) return false;
            const int id             = v.GetInt();
            *static_cast<Entity*>(p) = id > 0 && id <= static_cast<int>(byId->size())
                                           ? (*byId)[static_cast<size_t>(id) - 1]
                                           : Entity();
            return true;
        }
    }
    return false;
}

void GetComponent(const Json& v, const ComponentType& type, void* component,
                  const std::vector<Entity>* byId) {
    for (const auto& m : v.GetObject()) {
        const ComponentField* f = type.FindField(Text(m.name));
        if (!f) {
            SE_LOG_WARN("SceneFile: {} has no field '{}'; its value is dropped", type.name,
                        Text(m.name));
        } else if (!GetField(m.value, *f, component, byId)) {
            SE_LOG_WARN("SceneFile: {}.{} has a value of another type; the default stays",
                        type.name, f->name);
        }
    }
}

const Json* Member(const Json& object, const char* key) {
    const auto it = object.FindMember(key);
    return it == object.MemberEnd() ? nullptr : &it->value;
}

// What Read relies on, checked before the scene is touched.
bool Check(const rapidjson::Document& doc, std::string* error) {
    if (doc.HasParseError())
        return Fail(error, std::string(rapidjson::GetParseError_En(doc.GetParseError())) +
                               " (at byte " + std::to_string(doc.GetErrorOffset()) + ")");
    if (!doc.IsObject()) return Fail(error, "not a scene");
    const Json* format = Member(doc, "format");
    if (!format || !format->IsInt()) return Fail(error, "not a scene: no \"format\"");
    if (format->GetInt() > kFormat) return Fail(error, "made by a newer engine");
    const Json* entities = Member(doc, "entities");
    if (!entities || !entities->IsArray()) return Fail(error, "no \"entities\"");
    int id = 0;
    for (const auto& e : entities->GetArray()) {
        ++id;
        const auto bad = [&](const char* why) {
            return Fail(error, "entity " + std::to_string(id) + ": " + why);
        };
        if (!e.IsObject()) return bad("not an object");
        const Json *own = Member(e, "id"), *name = Member(e, "name"), *parent = Member(e, "parent"),
                   *components = Member(e, "components");
        if (!own || !own->IsInt() || own->GetInt() != id)
            return bad("ids go 1, 2, 3 in the file's order");
        if (!name || !name->IsString()) return bad("no \"name\"");
        if (parent && (!parent->IsInt() || parent->GetInt() < 1 || parent->GetInt() >= id))
            return bad("its parent must come before it");
        if (!components || !components->IsObject()) return bad("no \"components\"");
        for (const auto& c : components->GetObject())
            if (!c.value.IsObject()) return bad("a component is not an object");
    }
    return true;
}

}  // namespace

std::vector<Entity> SceneFile::InOrder(Scene& scene) {
    std::vector<Entity> roots, all;
    for (auto handle : scene.GetRegistry().view<NameComponent, TransformComponent>()) {
        const Entity e(handle, &scene);
        if (!e.HasParent()) roots.push_back(e);
    }
    std::sort(roots.begin(), roots.end(), [](Entity a, Entity b) {
        return entt::to_entity(a.GetHandle()) < entt::to_entity(b.GetHandle());
    });
    const auto add = [&all](const auto& self, Entity e) -> void {
        all.push_back(e);
        for (Entity child : e.GetChildren()) self(self, child);
    };
    for (Entity e : roots) add(add, e);
    return all;
}

std::string SceneFile::Write(Scene& scene, std::vector<Entity>* entities) {
    const std::vector<Entity> all = InOrder(scene);
    Ids                       ids;
    for (size_t i = 0; i < all.size(); ++i) ids[all[i].GetHandle()] = static_cast<int>(i) + 1;

    rapidjson::StringBuffer                          json;
    rapidjson::PrettyWriter<rapidjson::StringBuffer> w(json);
    w.SetIndent(' ', 2);
    w.StartObject();
    w.Key("format"), w.Int(kFormat);
    w.Key("entities"), w.StartArray();
    for (Entity e : all) {
        w.StartObject();
        w.Key("id"), w.Int(ids[e.GetHandle()]);
        w.Key("name"), w.String(e.GetComponent<NameComponent>().Name.c_str());
        if (e.HasParent()) w.Key("parent"), w.Int(ids[e.GetParent().GetHandle()]);
        w.Key("components"), w.StartObject();
        for (const auto& [type, component] : ComponentsOf(e)) {
            w.Key(type->name.c_str());
            PutComponent(w, *type, component, &ids);
        }
        if (e.HasComponent<UnknownComponents>()) {
            for (const auto& one : e.GetComponent<UnknownComponents>().list) {
                rapidjson::Document doc;
                doc.Parse(one.json.c_str());
                w.Key(one.name.c_str());
                doc.Accept(w);
            }
        }
        w.EndObject();
        w.EndObject();
    }
    w.EndArray();
    w.EndObject();
    if (entities) *entities = all;
    return std::string(json.GetString(), json.GetSize()) + '\n';
}

bool SceneFile::Read(Scene& scene, std::string_view text, std::string* error,
                     std::vector<Entity>* entities) {
    rapidjson::Document doc;
    doc.Parse(text.data(), text.size());
    if (!Check(doc, error)) return false;
    const auto list = doc["entities"].GetArray();

    std::vector<Entity> made;
    made.reserve(list.Size());
    for (const auto& e : list) {
        Entity entity = scene.CreateEntity(std::string(Text(e["name"])));
        entity.GetComponent<NameComponent>().Name = Text(e["name"]);  // (an empty one too)
        if (const Json* parent = Member(e, "parent"))
            entity.SetParent(made[static_cast<size_t>(parent->GetInt()) - 1]);
        made.push_back(entity);
    }

    // The data components of every entity, then what they name is loaded, then the behaviours:
    // an Awake finds the whole scene's data in place.
    struct Added {
        Entity               entity;
        const ComponentType* type;
        const Json*          json;
    };
    std::vector<Added> data, behaviours;
    for (rapidjson::SizeType i = 0; i < list.Size(); ++i) {
        for (const auto& c : list[i]["components"].GetObject()) {
            const ComponentType* type = ComponentRegistry::Get().Find(Text(c.name));
            if (type) {
                (type->behaviour ? behaviours : data).push_back({made[i], type, &c.value});
                continue;
            }
            rapidjson::StringBuffer                    json;
            rapidjson::Writer<rapidjson::StringBuffer> w(json);
            c.value.Accept(w);
            if (!made[i].HasComponent<UnknownComponents>())
                made[i].AddComponent<UnknownComponents>();
            made[i].GetComponent<UnknownComponents>().list.push_back(
                {std::string(Text(c.name)), json.GetString()});
        }
    }
    for (const auto& a : data) GetComponent(*a.json, *a.type, a.type->add(a.entity, {}), &made);
    for (const auto& a : data)
        if (a.type->changed) a.type->changed(a.entity, a.type->get(a.entity));
    for (const auto& a : behaviours) {
        void* c = a.type->add(a.entity,
                              [&](void* fresh) { GetComponent(*a.json, *a.type, fresh, &made); });
        if (a.type->changed) a.type->changed(a.entity, c);
    }
    if (entities) *entities = std::move(made);
    return true;
}

bool SceneFile::Save(Scene& scene, const fs::path& path, std::string* error) {
    const std::string text = Write(scene);
    std::error_code   ec;
    if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
    fs::path fresh = path;
    fresh += ".new";
    std::ofstream out(fresh, std::ios::binary);
    out << text;
    out.close();
    if (!out) {
        fs::remove(fresh, ec);
        return Fail(error, "cannot write " + path.string());
    }
    fs::rename(fresh, path, ec);
    if (ec) {
        const std::string why = ec.message();
        fs::remove(fresh, ec);
        return Fail(error, "cannot write " + path.string() + ": " + why);
    }
    return true;
}

bool SceneFile::Load(Scene& scene, const fs::path& path, std::string* error,
                     std::vector<Entity>* entities) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return Fail(error, "cannot read " + path.string());
    std::stringstream text;
    text << in.rdbuf();
    std::string         why;
    std::vector<Entity> own;
    if (!entities) entities = &own;
    if (!Read(scene, text.str(), &why, entities)) return Fail(error, path.string() + ": " + why);
    for (Entity& entity : *entities) {
        if (!entity.HasComponent<UnknownComponents>()) continue;
        for (const auto& unknown : entity.GetComponent<UnknownComponents>().list)
            SE_LOG_WARN("{}: '{}' has a component of an unknown type, {}. It is kept.", path.string(),
                        entity.GetComponent<NameComponent>().Name, unknown.name);
    }
    return true;
}

std::string SceneFile::WriteComponent(const ComponentType& type, void* component) {
    rapidjson::StringBuffer                    json;
    rapidjson::Writer<rapidjson::StringBuffer> w(json);
    PutComponent(w, type, component, nullptr);
    return json.GetString();
}

bool SceneFile::ReadComponent(const ComponentType& type, void* component, std::string_view json) {
    rapidjson::Document doc;
    doc.Parse(json.data(), json.size());
    if (doc.HasParseError() || !doc.IsObject()) return false;
    GetComponent(doc, type, component, nullptr);
    return true;
}

}  // namespace se
