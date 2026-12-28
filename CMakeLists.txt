cmake_minimum_required(VERSION 3.16)
project(SimpleEngineProject LANGUAGES CXX C)


set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# RelWithDebInfo is what games are handed out with. CMake links it incrementally, which keeps all the
# code that nobody calls; linked as Release is, the engine's DLL is a third smaller.
if (MSVC)
    foreach (kind EXE SHARED)
        string(REGEX REPLACE "/INCREMENTAL(:[A-Za-z]+)?" "" CMAKE_${kind}_LINKER_FLAGS_RELWITHDEBINFO
                "${CMAKE_${kind}_LINKER_FLAGS_RELWITHDEBINFO}")
        string(APPEND CMAKE_${kind}_LINKER_FLAGS_RELWITHDEBINFO " /INCREMENTAL:NO /OPT:REF /OPT:ICF")
    endforeach ()
endif ()

# Read version from ENGINE_VERSION file
file(READ "${CMAKE_SOURCE_DIR}/ENGINE_VERSION" VERSION_CONTENT)
string(STRIP "${VERSION_CONTENT}" VERSION_STRING)
string(REPLACE "." ";" VERSION_LIST ${VERSION_STRING})
list(GET VERSION_LIST 0 VERSION_MAJOR)
list(GET VERSION_LIST 1 VERSION_MINOR)
list(GET VERSION_LIST 2 VERSION_PATCH)

# Get git hash
execute_process(
    COMMAND git rev-parse --short HEAD
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    OUTPUT_VARIABLE GIT_HASH
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)
if(NOT GIT_HASH)
    set(GIT_HASH "unknown")
endif()

# Set build type string
if(NOT CMAKE_BUILD_TYPE)
    set(BUILD_TYPE "Debug")
else()
    set(BUILD_TYPE ${CMAKE_BUILD_TYPE})
endif()

# Generate Version.h
configure_file(
    "${CMAKE_SOURCE_DIR}/engine/include/Version.h.in"
    "${CMAKE_SOURCE_DIR}/engine/include/Version.h"
    @ONLY
)

message(STATUS "SimpleEngine v${VERSION_STRING} (${GIT_HASH}) - ${BUILD_TYPE}")
add_subdirectory(libs/mmath)
add_subdirectory(engine)
#add_subdirectory(apps/sandbox)
add_subdirectory(apps/third_person_game)
add_subdirectory(apps/ssgi_test)
add_subdirectory(apps/animation_test)
add_subdirectory(apps/cluster_samples)
add_subdirectory(tools/editor)
add_subdirectory(tools/map_editor)
add_subdirectory(tools/ui_editor)

set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        PROPERTY VS_STARTUP_PROJECT monster_editor)
