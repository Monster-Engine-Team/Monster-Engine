cmake_minimum_required(VERSION 3.20)
project(light_score CXX)

# The path traced side of the light score. It needs the light bake alone: configure this folder by itself to
# leave the rest of the engine unbuilt.
if (NOT TARGET se_lightbake)
    set(CMAKE_CXX_STANDARD 23)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../engine/src/lightbake" se_lightbake)
endif ()
add_executable(light_reference src/main.cpp src/Bench.cpp src/Bench.h src/Gltf.cpp src/Gltf.h src/Layers.cpp src/Layers.h
        src/Placed.cpp src/Placed.h)
target_link_libraries(light_reference PRIVATE se_lightbake)
set_target_properties(light_reference PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
