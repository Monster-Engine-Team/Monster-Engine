// The game's own components. "Compile game code" in the editor compiles this folder and loads it.
#include "Player.h"
#include "engine/core/GameModule.h"

SE_GAME_MODULE(registry) {
    registry.Register<Player>("Player")
        .Field("walkSpeed", &Player::walkSpeed)
        .Range(0, 20)
        .Field("runSpeed", &Player::runSpeed)
        .Range(0, 20);
}
