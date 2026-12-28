#pragma once
/**
 * ComponentRegistry - component types known by name.
 *
 * What a scene file saves and an editor shows: the type's name, its fields, and how to add, find
 * and remove it on an entity. The engine's own components are in it from the start; a game adds
 * its own:
 *
 *   registry.Register<Health>("Health")
 *       .Field("max", &Health::max).Range(1, 1000)
 *       .Field("regenerates", &Health::regenerates);
 *
 * A type is default-constructible. Its name and its fields' names go into scene files: renaming
 * one drops what was saved under the old name.
 */
#include <concepts>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <typeinfo>
#include <utility>
#include <vector>

#include "Engine.h"
#include "engine/ecs/Scene.h"

namespace se {

enum class FieldType { Bool, Int, Float, Vector2, Vector3, Vector4, String, Enum, Entity };

struct ComponentField {
    std::string                 name;
    FieldType                   type = FieldType::Float;
    std::function<void*(void*)> at;  // the value inside a component

    // Int and Enum: how the value is stored.
    uint8_t bytes    = 4;
    bool    isSigned = true;

    // For an editor.
    double                   min = 0.0, max = 0.0;  // no limits when equal
    float                    step    = 0.1f;        // change per pixel dragged
    bool                     isColor = false;       // Vector3 or Vector4
    std::vector<std::string> options;  // Enum: its values from 0 on. String: the ones to pick from
    bool                     isMultiline = false;  // String
    std::string              files;    // String that names a file: its extensions, ".fbx .gltf"

    int64_t GetInt(void* component) const;  // Int and Enum
    void    SetInt(void* component, int64_t value) const;
};

struct ComponentType {
    std::string                 name;
    std::string                 category = "Game";
    std::string                 module;             // the game code it came from; empty: the engine
    bool                        behaviour = false;  // derives se::Component
    bool                        removable = true;
    std::vector<ComponentField> fields;

    const ComponentField* FindField(std::string_view field) const;

    // The entity's component of this very type, or null.
    std::function<void*(Entity)> get;
    // Adds one (or returns the one there). `setup` gets it before Awake runs; `changed` is not
    // called.
    std::function<void*(Entity, const std::function<void(void*)>& setup)> add;
    std::function<void(Entity)>                                           remove;
    // Call after writing fields: loads the files they name, drops cached values. May be empty.
    std::function<void(Entity, void*)> changed;
};

template <typename T>
class ComponentBuilder;

class ComponentRegistry {
   public:
    static ComponentRegistry& Get();

    // Fails (logs, and the type is not listed) if the name is taken.
    template <typename T>
    ComponentBuilder<T> Register(const std::string& name);

    const ComponentType*                               Find(std::string_view name) const;
    const std::vector<std::unique_ptr<ComponentType>>& All() const {
        return types_;
    }

    // Types registered from now on belong to this module. Empty: the engine.
    void SetModule(const std::string& module) {
        module_ = module;
    }
    // Forgets a module's types. Before its code is unloaded, once no scene has them.
    void RemoveModule(const std::string& module);

   private:
    ComponentRegistry();
    ComponentType& Add(const std::string& name);

    std::vector<std::unique_ptr<ComponentType>> types_, rejected_;
    std::string                                 module_;
};

// The engine's own types; called by ComponentRegistry::Get.
void RegisterEngineComponents(ComponentRegistry& registry);

template <typename T>
class ComponentBuilder {
   public:
    explicit ComponentBuilder(ComponentType& type) : type_(&type) {}

    template <typename C, typename V>
    ComponentBuilder& Field(const std::string& name, V C::* member) {
        static_assert(std::is_base_of_v<C, T>, "the field is not one of this component");
        return Add<V>(name, [member](void* c) -> void* { return &(static_cast<T*>(c)->*member); });
    }

    // For a value inside another: .Field("mass", [](Body& b) -> float& { return b.data.mass; })
    template <typename F>
        requires std::invocable<F, T&> && std::is_lvalue_reference_v<std::invoke_result_t<F, T&>>
    ComponentBuilder& Field(const std::string& name, F access) {
        return Add<std::remove_reference_t<std::invoke_result_t<F, T&>>>(
            name, [access](void* c) -> void* { return &access(*static_cast<T*>(c)); });
    }

    // These say more about the field added last.
    ComponentBuilder& Range(double min, double max) {
        type_->fields.back().min = min, type_->fields.back().max = max;
        return *this;
    }
    ComponentBuilder& Step(float step) {
        type_->fields.back().step = step;
        return *this;
    }
    ComponentBuilder& Color() {
        type_->fields.back().isColor = true;
        return *this;
    }
    ComponentBuilder& Multiline() {
        type_->fields.back().isMultiline = true;
        return *this;
    }
    ComponentBuilder& Options(std::initializer_list<const char*> names) {
        type_->fields.back().options.assign(names.begin(), names.end());
        return *this;
    }
    ComponentBuilder& File(const std::string& extensions) {
        type_->fields.back().files = extensions;
        return *this;
    }

    // These are about the type.
    ComponentBuilder& Category(const std::string& category) {
        type_->category = category;
        return *this;
    }
    ComponentBuilder& Required() {
        type_->removable = false;
        return *this;
    }
    ComponentBuilder& OnChanged(std::function<void(Entity, T&)> run) {
        type_->changed = [run = std::move(run)](Entity e, void* c) { run(e, *static_cast<T*>(c)); };
        return *this;
    }

   private:
    template <typename V>
    ComponentBuilder& Add(const std::string& name, std::function<void*(void*)> at) {
        ComponentField f;
        f.name = name;
        f.at   = std::move(at);
        if constexpr (std::is_same_v<V, bool>) {
            f.type = FieldType::Bool;
        } else if constexpr (std::is_enum_v<V> || std::is_integral_v<V>) {
            f.type  = std::is_enum_v<V> ? FieldType::Enum : FieldType::Int;
            f.bytes = sizeof(V);
            if constexpr (std::is_integral_v<V>) f.isSigned = std::is_signed_v<V>;
        } else if constexpr (std::is_same_v<V, float>) {
            f.type = FieldType::Float;
        } else if constexpr (std::is_same_v<V, Vector2>) {
            f.type = FieldType::Vector2;
        } else if constexpr (std::is_same_v<V, Vector3>) {
            f.type = FieldType::Vector3;
        } else if constexpr (std::is_same_v<V, Vector4>) {
            f.type = FieldType::Vector4;
        } else if constexpr (std::is_same_v<V, std::string>) {
            f.type = FieldType::String;
        } else {
            static_assert(std::is_same_v<V, Entity>, "a field of this type cannot be saved");
            f.type = FieldType::Entity;
        }
        type_->fields.push_back(std::move(f));
        return *this;
    }

    ComponentType* type_;
};

template <typename T>
ComponentBuilder<T> ComponentRegistry::Register(const std::string& name) {
    static_assert(std::is_default_constructible_v<T>,
                  "a registered component needs a default constructor");
    ComponentType& type = Add(name);
    if constexpr (std::is_base_of_v<Component, T>) {
        type.behaviour = true;
        type.get       = [](Entity e) -> void* {
            if (!e.HasComponent<ScriptComponent>()) return nullptr;
            for (const auto& c : e.GetComponent<ScriptComponent>().components)
                if (c && typeid(*c) == typeid(T)) return static_cast<T*>(c.get());
            return nullptr;
        };
        type.add = [get = type.get](Entity e, const std::function<void(void*)>& setup) -> void* {
            if (void* there = get(e)) return there;
            auto made = std::make_shared<T>();
            if (setup) setup(made.get());
            e.AttachComponent(made);
            return made.get();
        };
        type.remove = [get = type.get](Entity e) {
            if (void* there = get(e)) e.DetachComponent(static_cast<T*>(there));
        };
    } else {
        type.get = [](Entity e) -> void* {
            return e.HasComponent<T>() ? &e.GetComponent<T>() : nullptr;
        };
        type.add = [](Entity e, const std::function<void(void*)>& setup) -> void* {
            if (e.HasComponent<T>()) return &e.GetComponent<T>();
            T& made = e.AddComponent<T>();
            if (setup) setup(&made);
            return &made;
        };
        type.remove = [](Entity e) {
            if (e.HasComponent<T>()) e.RemoveComponent<T>();
        };
    }
    return ComponentBuilder<T>(type);
}

}  // namespace se
