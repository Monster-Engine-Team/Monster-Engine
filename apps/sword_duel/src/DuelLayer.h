#pragma once
/**
 * DuelLayer - Witcher-style sword duel: player versus one swordsman in a ruined arena.
 *
 * Owns the scene and wires the pieces together each frame:
 * input -> enemy brain -> fighters (procedural animation) -> sword contact -> FX, camera
 * shake, hit-stop and slow motion -> HUD.
 */

#include <memory>
#include <vector>

#include "engine/Layer.h"
#include "engine/ecs/Scene.h"
#include "game/CombatCamera.h"
#include "game/Combat.h"
#include "game/EnemyBrain.h"
#include "dev/DevTools.h"
#include "game/Fighter.h"
#include "render/FxSystem.h"
#include "render/MeshBuilder.h"
#include "render/Surfaces.h"
#include "ui/DuelHud.h"
#include "world/Arena.h"

namespace se {
class ImGuiLayer;
}

namespace SwordDuel {

class DuelLayer : public se::Layer {
   public:
    DuelLayer();
    ~DuelLayer() override;

    void OnAttach() override;
    void OnDetach() override;
    void OnUpdate(float ts) override;
    void OnRender() override;
    void OnImGuiRender() override;

   private:
    enum class Match { Intro, Fighting, Won, Lost };

    struct KeyEdges {
        bool prev[512] = {};
        bool mousePrev[3] = {};
    };

    void         SetupLighting();
    void         Restart();
    FighterInput ReadPlayerInput(float dt);
    FighterInput ScriptedInput(float dt);
    void         RunDevHooks(float ts);
    bool         Pressed(int key);
    bool         MousePressed(int button);
    void         HandleEvents(const std::vector<CombatEvent>& events);
    void         Separate();
    void         DrawDebug();
    void         DrawDebugPanel();
    void         DrawHud();

    se::Scope<se::Scene> scene_;
    Surfaces             surfaces_;
    SwordMeshes          swordMeshes_;
    Arena                arena_;
    FxSystem             fx_;
    Fighter              player_;
    Fighter              enemy_;
    EnemyBrain           brain_;
    EnemyBrain           autoBrain_;  // drives the player in autoplay
    DevOptions           dev_;
    CombatCamera         camera_;
    DuelHud              hud_;
    se::Entity           sun_;
    // The engine only runs ImGui in Debug builds; release builds bring their own for the HUD.
    std::unique_ptr<se::ImGuiLayer> ownImGui_;
    Rng                  rng_{7u};

    KeyEdges keys_;
    bool     keyDown_[512] = {};
    bool     mouseDown_[3] = {};
    bool     mouseCaptured_ = true;
    bool     lockOn_        = true;
    bool     showHelp_      = true;
    bool     showDebug_     = false;
    bool     ready_         = false;

    Match match_      = Match::Intro;
    float matchTime_  = 0.0f;
    float hitStop_    = 0.0f;
    float slowMo_     = 0.0f;
    float slowScale_  = 1.0f;
    float timeScale_  = 1.0f;
    float debugTimeScale_ = 1.0f;
    bool  focusEnemy_ = false;
    float realTime_   = 0.0f;
    float scriptTime_ = 0.0f;
    size_t nextCapture_ = 0;
    int    screenshot_  = 0;
    int    frames_      = 0;
};

}  // namespace SwordDuel
