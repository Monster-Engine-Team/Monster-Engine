#include "engine/ecs/ComponentRegistry.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>

#include "engine/Log.h"

namespace se {

int64_t ComponentField::GetInt(void* component) const {
    const void* p = at(component);
    // (Little-endian: the low bytes come first.)
    uint64_t raw = 0;
    std::memcpy(&raw, p, bytes);
    if (isSigned && bytes < 8 && (raw >> (bytes * 8 - 1)) & 1) raw |= ~uint64_t(0) << (bytes * 8);
    return static_cast<int64_t>(raw);
}

void ComponentField::SetInt(void* component, int64_t value) const {
    std::memcpy(at(component), &value, bytes);
}

const ComponentField* ComponentType::FindField(std::string_view field) const {
    for (const auto& f : fields)
        if (f.name == field) return &f;
    return nullptr;
}

void ComponentType::AddField(std::string_view field, FieldShape shape,
                             std::function<void*(void*)> at) {
    ComponentField f;
    f.name     = field;
    f.type     = shape.type;
    f.bytes    = shape.bytes;
    f.isSigned = shape.isSigned;
    f.at       = std::move(at);
    fields.push_back(std::move(f));
}

void ComponentType::AddField(std::string_view field, FieldShape shape, ReadField read,
                             const void* data, size_t size) {
    struct Data {
        alignas(8) std::array<std::byte, 16> bytes{};
    } copy;
    assert(size <= copy.bytes.size());
    if (size) std::memcpy(copy.bytes.data(), data, size);
    AddField(field, shape, [read, copy](void* c) { return read(c, copy.bytes.data()); });
}

void ComponentType::SetCategory(std::string_view value) {
    category = value;
}

void ComponentType::SetBehaviour(const Behaviour& of) {
    behaviour = true;
    get       = [of](Entity e) -> void* {
        if (!e.HasComponent<ScriptComponent>()) return nullptr;
        for (const auto& c : e.GetComponent<ScriptComponent>().components)
            if (c && typeid(*c) == *of.type) return of.down(c.get());
        return nullptr;
    };
    add = [of, get = get](Entity e, const std::function<void(void*)>& setup) -> void* {
        if (void* there = get(e)) return there;
        const auto made = of.make();
        void*      self = of.down(made.get());
        if (setup) setup(self);
        e.AttachComponent(made);
        return self;
    };
    remove = [of, get = get](Entity e) {
        if (void* there = get(e)) e.DetachComponent(of.up(there));
    };
}

ComponentRegistry& ComponentRegistry::Get() {
    static ComponentRegistry registry;
    return registry;
}

ComponentRegistry::ComponentRegistry() {
    RegisterEngineComponents(*this);
}

const ComponentType* ComponentRegistry::Find(std::string_view name) const {
    for (const auto& type : types_)
        if (type->name == name) return type.get();
    return nullptr;
}

ComponentType& ComponentRegistry::Add(std::string_view name) {
    const bool taken = Find(name) != nullptr;
    if (taken) SE_LOG_ERROR("ComponentRegistry: '{}' is already registered", name);
    auto& list = taken ? rejected_ : types_;
    list.push_back(std::make_unique<ComponentType>());
    list.back()->name   = name;
    list.back()->module = module_;
    return *list.back();
}

void ComponentRegistry::RemoveModule(const std::string& module) {
    for (auto* list : {&types_, &rejected_})
        std::erase_if(*list, [&](const auto& type) { return type->module == module; });
}

}  // namespace se
