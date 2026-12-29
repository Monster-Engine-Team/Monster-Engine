cmake_minimum_required(VERSION 3.5)
add_executable(sandbox
        src/AppLayer.cpp
        src/AppLayer.h
        src/ThirdPersonLayer.cpp
        src/ThirdPersonLayer.h
        src/input_sample/InputSampleLayer.h
        src/input_sample/InputSampleLayer.cpp
        src/event_sample/EventSampleLayer.h
        src/event_sample/EventSampleLayer.cpp
        src/event_sample/events/Events.h
        src/physics_sample/PhysicsSampleLayer.h
        src/physics_sample/PhysicsSampleLayer.cpp
        ../SampleUtilities.h
        src/main.cpp)

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set_property(TARGET ImGui PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
set_property(TARGET sandbox PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

target_link_libraries(sandbox PUBLIC simple_engine)

target_compile_definitions(sandbox PUBLIC PROJECT_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

se_copy_assets(sandbox ${CMAKE_SOURCE_DIR}/assets)
