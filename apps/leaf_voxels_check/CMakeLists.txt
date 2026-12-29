cmake_minimum_required(VERSION 3.16)

# leaf_voxels_check <model>: whether the voxels of its crowns cover what their leaves do (no window).
add_executable(leaf_voxels_check src/main.cpp)
target_link_libraries(leaf_voxels_check PRIVATE simple_engine)
set_property(TARGET leaf_voxels_check PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
se_copy_engine_dlls(leaf_voxels_check)
