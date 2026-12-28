#include "engine/ecs/ComponentRegistry.h"

#include <algorithm>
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

ComponentType& ComponentRegistry::Add(const std::string& name) {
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
