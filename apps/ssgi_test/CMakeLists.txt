cmake_minimum_required(VERSION 3.5)

set(SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
file(GLOB_RECURSE SOURCES
        "${SRC_DIR}/src/*.cpp"
)

add_executable(ssgi_test
        ${SOURCES})

target_include_directories(ssgi_test PUBLIC
        ${SRC_DIR}/src
)

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set_property(TARGET ImGui PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
set_property(TARGET ssgi_test PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

target_link_libraries(ssgi_test
        simple_engine
        ImGui
)
se_copy_engine_dlls(ssgi_test)

se_copy_assets(ssgi_test ${CMAKE_SOURCE_DIR}/assets)
