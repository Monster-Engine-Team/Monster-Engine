cmake_minimum_required(VERSION 3.16)

project(map_editor LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

file(GLOB_RECURSE SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.h"
    "${CMAKE_SOURCE_DIR}/tools/shared/viewport/*.cpp"
)

add_executable(map_editor ${SOURCES})

target_include_directories(map_editor PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/tools/shared
)

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set_property(TARGET map_editor PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

target_link_libraries(map_editor PRIVATE
    simple_engine
    ImGui
)
se_copy_engine_dlls(map_editor)

se_copy_assets(map_editor ${CMAKE_SOURCE_DIR}/assets ${CMAKE_CURRENT_SOURCE_DIR}/assets)
