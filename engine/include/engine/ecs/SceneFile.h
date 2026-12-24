#pragma once
/**
 * SceneFile - a scene saved as text (.mstscene, JSON).
 *
 * Entities, who is whose child, and every registered component (ComponentRegistry.h) with its
 * fields. A component whose type is not registered, for instance because the game's code is not
 * loaded, is kept as it was read and written back.
 *
 * Not saved: components that are not registered and were added in code.
 */
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "engine/ecs/Entity.h"

namespace se {

class Scene;
struct ComponentType;

// Components read from a file whose type nobody registered.
struct UnknownComponents {
    struct One {
        std::string name, json;
    };
    std::vector<One> list;
};

class SceneFile {
   public:
    static constexpr const char* kExtension = ".mstscene";

    // The file's text. `entities` gets the scene's entities in the order they are written: entity
    // i has the id i + 1 in the file.
    static std::string Write(Scene& scene, std::vector<Entity>* entities = nullptr);
    // Adds the entities of a text to the scene; `entities` gets them in the file's order. On
    // failure the scene is left as it was.
    static bool Read(Scene& scene, std::string_view text, std::string* error = nullptr,
                     std::vector<Entity>* entities = nullptr);

    // Written beside the old file, then put in its place: a crash leaves one of the two whole.
    static bool Save(Scene& scene, const std::filesystem::path& path, std::string* error = nullptr);
    static bool Load(Scene& scene, const std::filesystem::path& path, std::string* error = nullptr,
                     std::vector<Entity>* entities = nullptr);

    // The entities in the order the file has them: parents before their children.
    static std::vector<Entity> InOrder(Scene& scene);

    // One component's fields as JSON, and back. For copy and paste. References to other entities
    // are left out.
    static std::string WriteComponent(const ComponentType& type, void* component);
    static bool ReadComponent(const ComponentType& type, void* component, std::string_view json);
};

}  // namespace se
