cmake_minimum_required(VERSION 3.16)
project(SimpleEngineProject LANGUAGES CXX C)


set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# RelWithDebInfo is what games are handed out with. CMake links it incrementally, which keeps all the
# code that nobody calls; linked as Release is, the engine's DLL is a third smaller.
if (MSVC)
    foreach (kind EXE SHARED)
        string(REGEX REPLACE "/INCREMENTAL(:[A-Za-z]+)?" "" CMAKE_${kind}_LINKER_FLAGS_RELWITHDEBINFO
                "${CMAKE_${kind}_LINKER_FLAGS_RELWITHDEBINFO}")
        string(APPEND CMAKE_${kind}_LINKER_FLAGS_RELWITHDEBINFO " /INCREMENTAL:NO /OPT:REF /OPT:ICF")
    endforeach ()
endif ()

add_subdirectory(libs/mmath)
add_subdirectory(engine)
#add_subdirectory(apps/sandbox)
add_subdirectory(apps/third_person_game)
add_subdirectory(apps/ssgi_test)
add_subdirectory(apps/animation_test)
add_subdirectory(apps/cluster_samples)
add_subdirectory(apps/impostor_lab)
add_subdirectory(apps/leaf_voxels_check)
add_subdirectory(apps/plant_bones_check)
add_subdirectory(apps/still_meshes_check)
add_subdirectory(apps/bone_matrices_check)
add_subdirectory(apps/light_cells_check)
add_subdirectory(apps/sun_cascades_check)
add_subdirectory(apps/used_texels_check)
add_subdirectory(apps/gi_lab)
add_subdirectory(apps/light_bake_sample)
add_subdirectory(apps/overdraw_check)
add_subdirectory(apps/scene_ui_check)
add_subdirectory(tools/editor)
add_subdirectory(tools/map_editor)
add_subdirectory(tools/ui_editor)

set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        PROPERTY VS_STARTUP_PROJECT monster_editor)
