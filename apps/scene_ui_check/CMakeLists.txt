cmake_minimum_required(VERSION 3.16)

# The kept interface (engine/ui/scene/SceneUI.h) against one laid out and drawn from nothing, after each of many changes. Exits with 1
# when a picture differs.
add_executable(scene_ui_check src/main.cpp)
target_link_libraries(scene_ui_check PRIVATE simple_engine)
set(RUN "${CMAKE_CURRENT_BINARY_DIR}/run")
set_target_properties(scene_ui_check PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL"
        RUNTIME_OUTPUT_DIRECTORY "$<1:${RUN}>")
se_copy_engine_dlls(scene_ui_check ${RUN})
set(COPIES)
foreach (dir shaders config fonts)
    list(APPEND COPIES COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/assets/${dir}" "${RUN}/assets/${dir}")
endforeach ()
add_custom_target(copy_scene_ui_check_assets ${COPIES} COMMENT "Copying assets for the interface check" VERBATIM)
add_dependencies(scene_ui_check copy_scene_ui_check_assets)
