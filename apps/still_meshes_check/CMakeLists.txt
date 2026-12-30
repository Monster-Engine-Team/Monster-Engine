cmake_minimum_required(VERSION 3.16)

# still_meshes_check: which copies of a mesh the voxels are given as still, and which the rays as boxes (no window).
add_executable(still_meshes_check src/main.cpp)
target_link_libraries(still_meshes_check PRIVATE simple_engine)
set_property(TARGET still_meshes_check PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
se_copy_engine_dlls(still_meshes_check)
