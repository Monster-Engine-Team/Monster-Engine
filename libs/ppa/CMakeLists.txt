cmake_minimum_required(VERSION 3.16)
if(POLICY CMP0141)
    cmake_policy(SET CMP0141 NEW)
    set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug,RelWithDebInfo>:Embedded>")
endif()
project(ProceduralPhysicsAnim VERSION 1.0.0 LANGUAGES CXX)

option(PPA_BUILD_TESTS "Build unit and integration verification tests" ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(procedural_physics_anim STATIC
    src/MathTypes.cpp
    src/RigDefinition.cpp
    src/EffectorDrive.cpp
    src/InverseKinematics.cpp
    src/LimbArbitrator.cpp
    src/DynamicBalancer.cpp
    src/BehaviorTasks.cpp
    src/DefensiveBehaviors.cpp
    src/StandaloneTestSolver.cpp
)

target_include_directories(procedural_physics_anim
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(MSVC)
    target_compile_options(procedural_physics_anim PRIVATE /W4 /permissive- /EHsc)
    target_compile_definitions(procedural_physics_anim PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
else()
    target_compile_options(procedural_physics_anim PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(PPA_BUILD_TESTS)
    enable_testing()

    add_executable(test_core_behaviors tests/test_core_behaviors.cpp)
    target_link_libraries(test_core_behaviors PRIVATE procedural_physics_anim)
    if(MSVC)
        target_compile_options(test_core_behaviors PRIVATE /W4 /permissive- /EHsc)
        target_compile_definitions(test_core_behaviors PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
    endif()
    add_test(NAME core_behaviors COMMAND test_core_behaviors)

    add_executable(test_bullet_adapter_compile tests/test_bullet_adapter_compile.cpp)
    target_link_libraries(test_bullet_adapter_compile PRIVATE procedural_physics_anim)
    if(MSVC)
        target_compile_options(test_bullet_adapter_compile PRIVATE /W4 /permissive- /EHsc)
        target_compile_definitions(test_bullet_adapter_compile PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
    endif()
    add_test(NAME bullet_adapter_compile COMMAND test_bullet_adapter_compile)
endif()
