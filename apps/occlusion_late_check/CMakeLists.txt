cmake_minimum_required(VERSION 3.16)

# occlusion_late_check: the occlusion culler reads its queries' answers late and never waits for one (no window).
add_executable(occlusion_late_check src/main.cpp)
target_link_libraries(occlusion_late_check PRIVATE simple_engine)
set_property(TARGET occlusion_late_check PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
se_copy_engine_dlls(occlusion_late_check)
