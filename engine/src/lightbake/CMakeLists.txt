# se_lightbake: the light bake (include/engine/lightbake). A library of its own, so that a program can
# use it with add_subdirectory and not build the engine. Without the Vulkan SDK it still builds: baking
# then answers false, and reading a BakedScene works.
get_filename_component(engine_dir "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
if (NOT TARGET mmath)
    add_subdirectory("${engine_dir}/../libs/mmath" "${CMAKE_CURRENT_BINARY_DIR}/mmath")
endif ()

file(GLOB sources CONFIGURE_DEPENDS *.cpp "${engine_dir}/include/engine/lightbake/*.h")
set(gpu_sources Gpu.cpp Solve.cpp Tracer.cpp)
list(TRANSFORM gpu_sources PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")

set(SE_VULKAN_SDK "$ENV{VULKAN_SDK}" CACHE PATH "Vulkan SDK root (empty: no Vulkan backend)")
if (SE_VULKAN_SDK AND EXISTS "${SE_VULKAN_SDK}/Include/vulkan/vulkan.h")
    set(vulkan ON)
    list(REMOVE_ITEM sources "${CMAKE_CURRENT_SOURCE_DIR}/NoVulkan.cpp")
else ()
    set(vulkan OFF)
    list(REMOVE_ITEM sources ${gpu_sources})
endif ()
message(STATUS "Light bake: Vulkan ${vulkan}")

add_library(se_xatlas STATIC "${engine_dir}/third_party/xatlas/xatlas.cpp")
target_include_directories(se_xatlas SYSTEM PUBLIC "${engine_dir}/third_party")
target_compile_options(se_xatlas PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/w,-w>)

add_library(se_lightbake STATIC ${sources})
target_link_libraries(se_lightbake PUBLIC mmath PRIVATE se_xatlas)
target_include_directories(se_lightbake PUBLIC "${engine_dir}/include" PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(se_lightbake PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
set_target_properties(se_lightbake PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
if (MSVC)
    target_compile_options(se_lightbake PRIVATE /W4 /permissive- /MP)
endif ()
# Bvh.cpp walks its tree four boxes at a time.
target_compile_options(se_lightbake PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/arch:AVX2,-mavx2;-mfma>)

if (vulkan)
    target_include_directories(se_lightbake PRIVATE "${SE_VULKAN_SDK}/Include")
    target_link_libraries(se_lightbake PUBLIC "${SE_VULKAN_SDK}/Lib/vulkan-1.lib")
    # Loaded at the first bake: a PC without a Vulkan driver starts too. 4199: a program that never bakes.
    if (MSVC)
        target_link_libraries(se_lightbake PUBLIC delayimp)
        target_link_options(se_lightbake INTERFACE "/DELAYLOAD:vulkan-1.dll" "/IGNORE:4199")
    endif ()
    # Each shaders/<name>.comp becomes the array <name>_spv in spv/<name>.h.
    file(GLOB shaders CONFIGURE_DEPENDS shaders/*.comp)
    file(GLOB shared CONFIGURE_DEPENDS shaders/*.glsl shaders/*.h)
    foreach (shader ${shaders})
        get_filename_component(name ${shader} NAME_WE)
        set(header "${CMAKE_CURRENT_BINARY_DIR}/spv/${name}.h")
        add_custom_command(OUTPUT ${header}
                COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/spv"
                COMMAND "${SE_VULKAN_SDK}/Bin/glslangValidator" --quiet --target-env vulkan1.3 --vn ${name}_spv -o ${header} ${shader}
                DEPENDS ${shader} ${shared}
                COMMENT "glslang ${name}")
        target_sources(se_lightbake PRIVATE ${header})
    endforeach ()
    target_include_directories(se_lightbake PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
endif ()
