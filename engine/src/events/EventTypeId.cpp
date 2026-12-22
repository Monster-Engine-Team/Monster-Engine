#include <mutex>
#include <string>
#include <unordered_map>

#include "Engine.h"

namespace se::detail {

EventTypeId TypeIdOf(const std::type_info& type) {
    // Kept by name: a type_info goes away with the DLL it came from.
#ifdef _MSC_VER
    const char* name = type.raw_name();
#else
    const char* name = type.name();
#endif
    static std::mutex                                   lock;
    static std::unordered_map<std::string, EventTypeId> ids;
    std::lock_guard                                     guard(lock);
    return ids.try_emplace(name, ids.size()).first->second;
}

}  // namespace se::detail
