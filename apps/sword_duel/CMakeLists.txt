cmake_minimum_required(VERSION 3.5)

file(GLOB_RECURSE SWORD_DUEL_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.h"
)

add_executable(sword_duel ${SWORD_DUEL_SOURCES})

target_include_directories(sword_duel PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

set_property(TARGET sword_duel PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

target_link_libraries(sword_duel PUBLIC simple_engine)

target_compile_definitions(sword_duel PUBLIC PROJECT_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

if (MSVC)
    # HUD strings are UTF-8 (Portuguese accents).
    target_compile_options(sword_duel PRIVATE /utf-8)
endif ()

set(ASSETS_SOURCE_DIR "${CMAKE_SOURCE_DIR}/assets")

if (EXISTS "${ASSETS_SOURCE_DIR}")
    file(GLOB_RECURSE SHADER_FILES
            "${ASSETS_SOURCE_DIR}/shaders/*.vert"
            "${ASSETS_SOURCE_DIR}/shaders/*.frag"
    )

    add_custom_target(copy_assets_sword_duel ALL DEPENDS ${SHADER_FILES})

    add_custom_command(
            TARGET copy_assets_sword_duel
            COMMAND ${CMAKE_COMMAND} -E echo "Copying assets for sword_duel..."
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/assets"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${ASSETS_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/assets"
            COMMENT "Copying assets directory for sword_duel"
            VERBATIM
    )

    add_dependencies(sword_duel copy_assets_sword_duel)
    set_property(TARGET sword_duel PROPERTY VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
else ()
    message(WARNING "Assets dir not found: ${ASSETS_SOURCE_DIR}")
endif ()
