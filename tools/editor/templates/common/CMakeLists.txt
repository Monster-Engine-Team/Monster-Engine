cmake_minimum_required(VERSION 3.25)
project(@PROJECT@ LANGUAGES CXX)

# The editor compiles this ("Compile game code") and passes MONSTER_ENGINE: the sdk/ folder in the
# build folder of an engine built with SE_ENGINE_SHARED. By hand: cmake -DMONSTER_ENGINE=<that folder>
if (NOT MONSTER_ENGINE)
    message(FATAL_ERROR "Set MONSTER_ENGINE to the sdk folder of the engine's build")
endif ()
include("${MONSTER_ENGINE}/MonsterEngine.cmake")

file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/src/*.h)
monster_game(@PROJECT@ ${SOURCES})
