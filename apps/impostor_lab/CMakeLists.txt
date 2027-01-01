cmake_minimum_required(VERSION 3.16)

# A tree in the middle, the cameras of an octahedral impostor all round it, and the atlas they fill.
# The sky, the camera that flies and the window's capture are the cluster samples'.
set(SAMPLES "${CMAKE_SOURCE_DIR}/apps/cluster_samples/src")
add_executable(impostor_lab src/main.cpp src/AtlasBaker.cpp
    src/CardStrips.cpp
    src/ImpostorCard.cpp src/AtlasBaker.h src/TreeModel.cpp src/TreeModel.h src/ViewGrid.cpp src/ViewGrid.h
    "${SAMPLES}/SampleBase.cpp" "${SAMPLES}/SampleBase.h")
target_include_directories(impostor_lab PRIVATE "${SAMPLES}" "${CMAKE_SOURCE_DIR}/engine/third_party/glfw/deps")
target_link_libraries(impostor_lab PRIVATE simple_engine ImGui)
set_property(TARGET impostor_lab PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
set(COPIES)
foreach (dir shaders config fonts)
    list(APPEND COPIES COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/assets/${dir}" "${CMAKE_CURRENT_BINARY_DIR}/assets/${dir}")
endforeach ()
add_custom_target(copy_impostor_lab_assets ${COPIES} COMMENT "Copying assets for the impostor lab" VERBATIM)
add_dependencies(impostor_lab copy_impostor_lab_assets)
se_copy_engine_dlls(impostor_lab)
