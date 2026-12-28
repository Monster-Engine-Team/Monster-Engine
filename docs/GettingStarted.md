# Getting Started

This page builds the engine. To make a game in the editor, open *Getting started* in the hub, or press F1 in the [editor](Editor.md). With pictures: [Your first game](FirstGame.md).

## Need

- Windows 10/11, Visual Studio 2022 (C++ workload), CMake 3.16+.
- Vulkan SDK 1.4 with `VULKAN_SDK` set: optional. Without it the engine builds OpenGL only.
- Vulkan also needs MSVC 14.44 or newer. Older toolset: OpenGL only (CMake says so).

## Build

```powershell
git clone git@github.com:Monster-Engine-Team/Monster-Engine.git
cd Monster-Engine
git checkout dev
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -T v143,version=14.44
cmake --build build --config RelWithDebInfo --target third_person_game
```

`-T v143,version=14.44` picks the toolset Vulkan needs. Drop it for an OpenGL-only build.

Other targets: `animation_test`, `ssgi_test`, `crowd_sample`, `sponza_sample`, `monster_hub`, `monster_editor`, `map_editor`, `ui_editor`, `se_lod_tool`.

Ninja comes with Visual Studio and is faster for small changes (one game file: 3 s instead of 9). It needs the compiler in the environment, so use `cmd`:

```bat
call "%ProgramFiles%\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat" -vcvars_ver=14.44
cmake -S . -B build/ninja -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build/ninja --target third_person_game
```

The folder after `2022` is your edition: `Community`, `Professional` or `Enterprise`.

## Engine as a DLL

The engine is a static library. To build it as a DLL, so a program and the DLLs it loads share one engine, use a build folder of its own:

```powershell
cmake -S . -B build/dll -G "Visual Studio 17 2022" -A x64 -T v143,version=14.44 -DSE_ENGINE_SHARED=ON
cmake --build build/dll --config RelWithDebInfo --target third_person_game
```

- Each program's `CMakeLists.txt` calls `se_copy_engine_dlls(<target>)`: it puts the DLLs beside the program, and does nothing in a static build.
- Shared state goes in a `.cpp`. A static in a header gets one copy per module. Data that inline code in a header reads is marked `SE_API` (`engine/core/Api.h`).

## Run

Each app copies `assets/` next to its project at build time. Run from there:

```powershell
cd build\apps\third_person_game
.\RelWithDebInfo\third_person_game.exe
```

Wrong folder = no shaders = blank window. `SE_GFX=gl` forces OpenGL.

## First app

`apps/hello/CMakeLists.txt`:

```cmake
add_executable(hello src/main.cpp)
target_link_libraries(hello PUBLIC simple_engine)
set_property(TARGET hello PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
se_copy_engine_dlls(hello)
se_copy_assets(hello ${CMAKE_SOURCE_DIR}/assets)
```

Add `add_subdirectory(apps/hello)` to the root `CMakeLists.txt`.

`apps/hello/src/main.cpp`: one cube, one sun, one camera.

```cpp
#include "engine/Application.h"
#include "engine/Camera.h"
#include "engine/ecs/Scene.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/resources/MaterialManager.h"
#include "engine/resources/MeshManager.h"

using namespace se;

class HelloLayer : public Layer {
public:
    HelloLayer() : Layer("Hello") {}

    void OnAttach() override {
        scene_ = CreateScope<Scene>("Hello");
        Application::Get().SetActiveScene(scene_.get());
        scene_->SetActiveCamera(&camera_);

        cube_ = scene_->CreateEntity("Cube");
        cube_.AddComponent<MeshRenderComponent>(MeshManager::GetPrimitive(PrimitiveMeshType::Cube),
                                                MaterialManager::GetDefaultMaterial());

        Entity sun = scene_->CreateEntity("Sun");
        sun.GetComponent<TransformComponent>().SetRotation({50.0f, 30.0f, 0.0f});  // light points along -forward
        sun.AddComponent<DirectionalLightComponent>().Intensity = 2.0f;
    }

    void OnUpdate(float dt) override {
        angle_ += 45.0f * dt;  // degrees per second
        cube_.GetComponent<TransformComponent>().SetRotation({0.0f, angle_, 0.0f});
        scene_->OnUpdate(dt);
    }

    void OnRender() override { scene_->OnRender(); }

private:
    Scope<Scene> scene_;
    Entity       cube_;
    float        angle_ = 0.0f;
    Camera       camera_{{0.0f, 1.5f, 5.0f}};  // looks down -Z
};

int main() {
    ApplicationSpecification spec;
    spec.Name        = "Hello";
    spec.WindowWidth = 1280, spec.WindowHeight = 720;
    Application app(spec);
    app.PushLayer<HelloLayer>();
    return app.Run();
}
```

Next: [Architecture](Architecture.md), [Scene and entities](ecs/Scene.md).
