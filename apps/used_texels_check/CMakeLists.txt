cmake_minimum_required(VERSION 3.16)

# used_texels_check: whether mip levels of the used texels keep the background out (no window).
add_executable(used_texels_check src/main.cpp)
target_link_libraries(used_texels_check PRIVATE simple_engine)
set_property(TARGET used_texels_check PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
se_copy_engine_dlls(used_texels_check)
