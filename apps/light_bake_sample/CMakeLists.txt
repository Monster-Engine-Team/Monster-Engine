cmake_minimum_required(VERSION 3.16)

# Opens a place whose light is baked (engine/lightbake/BakedScene.h) and flies through it.
add_executable(light_bake_sample
        src/main.cpp
        src/BakedChecks.cpp src/Checks.h src/Rooms.cpp
        src/OffScreen.cpp src/OffScreen.h
        src/Viewer.cpp src/Viewer.h)
target_link_libraries(light_bake_sample PRIVATE simple_engine ImGui)

# The exe, its assets and the .bake files it finds on its own share one folder, whatever the configuration.
set(RUN "${CMAKE_CURRENT_BINARY_DIR}/run")
set_target_properties(light_bake_sample PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL"
        RUNTIME_OUTPUT_DIRECTORY "$<1:${RUN}>")
se_copy_engine_dlls(light_bake_sample ${RUN})

set(COPIES)
foreach (dir shaders config fonts)
    list(APPEND COPIES COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/assets/${dir}" "${RUN}/assets/${dir}")
endforeach ()
add_custom_target(copy_light_bake_sample_assets
        ${COPIES}
        COMMENT "Copying assets for the light bake sample"
        VERBATIM)
add_dependencies(light_bake_sample copy_light_bake_sample_assets)
