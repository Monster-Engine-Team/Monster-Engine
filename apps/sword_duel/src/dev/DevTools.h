#pragma once
/**
 * DevTools - Hooks for testing the duel without a human at the keyboard.
 *
 * Environment variables (all optional):
 *   SWORD_DUEL_AUTOPLAY=1          the player is driven by a second AI brain
 *   SWORD_DUEL_SCRIPT=1            the player runs a fixed move showcase, the enemy only guards
 *   SWORD_DUEL_CAPTURE=<dir>       save PNG screenshots into <dir>
 *   SWORD_DUEL_CAPTURE_TIMES=a,b   seconds (real time) at which to capture
 *   SWORD_DUEL_QUIT_AT=<s>         close the game after <s> seconds
 *   SWORD_DUEL_TIMESCALE=<k>       global time multiplier (slow motion for inspection)
 *   SWORD_DUEL_CAMERA=side|front|back   fixed inspection camera around the player
 *   SWORD_DUEL_ENEMY_HP=<hp>       override the opponent's health (quick kill tests)
 * F12 always saves a screenshot next to the executable's working directory.
 */

#include <string>
#include <vector>

namespace SwordDuel {

struct DevOptions {
    bool               autoplay  = false;
    bool               script    = false;
    std::string        captureDir;
    std::vector<float> captureTimes;
    float              quitAt    = -1.0f;
    float              timeScale = 1.0f;
    std::string        camera;
    float              enemyHealth = -1.0f;

    static DevOptions FromEnvironment();
};

// Prints a symbolised stack trace to stderr if the game crashes.
void InstallCrashHandler();

// Reads the front buffer (the last presented frame, HUD included) and writes it as PNG.
bool SaveFrontBufferPng(const std::string& path, int width, int height);

}  // namespace SwordDuel
