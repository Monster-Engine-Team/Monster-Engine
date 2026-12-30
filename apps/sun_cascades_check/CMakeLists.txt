cmake_minimum_required(VERSION 3.16)

# sun_cascades_check: whether each map of the sun holds what it is for (no window).
add_executable(sun_cascades_check src/main.cpp)
target_link_libraries(sun_cascades_check PRIVATE simple_engine)
set_property(TARGET sun_cascades_check PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
se_copy_engine_dlls(sun_cascades_check)
