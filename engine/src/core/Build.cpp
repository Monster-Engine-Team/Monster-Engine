#include "engine/core/Build.h"

#include <Version.h>

#include "BuildStamp.h"  // written by each build: cmake/BuildStamp.cmake

namespace se {

const char* BuildName() {
    return SIMPLEENGINE_VERSION_STRING " (" SE_BUILD_STAMP ")";
}

}  // namespace se
