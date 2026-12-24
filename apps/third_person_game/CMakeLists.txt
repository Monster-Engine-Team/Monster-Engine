cmake_minimum_required(VERSION 3.5)

set(SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
file(GLOB_RECURSE SOURCES
        "${SRC_DIR}/*.cpp"
)


add_executable(third_person_game
        ${SOURCES})

target_include_directories(third_person_game PUBLIC

)

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set_property(TARGET ImGui PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
set_property(TARGET third_person_game PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

target_link_libraries(third_person_game
        simple_engine
        ImGui
)
se_copy_engine_dlls(third_person_game)

se_copy_assets(third_person_game ${CMAKE_SOURCE_DIR}/assets)
