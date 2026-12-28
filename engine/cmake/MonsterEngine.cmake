# What a game's own CMakeLists.txt includes to build its code against the engine:
#
#   include("${MONSTER_ENGINE}/MonsterEngine.cmake")
#   monster_game(MyGame ${SOURCES})
#
# MONSTER_ENGINE is the sdk/ folder in the build folder of an engine built with SE_ENGINE_SHARED.
# The editor passes it when it builds the game code. Beside this file are MonsterEngine-<config>.cmake,
# written by engine/CMakeLists.txt: where the engine's headers and libraries are.
set(MONSTER_SDK_DIR ${CMAKE_CURRENT_LIST_DIR})
file(GLOB _monster_configs ${MONSTER_SDK_DIR}/MonsterEngine-*.cmake)
foreach (_file ${_monster_configs})
    include(${_file})
endforeach ()
# (An installed engine names its files from here: scripts/make_installer.ps1.)
foreach (_config ${MONSTER_CONFIGS})
    foreach (_list INCLUDES LIBRARIES)
        string(REPLACE "@SDK@" "${MONSTER_SDK_DIR}" MONSTER_${_list}_${_config} "${MONSTER_${_list}_${_config}}")
    endforeach ()
endforeach ()

# monster_game(<name> <sources>...): the game code as a DLL, in bin/<config>/<name>.dll of the build folder.
function(monster_game name)
    add_library(${name} SHARED ${ARGN})
    target_compile_features(${name} PRIVATE cxx_std_23)
    foreach (config ${MONSTER_CONFIGS})
        target_include_directories(${name} PRIVATE "$<$<CONFIG:${config}>:${MONSTER_INCLUDES_${config}}>")
        target_compile_definitions(${name} PRIVATE "$<$<CONFIG:${config}>:${MONSTER_DEFINITIONS_${config}}>")
        target_link_libraries(${name} PRIVATE "$<$<CONFIG:${config}>:${MONSTER_LIBRARIES_${config}}>")
    endforeach ()
    target_precompile_headers(${name} PRIVATE <engine/game_pch.h>)
    if (MSVC)
        set_property(TARGET ${name} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
        target_compile_options(${name} PRIVATE /MP /utf-8)
        # Bullet and the other static libraries were built with their .pdb elsewhere.
        target_link_options(${name} PRIVATE /IGNORE:4099 /IGNORE:4217 /IGNORE:4286)
    endif ()
    foreach (kind RUNTIME LIBRARY)
        set_property(TARGET ${name} PROPERTY ${kind}_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin/$<CONFIG>)
    endforeach ()
    set_target_properties(${name} PROPERTIES PREFIX "" DEBUG_POSTFIX "")
endfunction()
