// The game's own components. "Compile game code" in the editor compiles this folder and loads it.
#include "Crowd.h"
#include "engine/core/GameModule.h"

SE_GAME_MODULE(registry) {
    registry.Register<Crowd>("Crowd")
        .Field("model", &Crowd::model)
        .File(".glb .gltf .fbx")
        .Field("count", &Crowd::count)
        .Range(1, 2000)
        .Field("perRow", &Crowd::perRow)
        .Range(1, 100)
        .Field("gap", &Crowd::gap)
        .Range(0.5, 10);
}
