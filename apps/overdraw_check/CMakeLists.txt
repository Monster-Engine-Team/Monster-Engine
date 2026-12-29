cmake_minimum_required(VERSION 3.16)

# The overdraw counts (engine/gfx/Overdraw.h) against scenes whose answer is worked out on the CPU. Exits with 1 when one is off.
add_executable(overdraw_check src/main.cpp)
target_link_libraries(overdraw_check PRIVATE simple_engine)
set(RUN "${CMAKE_CURRENT_BINARY_DIR}/run")
set_target_properties(overdraw_check PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL"
        RUNTIME_OUTPUT_DIRECTORY "$<1:${RUN}>")
se_copy_engine_dlls(overdraw_check ${RUN})
set(COPIES)
foreach (dir shaders config fonts)
    list(APPEND COPIES COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/assets/${dir}" "${RUN}/assets/${dir}")
endforeach ()
add_custom_target(copy_overdraw_check_assets ${COPIES} COMMENT "Copying assets for the overdraw check" VERBATIM)
add_dependencies(overdraw_check copy_overdraw_check_assets)
