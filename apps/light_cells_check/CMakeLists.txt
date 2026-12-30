cmake_minimum_required(VERSION 3.16)

# light_cells_check: which lamps each cell of the view is given, against going through every cell and lamp (no window).
add_executable(light_cells_check src/main.cpp)
target_link_libraries(light_cells_check PRIVATE simple_engine)
set_property(TARGET light_cells_check PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
se_copy_engine_dlls(light_cells_check)
