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
#include <cstddef>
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

    // For ComponentBuilder. A game has hundreds of fields: what they share is compiled once, in the
    // engine, and the templates only say what is their own.
    struct FieldShape {
        FieldType type     = FieldType::Float;
        uint8_t   bytes    = 4;
        bool      isSigned = true;
    };
    struct Behaviour {
        const std::type_info* type;
        std::shared_ptr<Component> (*make)();
        void* (*down)(Component*);  // to the type itself, and back
        Component* (*up)(void*);
    };
    // `data` (up to 16 bytes) is copied, and `read` gets it with the component.
    using ReadField = void* (*)(void* component, const void* data);
    void AddField(std::string_view field, FieldShape shape, ReadField read, const void* data,
                  size_t size);
    void AddField(std::string_view field, FieldShape shape, std::function<void*(void*)> at);
    void SetBehaviour(const Behaviour& of);
    void SetCategory(std::string_view value);
};

template <typename T>
class ComponentBuilder;

class ComponentRegistry {
   public:
    static ComponentRegistry& Get();

    // Fails (logs, and the type is not listed) if the name is taken.
    template <typename T>
    ComponentBuilder<T> Register(std::string_view name);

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
    ComponentType& Add(std::string_view name);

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
    ComponentBuilder& Field(std::string_view name, V C::* member) {
        static_assert(std::is_base_of_v<C, T>, "the field is not one of this component");
        const ComponentType::ReadField read = [](void* c, const void* data) -> void* {
            return &(static_cast<T*>(c)->**static_cast<V C::* const*>(data));
        };
        type_->AddField(name, ShapeOf<V>(), read, &member, sizeof(member));
        return *this;
    }

    // For a value inside another: .Field("mass", [](Body& b) -> float& { return b.data.mass; })
    template <typename F>
        requires std::invocable<F, T&> && std::is_lvalue_reference_v<std::invoke_result_t<F, T&>>
    ComponentBuilder& Field(std::string_view name, F access) {
        using V = std::remove_reference_t<std::invoke_result_t<F, T&>>;
        if constexpr (std::is_empty_v<F> && std::is_default_constructible_v<F>) {
            const ComponentType::ReadField read = [](void* c, const void*) -> void* {
                return &F{}(*static_cast<T*>(c));
            };
            type_->AddField(name, ShapeOf<V>(), read, nullptr, 0);
        } else {
            type_->AddField(name, ShapeOf<V>(),
                            [access](void* c) -> void* { return &access(*static_cast<T*>(c)); });
        }
        return *this;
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
    ComponentBuilder& Category(std::string_view category) {
        type_->SetCategory(category);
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
    static constexpr ComponentType::FieldShape ShapeOf() {
        if constexpr (std::is_same_v<V, bool>) {
            return {FieldType::Bool};
        } else if constexpr (std::is_enum_v<V>) {
            return {FieldType::Enum, sizeof(V)};
        } else if constexpr (std::is_integral_v<V>) {
            return {FieldType::Int, sizeof(V), std::is_signed_v<V>};
        } else if constexpr (std::is_same_v<V, float>) {
            return {FieldType::Float};
        } else if constexpr (std::is_same_v<V, Vector2>) {
            return {FieldType::Vector2};
        } else if constexpr (std::is_same_v<V, Vector3>) {
            return {FieldType::Vector3};
        } else if constexpr (std::is_same_v<V, Vector4>) {
            return {FieldType::Vector4};
        } else if constexpr (std::is_same_v<V, std::string>) {
            return {FieldType::String};
        } else {
            static_assert(std::is_same_v<V, Entity>, "a field of this type cannot be saved");
            return {FieldType::Entity};
        }
    }

    ComponentType* type_;
};

template <typename T>
ComponentBuilder<T> ComponentRegistry::Register(std::string_view name) {
    static_assert(std::is_default_constructible_v<T>,
                  "a registered component needs a default constructor");
    ComponentType& type = Add(name);
    if constexpr (std::is_base_of_v<Component, T>) {
        type.SetBehaviour({&typeid(T),
                           []() -> std::shared_ptr<Component> { return std::make_shared<T>(); },
                           [](Component* c) -> void* { return static_cast<T*>(c); },
                           [](void* c) -> Component* { return static_cast<T*>(c); }});
    } else {
        type.get =
            +[](Entity e) -> void* { return e.HasComponent<T>() ? &e.GetComponent<T>() : nullptr; };
        type.add = +[](Entity e, const std::function<void(void*)>& setup) -> void* {
            if (e.HasComponent<T>()) return &e.GetComponent<T>();
            T& made = e.AddComponent<T>();
            if (setup) setup(&made);
            return &made;
        };
        type.remove = +[](Entity e) {
            if (e.HasComponent<T>()) e.RemoveComponent<T>();
        };
    }
    return ComponentBuilder<T>(type);
}

}  // namespace se
