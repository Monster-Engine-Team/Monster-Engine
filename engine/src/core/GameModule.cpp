#include "engine/core/GameModule.h"

#include <cstring>
#include <system_error>

#include "engine/Log.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace fs = std::filesystem;

namespace se {
namespace {

bool Fail(std::string* error, const std::string& why) {
    if (error) *error = why;
    return false;
}

#ifdef _WIN32
void* OpenLibrary(const fs::path& path, std::string& why) {
    void* handle = LoadLibraryW(path.c_str());
    if (!handle) why = std::system_category().message(static_cast<int>(GetLastError()));
    return handle;
}
void CloseLibrary(void* handle) {
    FreeLibrary(static_cast<HMODULE>(handle));
}
void* FindSymbol(void* handle, const char* name) {
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(handle), name));
}
#else
void* OpenLibrary(const fs::path& path, std::string& why) {
    void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) why = dlerror();
    return handle;
}
void CloseLibrary(void* handle) {
    dlclose(handle);
}
void* FindSymbol(void* handle, const char* name) {
    return dlsym(handle, name);
}
#endif

}  // namespace

bool GameModule::Load(const fs::path& dll, const fs::path& copyDir, const std::string& name,
                      std::string* error) {
#ifndef SE_SHARED
    (void)dll, (void)copyDir, (void)name;
    return Fail(
        error,
        "this program was built with the engine inside it; game code needs SE_ENGINE_SHARED");
#else
    if (IsLoaded()) return Fail(error, "game code is already loaded");
    std::error_code ec;
    if (!fs::exists(dll, ec)) return Fail(error, "not built yet: " + dll.string());
    // Another name each time: the copies loaded before stay in use (see Unload).
    fs::path copy = dll;
    if (!copyDir.empty()) fs::create_directories(copyDir, ec);
    for (int i = 0; i < 1000 && !copyDir.empty(); ++i) {
        copy = copyDir / (dll.stem().string() + std::to_string(i) + dll.extension().string());
        fs::remove(copy, ec);
        ec.clear();
        if (fs::copy_file(dll, copy, ec)) break;
    }
    if (ec) return Fail(error, "cannot copy " + dll.string() + ": " + ec.message());

    std::string why;
    void*       handle = OpenLibrary(fs::absolute(copy, ec), why);
    if (!handle) return Fail(error, "cannot load " + dll.string() + ": " + why);
    const auto abi = reinterpret_cast<const char* (*)()>(FindSymbol(handle, "SE_GameAbi"));
    const auto registerAll =
        reinterpret_cast<void (*)(ComponentRegistry&)>(FindSymbol(handle, "SE_GameRegister"));
    if (!abi || !registerAll) {
        CloseLibrary(handle);
        return Fail(error, dll.string() + " has no SE_GAME_MODULE");
    }
    if (std::strcmp(abi(), SE_GAME_ABI) != 0) {
        const std::string theirs = abi();
        CloseLibrary(handle);
        return Fail(error, "built for another engine (" + theirs +
                               ", this one is " SE_GAME_ABI "); build it again");
    }

    handle_ = handle, name_ = name;
    auto& registry = ComponentRegistry::Get();
    registry.SetModule(name);
    registerAll(registry);
    registry.SetModule("");
    SE_LOG_INFO("Game code loaded: {}", dll.string());
    return true;
#endif
}

void* GameModule::Find(const char* symbol) const {
    return handle_ ? FindSymbol(handle_, symbol) : nullptr;
}

void GameModule::Unload() {
    if (!handle_) return;
    ComponentRegistry::Get().RemoveModule(name_);
    // The library stays in memory until the program ends: the engine may still hold something the
    // game made (a material in the last frame's lists, a callback), whose code is in there.
    handle_ = nullptr, name_.clear();
}

}  // namespace se
