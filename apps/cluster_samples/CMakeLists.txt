cmake_minimum_required(VERSION 3.16)

# Two samples of cluster geometry that share a run folder (this one's binary directory):
#   crowd_sample:  hundreds of animated figures as skinned clusters
#   sponza_sample: a field of Sponza copies as static clusters
foreach (sample crowd_sample sponza_sample)
    add_executable(${sample} src/${sample}.cpp src/SampleBase.cpp src/SampleBase.h)
    target_link_libraries(${sample} PRIVATE simple_engine ImGui)
    set_property(TARGET ${sample} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
    add_dependencies(${sample} copy_cluster_samples_assets)
    se_copy_engine_dlls(${sample})
endforeach ()

# Only what the two read: the whole of assets/ is several hundred MB.
set(FROM "${CMAKE_SOURCE_DIR}/assets")
set(TO "${CMAKE_CURRENT_BINARY_DIR}/assets")
set(COPIES)
foreach (dir shaders config fonts models/bodykun)
    list(APPEND COPIES COMMAND ${CMAKE_COMMAND} -E copy_directory "${FROM}/${dir}" "${TO}/${dir}")
endforeach ()
if (EXISTS "${FROM}/models/sponza/glTF/Sponza.gltf")
    list(APPEND COPIES COMMAND ${CMAKE_COMMAND} -E copy_directory "${FROM}/models/sponza" "${TO}/models/sponza")
endif ()
add_custom_target(copy_cluster_samples_assets
        ${COPIES}
        COMMENT "Copying assets for the cluster samples"
        VERBATIM)
