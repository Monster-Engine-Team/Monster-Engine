cmake_minimum_required(VERSION 3.5)

add_executable(animation_test
        src/main.cpp
        src/layers/AnimationTestLayer.h
        src/layers/AnimationTestLayer.cpp
        src/components/AdvancedCharacterAnimator.h
        src/components/AdvancedCharacterAnimator.cpp
)

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set_property(TARGET animation_test PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

target_link_libraries(animation_test PUBLIC simple_engine)
se_copy_engine_dlls(animation_test)

target_compile_definitions(animation_test PUBLIC PROJECT_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

se_copy_assets(animation_test ${CMAKE_SOURCE_DIR}/assets)
