cmake_minimum_required(VERSION 3.16)

# Global illumination from its smallest case: a closed cube of a few texels, one of which glows.
# Uses the engine's window, compute shaders and ImGui, and none of its global illumination.
add_executable(gi_lab src/main.cpp src/Lab.cpp src/Lab.h src/Shaders.h src/WorldProbes.h src/Occluders.h src/StressScene.h src/StressLighting.h
    src/RoomLayer.cpp src/RoomLayer.h src/RoomLight.cpp src/RoomLight.h src/RoomScene.h src/RoomShaders.h)
target_link_libraries(gi_lab PRIVATE simple_engine ImGui)
set_property(TARGET gi_lab PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
set(COPIES)
foreach (dir shaders config fonts)
    list(APPEND COPIES COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/assets/${dir}" "${CMAKE_CURRENT_BINARY_DIR}/assets/${dir}")
endforeach ()
add_custom_target(copy_gi_lab_assets ${COPIES} COMMENT "Copying assets for the GI lab" VERBATIM)
add_dependencies(gi_lab copy_gi_lab_assets)
se_copy_engine_dlls(gi_lab)
