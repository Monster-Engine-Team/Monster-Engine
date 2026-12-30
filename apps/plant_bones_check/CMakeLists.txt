cmake_minimum_required(VERSION 3.16)

# plant_bones_check <model>: the bones found in its branches (no window).
add_executable(plant_bones_check src/main.cpp)
target_link_libraries(plant_bones_check PRIVATE simple_engine)
set_property(TARGET plant_bones_check PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
se_copy_engine_dlls(plant_bones_check)
