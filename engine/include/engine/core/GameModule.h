#pragma once
/**
 * GameModule - a game's code as a DLL, loaded by a program such as the editor.
 *
 * In one source file of the game:
 *
 *   #include "engine/core/GameModule.h"
 *
 *   SE_GAME_MODULE(registry) {
 *       registry.Register<Health>("Health").Field("max", &Health::max);
 *   }
 *
 * The engine must be a DLL as well (SE_ENGINE_SHARED in CMake), so that both use the same one.
 */
#include <Version.h>

#include <filesystem>
#include <string>

#include "engine/ecs/ComponentRegistry.h"

#define SE_STRING2_(x) #x
#define SE_STRING_(x)  SE_STRING2_(x)

// What must be the same in the engine and in a game's code: the engine's version and, for MSVC,
// the kind of build (a debug build's containers have another layout).
#ifdef _MSC_VER
#define SE_GAME_ABI SIMPLEENGINE_VERSION_STRING " " SE_STRING_(_ITERATOR_DEBUG_LEVEL)
#else
#define SE_GAME_ABI SIMPLEENGINE_VERSION_STRING
#endif

#ifdef _WIN32
#define SE_GAME_EXPORT extern "C" __declspec(dllexport)
#else
#define SE_GAME_EXPORT extern "C" __attribute__((visibility("default")))
#endif

#define SE_GAME_MODULE(registry)              \
    SE_GAME_EXPORT const char* SE_GameAbi() { \
        return SE_GAME_ABI;                   \
    }                                         \
    SE_GAME_EXPORT void SE_GameRegister(se::ComponentRegistry& registry)

namespace se {

class GameModule {
   public:
    GameModule() = default;
    ~GameModule() {
        Unload();
    }
    GameModule(const GameModule&)            = delete;
    GameModule& operator=(const GameModule&) = delete;

    // Loads a copy of `dll`, made in `copyDir`, so that the game can be built again meanwhile, and
    // registers its components under the module `name`. With an empty `copyDir` it loads `dll`
    // itself, as an exported game does.
    bool Load(const std::filesystem::path& dll, const std::filesystem::path& copyDir,
              const std::string& name, std::string* error = nullptr);

    // Forgets the game's components. First destroy every scene that has them.
    void Unload();

    bool IsLoaded() const {
        return handle_ != nullptr;
    }
    const std::string& Name() const {
        return name_;
    }

    // A function that the game's code exports, or null.
    void* Find(const char* symbol) const;

   private:
    void*       handle_ = nullptr;
    std::string name_;
};

}  // namespace se
