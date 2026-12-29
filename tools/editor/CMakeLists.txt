cmake_minimum_required(VERSION 3.16)

project(monster_editor LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(SHARED_DIR ${CMAKE_SOURCE_DIR}/tools/shared)

file(GLOB_RECURSE EDITOR_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/src/*.h)
file(GLOB SHARED_SOURCES CONFIGURE_DEPENDS ${SHARED_DIR}/*.cpp ${SHARED_DIR}/ui/*.cpp ${SHARED_DIR}/viewport/*.cpp)

add_executable(monster_editor ${EDITOR_SOURCES} ${SHARED_SOURCES})
target_include_directories(monster_editor PRIVATE src ${SHARED_DIR})
target_link_libraries(monster_editor PRIVATE simple_engine ImGui imnodes)

file(GLOB HUB_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/hub/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/hub/*.h)
file(GLOB HUB_SHARED_SOURCES CONFIGURE_DEPENDS ${SHARED_DIR}/*.cpp ${SHARED_DIR}/ui/*.cpp)
add_executable(monster_hub ${HUB_SOURCES} ${HUB_SHARED_SOURCES})
target_include_directories(monster_hub PRIVATE hub ${SHARED_DIR})
target_link_libraries(monster_hub PRIVATE simple_engine ImGui)

# How to build a project's own code: as this engine was built.
target_compile_definitions(monster_editor PRIVATE
        MST_CONFIG="$<CONFIG>"
        MST_CMAKE="${CMAKE_COMMAND}"
        MST_GENERATOR="${CMAKE_GENERATOR}"
        MST_PLATFORM="${CMAKE_GENERATOR_PLATFORM}"
        MST_TOOLSET="${CMAKE_GENERATOR_TOOLSET}"
        MST_SDK="${CMAKE_BINARY_DIR}/sdk")

# The DLLs that a built game needs from the engine (src/GameBuild.cpp).
if (SE_ENGINE_SHARED AND WIN32)
    set(engine_dlls $<TARGET_FILE_NAME:simple_engine> $<PATH:GET_FILENAME,$<TARGET_RUNTIME_DLLS:simple_engine>>)
    target_compile_definitions(monster_editor PRIVATE "MST_ENGINE_DLLS=\"$<JOIN:${engine_dlls},|>\"")
endif ()

# The MCP server: a program of its own, without the engine's library.
file(GLOB MCP_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/mcp/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/mcp/*.h)
add_executable(monster_mcp ${MCP_SOURCES} ${SHARED_DIR}/Pipe.cpp ${SHARED_DIR}/Platform.cpp ${SHARED_DIR}/ProjectList.cpp)
target_include_directories(monster_mcp PRIVATE mcp ${SHARED_DIR} ${CMAKE_SOURCE_DIR}/engine/include
        ${CMAKE_SOURCE_DIR}/engine/third_party/assimp/contrib/rapidjson/include)
if (MSVC)
    set_property(TARGET monster_mcp PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
    target_compile_options(monster_mcp PRIVATE /utf-8 /EHsc)
endif ()
if (WIN32)
    target_link_libraries(monster_mcp PRIVATE shell32 ole32 advapi32)
endif ()
add_dependencies(monster_editor monster_mcp)

# What a built game runs on: the editor copies it under the game's name (src/GameBuild.h).
file(GLOB PLAYER_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/player/*.cpp)
add_executable(monster_player WIN32 ${PLAYER_SOURCES} ${SHARED_DIR}/Platform.cpp ${SHARED_DIR}/BuiltGame.cpp ${SHARED_DIR}/Picture.cpp)
target_include_directories(monster_player PRIVATE ${SHARED_DIR})
target_link_libraries(monster_player PRIVATE simple_engine)
if (MSVC)
    target_link_options(monster_player PRIVATE /ENTRY:mainCRTStartup)
    # The C++ runtime, for a computer without it. In a folder apart: the editor uses the system's.
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
    include(InstallRequiredSystemLibraries)
    if (CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
        add_custom_command(TARGET monster_player POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:monster_player>/runtime
                COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS}
                    $<TARGET_FILE_DIR:monster_player>/runtime
                VERBATIM)
    else ()
        message(WARNING "The C++ runtime's DLLs were not found: the editor will not build games")
    endif ()
endif ()
add_dependencies(monster_editor monster_player)

# Text is UTF-8 in the system's calls: without it a folder with an accent in its name is not found.
if (MSVC)
    foreach (target monster_editor monster_hub monster_mcp monster_player)
        target_sources(${target} PRIVATE utf8.manifest)
    endforeach ()
endif ()

foreach (target monster_editor monster_hub monster_player)
    target_include_directories(${target} PRIVATE ${CMAKE_SOURCE_DIR}/engine/third_party/glfw/deps)  # stb_image_write.h
    target_compile_definitions(${target} PRIVATE MST_ENGINE_SOURCE="${CMAKE_SOURCE_DIR}")
    if (MSVC)
        set_property(TARGET ${target} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
        target_compile_options(${target} PRIVATE /utf-8)
    endif ()
    if (WIN32)
        target_sources(${target} PRIVATE monster.rc)
        target_link_libraries(${target} PRIVATE shell32 ole32 advapi32)
    endif ()
    se_copy_engine_dlls(${target})
endforeach ()

# The engine's assets, the templates and the guide beside the programs.
file(GLOB_RECURSE ENGINE_SHADERS CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/assets/shaders/*)
add_custom_target(copy_editor_assets ALL DEPENDS ${ENGINE_SHADERS}
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/assets/shaders ${CMAKE_CURRENT_BINARY_DIR}/assets/shaders
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/assets/fonts ${CMAKE_CURRENT_BINARY_DIR}/assets/fonts
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/assets/config ${CMAKE_CURRENT_BINARY_DIR}/assets/config
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/assets/models/bodykun ${CMAKE_CURRENT_BINARY_DIR}/assets/models/bodykun
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/templates ${CMAKE_CURRENT_BINARY_DIR}/templates
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/guide ${CMAKE_CURRENT_BINARY_DIR}/guide
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/logo.png ${CMAKE_CURRENT_BINARY_DIR}/logo.png
        VERBATIM)
add_dependencies(monster_editor copy_editor_assets)
add_dependencies(monster_hub copy_editor_assets)
