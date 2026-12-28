#pragma once

#include <typeinfo>

#include <mmath/Luma.h>
#include "LinearMath/btVector3.h"

struct GLFWwindow;
struct GLFWmonitor;
struct GLFWcursor;

namespace se {
// Math Types - imported from Luma library
using Vector2    = luma::Vector2;
using Vector3    = luma::Vector3;
using Vector4    = luma::Vector4;
using Matrix4    = luma::Matrix4;
using Matrix3    = luma::Matrix3;
using Matrix2    = luma::Matrix2;
using Quaternion = luma::Quaternion;
using Color      = luma::Color;

// Input Types
using MouseButton = uint16_t;
using KeyCode     = uint16_t;

// Windowing Types
using WindowHandle  = GLFWwindow*;
using MonitorHandle = GLFWmonitor*;
using CursorHandle  = GLFWcursor*;

// Event system types
using EventTypeId = std::size_t;

[[nodiscard]] inline glm::vec3 ToGlm(const btVector3& v) noexcept {
    return glm::vec3{
        static_cast<float>(v.getX()),
        static_cast<float>(v.getY()),
        static_cast<float>(v.getZ())
    };
}

[[nodiscard]] inline btVector3 ToBt(const glm::vec3& v) noexcept {
    return btVector3{
        static_cast<btScalar>(v.x),
        static_cast<btScalar>(v.y),
        static_cast<btScalar>(v.z)
    };
}

namespace detail {
// One number for a type in every module: the engine, the program and the DLLs it loads each have
// their own GetTypeId<T>.
EventTypeId TypeIdOf(const std::type_info& type);

template <typename T>
EventTypeId GetTypeId() {
    static const EventTypeId id = TypeIdOf(typeid(T));
    return id;
}
} // namespace detail

// Smart pointer aliases
template <typename T>
using Scope = std::unique_ptr<T>;

template <typename T, typename... Args>
constexpr Scope<T> CreateScope(Args&&... args) {
    return std::make_unique<T>(std::forward<Args>(args)...);
}

template <typename T>
using Ref = std::shared_ptr<T>;

template <typename T, typename... Args>
constexpr Ref<T> CreateRef(Args&&... args) {
    return std::make_shared<T>(std::forward<Args>(args)...);
}

// Utility macros
#define BIT(x) (1 << x)
#define SE_BIND_EVENT_FN(fn)                                    \
    [this](auto&&... args) -> decltype(auto) {                  \
        return this->fn(std::forward<decltype(args)>(args)...); \
    }

#define DEBUG
} // namespace se

// ECS includes - must come after se namespace types are defined
#include "engine/ecs/Component.h"
#include "engine/ecs/Entity.h"
#include "engine/ecs/Scene.h"

// Core utilities
#include "engine/core/Time.h"
