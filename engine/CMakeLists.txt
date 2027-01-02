# Read version from ENGINE_VERSION file
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../ENGINE_VERSION" VERSION_CONTENT)
string(STRIP "${VERSION_CONTENT}" VERSION_STRING)
string(REPLACE "." ";" VERSION_LIST ${VERSION_STRING})
list(GET VERSION_LIST 0 VERSION_MAJOR)
list(GET VERSION_LIST 1 VERSION_MINOR)
list(GET VERSION_LIST 2 VERSION_PATCH)

# Get git hash
execute_process(
    COMMAND git rev-parse --short HEAD
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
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

# Version.h, made here so that a game that adds only this folder has it too
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Version.h.in"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/Version.h"
    @ONLY
)

message(STATUS "SimpleEngine v${VERSION_STRING} (${GIT_HASH}) - ${BUILD_TYPE}")
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
set(IMNODES_IMGUI_TARGET_NAME ImGui)

# bullet
set(BUILD_BULLET2_DEMOS OFF CACHE BOOL "" FORCE)
set(BUILD_CPU_DEMOS OFF CACHE BOOL "" FORCE)
set(BUILD_OPENGL3_DEMOS OFF CACHE BOOL "" FORCE)
set(BUILD_EXTRAS OFF CACHE BOOL "" FORCE)
set(BUILD_UNIT_TESTS OFF CACHE BOOL "" FORCE)
set(BULLET2_MULTITHREADING ON CACHE BOOL "" FORCE)
set(BULLET2_USE_OPEN_MP_MULTITHREADING OFF CACHE BOOL "" FORCE)
set(BULLET2_USE_TBB_MULTITHREADING OFF CACHE BOOL "" FORCE)
set(BULLET2_USE_PPL_MULTITHREADING OFF CACHE BOOL "" FORCE)


# ┏━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┓
# ┃                   COMPILATION RELATED                   ┃
# ┗━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┛
set(CMAKE_UNITY_BUILD OFF)


# ┏━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┓
# ┃                   PLATFORM DETECTION                    ┃
# ┗━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┛
if (WIN32)
    set(SIMPLEENGINE_PLATFORM_DEFINE SIMPLEENGINE_PLATFORM_WINDOWS)
elseif (APPLE)
    set(SIMPLEENGINE_PLATFORM_DEFINE SIMPLEENGINE_PLATFORM_APPLE)
elseif (UNIX)
    set(SIMPLEENGINE_PLATFORM_DEFINE SIMPLEENGINE_PLATFORM_LINUX)
endif ()

# ┏━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┓
# ┃                 DEPENDENCY DIRECTORY SETUP              ┃
# ┗━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┛
# The engine as a DLL, so an editor and the game code it loads share one engine. Off: a static library.
option(SE_ENGINE_SHARED "Build the engine as a shared library" OFF)

set(third_party_dir third_party)
set(spdlog_DIR ${third_party_dir}/spdlog)
set(imgui_DIR ${third_party_dir}/imgui)
set(imnodes_DIR ${third_party_dir}/imnodes)
set(imguizmo_DIR ${third_party_dir}/ImGuizmo)
set(glfw_DIR ${third_party_dir}/glfw)
set(glad_DIR ${third_party_dir}/glad)
set(entt_DIR ${third_party_dir}/entt)
set(stb_DIR ${third_party_dir}/stb)
set(rmlui_DIR ${third_party_dir}/RmlUi)
set(bullet_DIR ${third_party_dir}/bullet)
set(assimp_DIR ${third_party_dir}/assimp)


add_library(stb STATIC
        ${stb_DIR}/stb_image.cpp
        ${stb_DIR}/stb_image.h
        ${stb_DIR}/stb_vorbis.c
)
target_compile_definitions(stb PUBLIC STB_VORBIS_NO_STDIO STB_VORBIS_NO_PUSHDATA_API)
# ┏━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┓
# ┃                 IMPORT EXTERNAL PROJECTS                ┃
# ┗━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┛
add_subdirectory(${spdlog_DIR})
if (SE_ENGINE_SHARED)
    # Programs call these too, and they keep state (the ImGui context, GL's function pointers, GLFW's
    # windows): one copy each, as DLLs. RmlUi, below, as well.
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    set(BUILD_SHARED_LIBS ON)
    add_subdirectory(${imgui_DIR})
    add_subdirectory(${glfw_DIR})
    add_subdirectory(${glad_DIR})
    unset(BUILD_SHARED_LIBS)
    target_compile_definitions(glad PUBLIC GLAD_GLAPI_EXPORT PRIVATE GLAD_GLAPI_EXPORT_BUILD)
    if (WIN32)
        target_compile_definitions(ImGui PRIVATE "IMGUI_API=__declspec(dllexport)" INTERFACE "IMGUI_API=__declspec(dllimport)")
    endif ()
    # ImGuizmo exports through IMGUI_API, so it goes into ImGui's DLL.
    target_sources(ImGui PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/${imguizmo_DIR}/ImGuizmo.cpp)
    add_library(ImGuizmo INTERFACE)
    target_link_libraries(ImGuizmo INTERFACE ImGui)
else ()
    add_subdirectory(${imgui_DIR})
    add_subdirectory(${imguizmo_DIR})
    add_subdirectory(${glfw_DIR})
    add_subdirectory(${glad_DIR})
endif ()
add_subdirectory(${imnodes_DIR})
add_subdirectory(${entt_DIR})
add_subdirectory(${bullet_DIR})

# FreeType Configuration
set(freetype_DIR ${third_party_dir}/freetype)
set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
add_subdirectory(${freetype_DIR})

# OpenAL Soft (LGPL, kept as a shared library): 3D audio. Only the library is built.
set(openal_DIR ${third_party_dir}/openal)
foreach(opt ALSOFT_UTILS ALSOFT_EXAMPLES ALSOFT_TESTS ALSOFT_INSTALL ALSOFT_INSTALL_CONFIG
        ALSOFT_INSTALL_HRTF_DATA ALSOFT_INSTALL_AMBDEC_PRESETS ALSOFT_INSTALL_EXAMPLES
        ALSOFT_INSTALL_UTILS ALSOFT_UPDATE_BUILD_VERSION)
    set(${opt} OFF CACHE BOOL "" FORCE)
endforeach()
set(ALSOFT_NO_CONFIG_UTIL ON CACHE BOOL "" FORCE)
add_subdirectory(${openal_DIR})
# Bullet sets a global postfix per configuration; the DLL keeps one name in every build.
set_target_properties(OpenAL PROPERTIES DEBUG_POSTFIX "" RELWITHDEBINFO_POSTFIX "" MINSIZEREL_POSTFIX "" RELEASE_POSTFIX "")

# Create alias for RmlUI to find FreeType
add_library(Freetype::Freetype ALIAS freetype)

# RmlUi Configuration
set(RMLUI_NO_THIRDPARTY_CONTAINERS ON CACHE BOOL "" FORCE)
set(RMLUI_FONT_ENGINE "freetype" CACHE STRING "" FORCE)
if (SE_ENGINE_SHARED)
    set(BUILD_SHARED_LIBS ON)
    add_subdirectory(${rmlui_DIR})
    unset(BUILD_SHARED_LIBS)
else ()
    add_subdirectory(${rmlui_DIR})
endif ()

# Assimp Configuration
set(ASSIMP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ASSIMP_TOOLS OFF CACHE BOOL "" FORCE)
set(ASSIMP_NO_EXPORT ON CACHE BOOL "" FORCE)
set(ASSIMP_INSTALL OFF CACHE BOOL "" FORCE)
set(ASSIMP_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
add_subdirectory(${assimp_DIR})

find_package(OpenGL REQUIRED)

file(GLOB_RECURSE PROJECT_SRCS CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
)
# The light bake is a library of its own, so that a program can use it without the engine.
list(FILTER PROJECT_SRCS EXCLUDE REGEX "/src/lightbake/")
if (NOT TARGET se_lightbake)
    add_subdirectory(src/lightbake)
endif ()

# meshoptimizer (MIT): mesh simplification for the levels of detail (renderer/MeshLod.h).
set(meshoptimizer_DIR ${third_party_dir}/meshoptimizer)
file(GLOB MESHOPTIMIZER_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/${meshoptimizer_DIR}/*.cpp")

# bc7enc_rdo's BC7 encoder and decoder (MIT or public domain, third_party/bc7enc/LICENSE): textures
# compressed as they are loaded (renderer/BlockTexture.h).
set(bc7enc_DIR ${third_party_dir}/bc7enc)

if (SE_ENGINE_SHARED)
    set(SE_ENGINE_LIBRARY SHARED)
else ()
    set(SE_ENGINE_LIBRARY STATIC)
endif ()
add_library(simple_engine ${SE_ENGINE_LIBRARY}
        ${PROJECT_SRCS}
        ${MESHOPTIMIZER_SRCS}
        ${bc7enc_DIR}/bc7enc.cpp
        ${bc7enc_DIR}/bc7decomp.cpp
)
if (SE_ENGINE_SHARED)
    # Every function is exported; data programs reach through the headers is marked SE_API (core/Api.h).
    if (MSVC)
        set(exports ${CMAKE_CURRENT_BINARY_DIR}/exports-$<CONFIG>)
        file(GENERATE OUTPUT ${exports}.txt CONTENT "$<JOIN:$<TARGET_OBJECTS:simple_engine>,\n>\n")
        add_custom_command(TARGET simple_engine PRE_LINK
                COMMAND ${CMAKE_COMMAND} -DOBJECTS=${exports}.txt -DOUT=${exports}.def
                        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/ExportList.cmake
                VERBATIM)
        target_link_options(simple_engine PRIVATE /DEF:${exports}.def)
    else ()
        set_target_properties(simple_engine PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
    endif ()
    target_compile_definitions(simple_engine PUBLIC SE_SHARED PRIVATE SE_ENGINE_BUILD)
    if (MSVC)
        # No _PchSym_ symbol in the precompiled header's object: the export list cannot hold its name.
        target_compile_options(simple_engine PRIVATE /Yl-)
    endif ()
    # Delay loading is the DLL's own business, not that of the programs that link it.
    set(SE_DELAYLOAD_SCOPE PRIVATE)
else ()
    set(SE_DELAYLOAD_SCOPE INTERFACE)
endif ()

# METIS 5.2.1 and the GKlib it runs on (both Apache 2.0, third_party/metis/LICENSE.txt): graph
# partitioning for the cluster geometry's clusters and groups (renderer/ClusterMesh.h). Prebuilt
# release libraries (/MD).
set(metis_DIR ${CMAKE_CURRENT_SOURCE_DIR}/${third_party_dir}/metis)
target_include_directories(simple_engine PRIVATE ${metis_DIR}/include ${bc7enc_DIR})
target_link_libraries(simple_engine PRIVATE ${metis_DIR}/lib/metis.lib ${metis_DIR}/lib/GKlib.lib)

target_include_directories(simple_engine PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${meshoptimizer_DIR}
        ${openal_DIR}/include
        ${assimp_DIR}/contrib/rapidjson/include
        ${spdlog_DIR}/include
        ${imgui_DIR}
        ${imnodes_DIR}
        ${imguizmo_DIR}
        ${glad_DIR}/include
        ${glfw_DIR}/include
        ${stb_DIR}
        ${entt_DIR}
        ${rmlui_DIR}/Include
        ${bullet_DIR}/src
        ${assimp_DIR}/include
        ${CMAKE_BINARY_DIR}/engine/${assimp_DIR}/include
        ${freetype_DIR}/include
        ${third_party_dir}/legit-profiler
)

# --- Engine dependencies ---

target_link_libraries(simple_engine PUBLIC
        mmath
        glad
        glfw
        OpenGL::GL
        ImGui
        ImGuizmo
        spdlog
        stb
        Entt
        freetype
        rmlui_core
        rmlui_debugger
        BulletDynamics
        BulletCollision
        LinearMath
        assimp
        OpenAL
        se_lightbake
)

# OpenAL32.dll is loaded the first time audio is used, so programs without sound run without it.
# A program that plays sound calls se_copy_audio_runtime(<target>) to get the DLL beside it.
if (MSVC)
    target_link_options(simple_engine ${SE_DELAYLOAD_SCOPE} "/DELAYLOAD:$<TARGET_FILE_NAME:OpenAL>")
    target_link_libraries(simple_engine PUBLIC delayimp)
endif ()
function(se_copy_audio_runtime target)
    add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:OpenAL> $<TARGET_FILE_DIR:${target}>)
endfunction()

# se_copy_engine_dlls(<target> [<folder>]): the engine's DLL and those it needs, beside the program
# (<folder>: where the program is, if not in its usual place). Does nothing
# when the engine is a static library. Programs of one folder share the copy, so they can build at once.
function(se_copy_engine_dlls target)
    if (NOT SE_ENGINE_SHARED OR NOT WIN32)
        return()
    endif ()
    get_filename_component(folder ${CMAKE_CURRENT_BINARY_DIR} NAME)
    # (Not TARGET_FILE_DIR: the copy would wait for the program, which waits for the copy.)
    get_property(configs GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    set(to ${CMAKE_CURRENT_BINARY_DIR}$<$<BOOL:${configs}>:/$<CONFIG>>)
    if (ARGC GREATER 1)
        set(to ${ARGV1})
    endif ()
    set(copy copy_engine_dlls_${folder})
    if (NOT TARGET ${copy})
        add_custom_target(${copy}
                COMMAND ${CMAKE_COMMAND} -E make_directory ${to}
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    $<TARGET_FILE:simple_engine> $<TARGET_RUNTIME_DLLS:simple_engine> ${to}
                COMMAND_EXPAND_LISTS
                COMMENT "Copying the engine's DLLs to ${folder}")
        add_dependencies(${copy} simple_engine)
    endif ()
    add_dependencies(${target} ${copy})
endfunction()

# se_copy_assets(<target> <folder>...): what the folders hold, in assets/ of the program's binary
# directory (a later folder's files over an earlier one's). Copies only when one of the files changed.
function(se_copy_assets target)
    set(to ${CMAKE_CURRENT_BINARY_DIR}/assets)
    set(files)
    set(copies)
    foreach (from ${ARGN})
        if (NOT IS_DIRECTORY ${from})
            message(WARNING "Assets dir not found: ${from}")
            continue()
        endif ()
        file(GLOB_RECURSE found CONFIGURE_DEPENDS ${from}/*)
        list(APPEND files ${found})
        list(APPEND copies COMMAND ${CMAKE_COMMAND} -E copy_directory ${from} ${to})
    endforeach ()
    # (The names too: a new file may be older than the last copy.)
    set(names ${CMAKE_CURRENT_BINARY_DIR}/${target}_assets.txt)
    string(REPLACE ";" "\n" text "${files}")
    file(GENERATE OUTPUT ${names} CONTENT "${text}\n")
    # (The mark lies in the copy itself: delete the folder and it is copied again.)
    add_custom_command(OUTPUT ${to}/.copied
            ${copies}
            COMMAND ${CMAKE_COMMAND} -E touch ${to}/.copied
            DEPENDS ${files} ${names}
            COMMENT "Copying the assets of ${target}"
            VERBATIM)
    add_custom_target(copy_${target}_assets DEPENDS ${to}/.copied)
    add_dependencies(${target} copy_${target}_assets)
endfunction()

# Compile definitions every user of the engine needs
target_compile_definitions(simple_engine PUBLIC
        GLFW_INCLUDE_NONE
        GLM_ENABLE_EXPERIMENTAL
        BT_THREADSAFE=1
)
target_compile_definitions(simple_engine PRIVATE SE_OPENAL_DLL="$<TARGET_FILE_NAME:OpenAL>")

# Vulkan backend for the GL calls (src/gfx/vkgl, picked at start with SE_GFX=vulkan). Built when the
# Vulkan SDK is found: vulkan-1 and glslang come from it; VMA is the copy RmlUi's backend carries.
set(SE_VULKAN_SDK "$ENV{VULKAN_SDK}" CACHE PATH "Vulkan SDK root (empty: no Vulkan backend)")
# The SDK's glslang/SPIRV-Tools libraries need MSVC 14.44's STL (__std_* helpers); an older toolset
# fails to link them, so it builds GL only. Pick the toolset with -T v143,version=14.44.
if (MSVC AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 19.44)
    message(STATUS "Vulkan backend: off (MSVC ${CMAKE_CXX_COMPILER_VERSION}, the SDK libraries need 19.44+)")
elseif (SE_VULKAN_SDK AND EXISTS "${SE_VULKAN_SDK}/Include/vulkan/vulkan.h")
    message(STATUS "Vulkan backend: SDK at ${SE_VULKAN_SDK}")
    set(_vk "${SE_VULKAN_SDK}/Lib")
    target_compile_definitions(simple_engine PUBLIC SE_HAS_VULKAN=1)
    target_include_directories(simple_engine PRIVATE "${SE_VULKAN_SDK}/Include" ${rmlui_DIR}/Backends)
    target_link_libraries(simple_engine PRIVATE
            "${_vk}/vulkan-1.lib"
            "$<IF:$<CONFIG:Debug>,${_vk}/glslangd.lib,${_vk}/glslang.lib>"
            "$<IF:$<CONFIG:Debug>,${_vk}/SPIRVd.lib,${_vk}/SPIRV.lib>"
            "$<IF:$<CONFIG:Debug>,${_vk}/glslang-default-resource-limitsd.lib,${_vk}/glslang-default-resource-limits.lib>"
            "$<IF:$<CONFIG:Debug>,${_vk}/SPIRV-Tools-optd.lib,${_vk}/SPIRV-Tools-opt.lib>"
            "$<IF:$<CONFIG:Debug>,${_vk}/SPIRV-Toolsd.lib,${_vk}/SPIRV-Tools.lib>")
    # Loaded at the first Vulkan call, so a PC without a Vulkan driver still starts (on OpenGL).
    # 4199: a program that never draws (loco_tests) has no Vulkan import to delay.
    if (MSVC)
        target_link_options(simple_engine ${SE_DELAYLOAD_SCOPE} "/DELAYLOAD:vulkan-1.dll" "/IGNORE:4199")
    endif ()
else ()
    message(STATUS "Vulkan backend: off (no Vulkan SDK)")
endif ()


# ┏━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┓
# ┃            IMGUI CONSUMER CONFIGURATION                 ┃
# ┗━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┛

# ImGui 1.92 ignores IMGUI_IMPL_OPENGL_LOADER_GLAD and loads GL on its own; with the custom loader
# its OpenGL backend calls through glad, so SE_GFX=vulkan reaches it too.
target_compile_definitions(ImGui PUBLIC
        IMGUI_IMPL_OPENGL_LOADER_CUSTOM
)
set_source_files_properties(${third_party_dir}/imgui/backends/imgui_impl_opengl3.cpp TARGET_DIRECTORY ImGui
        PROPERTIES COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/FIglad/glad.h,-includeglad/glad.h>")
target_include_directories(ImGui PUBLIC
        ${glad_DIR}/include
        ${glfw_DIR}/include
)
target_link_libraries(ImGui PUBLIC
        glfw
        glad
)

# ┏━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┓
# ┃            IMGUIZMO CONSUMER CONFIGURATION              ┃
# ┗━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┛
if (NOT SE_ENGINE_SHARED)
target_include_directories(ImGuizmo PUBLIC
        ${imgui_DIR}
        ${glad_DIR}/include
        ${glfw_DIR}/include
)
target_link_libraries(ImGuizmo PUBLIC
        glfw
        glad
        ImGui
        ${OPENGL_LIBRARIES}
        ${CMAKE_DL_LIBS}
)
endif ()

# ┏━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┓
# ┃            IMNODES CONSUMER CONFIGURATION              ┃
# ┗━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┛
target_include_directories(imnodes PUBLIC
        ${imgui_DIR}
        ${glad_DIR}/include
        ${glfw_DIR}/include
)
target_link_libraries(imnodes PUBLIC
        glfw
        glad
        ImGui
        ${OPENGL_LIBRARIES}
        ${CMAKE_DL_LIBS}
)

target_precompile_headers(simple_engine
        PUBLIC
        $<$<COMPILE_LANGUAGE:CXX>:se_pch.h>
)

if (MSVC)
    target_compile_options(simple_engine PUBLIC
            /MP)
    # C4099: a type declared `class` in one header and `struct` in another mangles to two names, and
    # programs that include the headers in another order fail to link.
    target_compile_options(simple_engine PRIVATE /we4099)
endif ()

# The commit goes into BuildName() at every build, not only when CMake runs.
set(_stamp ${CMAKE_CURRENT_BINARY_DIR}/stamp/BuildStamp.h)
add_custom_target(se_build_stamp BYPRODUCTS ${_stamp}
        COMMAND ${CMAKE_COMMAND} -D SOURCE=${CMAKE_SOURCE_DIR} -D OUT=${_stamp} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildStamp.cmake
        COMMENT "" VERBATIM)
add_dependencies(simple_engine se_build_stamp)
target_include_directories(simple_engine PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/stamp)

# se_lod_tool: builds and reports the levels of detail of a model file (tools/lod_tool/main.cpp).
add_executable(se_lod_tool EXCLUDE_FROM_ALL tools/lod_tool/main.cpp)
target_link_libraries(se_lod_tool PRIVATE simple_engine)
target_compile_features(se_lod_tool PRIVATE cxx_std_20)

# What games build against (cmake/MonsterEngine.cmake), one file per configuration.
if (SE_ENGINE_SHARED)
    set(sdk ${CMAKE_BINARY_DIR}/sdk)
    configure_file(cmake/MonsterEngine.cmake ${sdk}/MonsterEngine.cmake COPYONLY)
    set(sdk_libraries "")
    foreach (library simple_engine ImGui glad glfw rmlui_core rmlui_debugger spdlog BulletDynamics BulletCollision LinearMath se_lightbake)
        list(APPEND sdk_libraries "$<TARGET_LINKER_FILE:${library}>")
    endforeach ()
    file(GENERATE OUTPUT ${sdk}/MonsterEngine-$<CONFIG>.cmake CONTENT
"list(APPEND MONSTER_CONFIGS $<CONFIG>)
set(MONSTER_INCLUDES_$<CONFIG> [==[$<TARGET_PROPERTY:simple_engine,INTERFACE_INCLUDE_DIRECTORIES>]==])
set(MONSTER_DEFINITIONS_$<CONFIG> [==[$<TARGET_PROPERTY:simple_engine,INTERFACE_COMPILE_DEFINITIONS>]==])
set(MONSTER_LIBRARIES_$<CONFIG> [==[${sdk_libraries}]==])
")
endif ()
