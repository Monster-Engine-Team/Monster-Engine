cmake_minimum_required(VERSION 3.16)

# bone_matrices_check: the skeleton's matrices are what the products of glm give, bone by bone (no window).
add_executable(bone_matrices_check src/main.cpp)
target_link_libraries(bone_matrices_check PRIVATE simple_engine)
set_property(TARGET bone_matrices_check PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
se_copy_engine_dlls(bone_matrices_check)
