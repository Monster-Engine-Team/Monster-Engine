#include "DuelLayer.h"

#include <cstdio>
#include <filesystem>

#include <imgui.h>

#include "engine/Application.h"
#include "engine/ImGuiLayer.h"
#include "engine/Log.h"
#include "engine/Renderer.h"
#include "engine/animation/SkinnedModel.h"
#include "engine/animation/SkinnedModelManager.h"
#include "engine/debug/DebugRenderer.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/input/GamepadManager.h"
#include "engine/input/InputManager.h"
#include "engine/input/MouseCodes.h"
#include "engine/perf/PerfOverlay.h"
#include "engine/renderer/IBLProcessor.h"
#include "engine/renderer/SceneRenderer.h"

namespace SwordDuel {

namespace {

constexpr const char* kCharacterModel = "assets/models/characters/ue_mannequin.FBX";
constexpr const char* kSkyHdr         = "assets/textures/ibl/lilienstein_4k.hdr";

const int kTrackedKeys[] = {se::Key::W,           se::Key::A,     se::Key::S,  se::Key::D,  se::Key::Space,
                            se::Key::LeftAlt,     se::Key::LeftControl, se::Key::LeftShift, se::Key::Z,
                            se::Key::R,           se::Key::H,     se::Key::Escape, se::Key::Tab, se::Key::F1,
                            se::Key::F3,          se::Key::F12};

const glm::vec3 kGold{0.98f, 0.82f, 0.45f};
const glm::vec3 kBlood{0.85f, 0.12f, 0.08f};

}  // namespace

DuelLayer::DuelLayer() : se::Layer("DuelLayer") {}

DuelLayer::~DuelLayer() = default;

void DuelLayer::OnAttach() {
    se::Layer::OnAttach();
    scene_ = se::CreateScope<se::Scene>("Sword Duel", se::SceneSettings{.EnablePhysics = false});
    se::Application::Get().SetActiveScene(scene_.get());
    scene_->SetActiveCamera(&camera_.GetCamera());
    se::perf::PerfOverlay::SetVisible(false);

    surfaces_.Init();
    swordMeshes_ = BuildSwordMeshes();
    arena_.Build(*scene_, surfaces_);
    fx_.Init(*scene_, surfaces_);
    SetupLighting();
    camera_.arenaRadius = arena_.WallRadius() - 0.8f;

    // One model file, two instances: dropping the cache entry makes the second load a fresh
    // model, so each fighter owns materials it can tint.
    auto playerModel = se::SkinnedModelManager::Load(kCharacterModel);
    se::SkinnedModelManager::Unload(std::filesystem::path(kCharacterModel).stem().string());
    auto enemyModel = se::SkinnedModelManager::Load(kCharacterModel);

    FighterConfig pc;
    pc.name           = "Bruxo";
    pc.height         = 1.84f;
    pc.maxHealth      = 150.0f;
    pc.walkSpeed      = 2.7f;
    pc.runSpeed       = 5.4f;
    pc.gapCloser      = kMovePirouette;
    pc.look.body      = {0.16f, 0.14f, 0.13f};
    pc.look.trim      = {0.46f, 0.41f, 0.35f};
    pc.look.backSword = true;

    FighterConfig ec;
    ec.name        = "Mercenário";
    ec.height      = 1.80f;
    ec.maxHealth   = 190.0f;
    ec.walkSpeed   = 2.4f;
    ec.runSpeed    = 4.6f;
    ec.gapCloser   = kMoveThrust;
    ec.attackSpeed = 0.82f;
    ec.look.body   = {0.36f, 0.09f, 0.07f};
    ec.look.trim   = {0.24f, 0.21f, 0.18f};
    ec.look.helmet = true;

    ready_ = player_.Init(*scene_, pc, playerModel, surfaces_, swordMeshes_, 11u) &&
             enemy_.Init(*scene_, ec, enemyModel, surfaces_, swordMeshes_, 23u);
    if (!ready_) {
        SE_LOG_ERROR("[SwordDuel] Could not set up the fighters from '{}'", kCharacterModel);
        return;
    }
    player_.SetOpponent(&enemy_);
    enemy_.SetOpponent(&player_);

    if (!ImGui::GetCurrentContext()) {
        ownImGui_ = std::make_unique<se::ImGuiLayer>("sword_duel");
        ownImGui_->SetWindow(static_cast<GLFWwindow*>(se::Application::Get().GetWindow().GetNativeWindow()));
        ownImGui_->OnAttach();
    }
    hud_.Init();

    dev_            = DevOptions::FromEnvironment();
    debugTimeScale_ = dev_.timeScale;
    if (dev_.enemyHealth > 0.0f) enemy_.SetMaxHealth(dev_.enemyHealth);
    bool automated  = dev_.autoplay || dev_.script;
    mouseCaptured_  = !automated;
    showHelp_       = !automated;
    se::InputManager::Get().SetCursorMode(automated ? se::CursorMode::Normal : se::CursorMode::Locked);
    Restart();
}

void DuelLayer::RunDevHooks(float ts) {
    realTime_ += ts;
    if (keyDown_[se::Key::F12] && !keys_.prev[se::Key::F12]) {
        SaveFrontBufferPng("screenshot_" + std::to_string(screenshot_++) + ".png", 0, 0);
    }
    if (!dev_.captureDir.empty() && nextCapture_ < dev_.captureTimes.size() &&
        realTime_ >= dev_.captureTimes[nextCapture_]) {
        char name[64];
        std::snprintf(name, sizeof(name), "/shot_%02d_%05.2f.png", int(nextCapture_), dev_.captureTimes[nextCapture_]);
        SaveFrontBufferPng(dev_.captureDir + name, 0, 0);
        ++nextCapture_;
    }
    ++frames_;
    if (dev_.quitAt > 0.0f && realTime_ >= dev_.quitAt && frames_ > 0) {
        SE_LOG_WARN("[SwordDuel] {} frames in {:.1f}s: {:.0f} FPS average", frames_, realTime_, frames_ / realTime_);
        dev_.quitAt = -1.0f;
        se::Application::Get().Close();
    }
}

// Fixed showcase for the player: walk in, light combo, heavy combo, dodge, roll, block, strafe.
FighterInput DuelLayer::ScriptedInput(float dt) {
    float prev = scriptTime_;
    scriptTime_ += dt;
    float t  = scriptTime_;
    auto  at = [&](float mark) { return prev < mark && t >= mark; };

    FighterInput fi;
    fi.lockOn       = true;
    glm::vec3 toEnemy = SafeNormalize(Flatten(enemy_.Position() - player_.Position()), kFwd);
    glm::vec3 side    = glm::cross(kUp, toEnemy);
    if (t > 2.0f && t < 3.0f) fi.move = toEnemy;
    if (at(3.3f) || at(3.8f) || at(4.3f)) fi.light = true;
    if (at(6.2f) || at(7.1f)) fi.heavy = true;
    if (at(9.4f)) {
        fi.dodge = true;
        fi.move  = side;
    }
    if (at(10.4f)) {
        fi.roll = true;
        fi.move = -toEnemy;
    }
    if (t > 11.8f && t < 13.0f) fi.blockHeld = true;
    if (t > 13.4f && t < 15.0f) fi.move = side * -0.8f;
    if (t > 15.2f && t < 16.6f) fi.move = toEnemy, fi.sprint = true;
    return fi;
}

void DuelLayer::OnDetach() {
    if (ownImGui_) ownImGui_->OnDetach();
    ownImGui_.reset();
    se::Application::Get().SetActiveScene(nullptr);
    surfaces_.Shutdown();
    scene_.reset();
    se::Layer::OnDetach();
}

void DuelLayer::SetupLighting() {
    auto& renderer = se::Application::Get().GetRenderer().GetSceneRenderer();

    se::IBLData ibl;
    ibl.SetDefaultOutdoor();
    if (std::filesystem::exists(kSkyHdr)) {
        auto result = se::IBLProcessor::ProcessHDR(kSkyHdr, 1024);
        if (result.Valid) {
            ibl.EnvironmentCubemap     = result.EnvironmentCubemap;
            ibl.EnvironmentCubemapSize = result.CubemapSize;
            ibl.IrradianceCubemap      = result.IrradianceCubemap;
            ibl.PrefilteredCubemap     = result.PrefilteredCubemap;
            ibl.DfgLut                 = result.DfgLut;
            ibl.PrefilteredMipLevels   = result.PrefilteredMipLevels;
            ibl.Intensity              = 0.55f;
        }
    }
    renderer.SetEnvironmentLighting(ibl);
    renderer.SetCSMEnabled(true);
    renderer.SetCSMSplitLambda(0.85f);
    renderer.SetFrustumCullingEnabled(false);
    renderer.SetPostProcessEnabled(true);
    renderer.SetExposure(0.65f);

    // Low, warm dusk sun.
    sun_         = scene_->CreateEntity("Sun");
    auto& t      = sun_.GetComponent<se::TransformComponent>();
    t.SetPosition({10.0f, 20.0f, 10.0f});
    t.SetRotation({32.0f, -35.0f, 0.0f});
    auto& light       = sun_.AddComponent<se::DirectionalLightComponent>();
    light.Color       = {1.0f, 0.74f, 0.50f};
    light.Intensity   = 2.6f;
    light.CastShadows = true;
    light.Enabled     = true;
}

void DuelLayer::Restart() {
    fx_.Clear();
    hud_.Reset();
    player_.Spawn({0.0f, 0.0f, -4.5f}, 0.0f);
    enemy_.Spawn({0.0f, 0.0f, 4.5f}, kPi);
    brain_.Reset(rng_.Next());
    autoBrain_.Reset(rng_.Next());
    scriptTime_ = 0.0f;
    camera_.Reset(player_.ChestPosition(), 0.0f);
    match_      = Match::Intro;
    matchTime_  = 0.0f;
    hitStop_    = 0.0f;
    slowMo_     = 0.0f;
    timeScale_  = 1.0f;
    focusEnemy_ = false;
    hud_.Banner("O DUELO", "Derrote o mercenário", 2.6f, kGold);
}

bool DuelLayer::Pressed(int key) { return keyDown_[key] && !keys_.prev[key]; }

bool DuelLayer::MousePressed(int button) { return mouseDown_[button] && !keys_.mousePrev[button]; }

FighterInput DuelLayer::ReadPlayerInput(float) {
    FighterInput fi;
    fi.lockOn = lockOn_;

    // Gamepad, Witcher 3 layout: X light, Y heavy, LT guard, B dodge, A roll, L3 sprint.
    auto& pad    = se::GamepadManager::Get();
    bool  hasPad = pad.IsConnected(0);
    float f = 0.0f, r = 0.0f;
    if (hasPad) {
        f = -pad.GetAxis(se::Gamepad::LeftY);
        r = pad.GetAxis(se::Gamepad::LeftX);
        fi.light     = pad.IsButtonPressed(se::Gamepad::X);
        fi.heavy     = pad.IsButtonPressed(se::Gamepad::Y);
        fi.blockHeld = pad.GetAxis(se::Gamepad::LeftTrigger) > 0.3f;
        fi.dodge     = pad.IsButtonPressed(se::Gamepad::B);
        fi.roll      = pad.IsButtonPressed(se::Gamepad::A);
        fi.sprint    = pad.IsButtonDown(se::Gamepad::LeftThumb);
    }

    if (mouseCaptured_) {
        f += (keyDown_[se::Key::W] ? 1.0f : 0.0f) - (keyDown_[se::Key::S] ? 1.0f : 0.0f);
        r += (keyDown_[se::Key::D] ? 1.0f : 0.0f) - (keyDown_[se::Key::A] ? 1.0f : 0.0f);
        bool shift = keyDown_[se::Key::LeftShift];
        bool lmb   = MousePressed(se::Mouse::ButtonLeft);
        fi.sprint |= shift;
        fi.light |= lmb && !shift;
        fi.heavy |= lmb && shift;
        fi.blockHeld |= mouseDown_[se::Mouse::ButtonRight];
        fi.dodge |= Pressed(se::Key::LeftAlt) || Pressed(se::Key::LeftControl);
        fi.roll |= Pressed(se::Key::Space);
    }

    glm::vec3 move = camera_.FlatForward() * f + camera_.FlatRight() * r;
    if (glm::length(move) > 1.0f) move = glm::normalize(move);
    fi.move = move;
    return fi;
}

void DuelLayer::Separate() {
    if (player_.IsDead() || enemy_.IsDead()) return;
    glm::vec3   d   = Flatten(enemy_.Position() - player_.Position());
    float       len = glm::length(d);
    const float min = 0.9f;
    if (len < min) {
        glm::vec3 n    = len > 1e-4f ? d / len : kFwd;
        float     push = (min - len) * 0.5f;
        player_.PushBy(-n * push);
        enemy_.PushBy(n * push);
    }
}

void DuelLayer::HandleEvents(const std::vector<CombatEvent>& events) {
    for (const auto& e : events) {
        bool byPlayer = e.attacker == &player_;
        switch (e.type) {
            case CombatEvent::Type::Hit:
            case CombatEvent::Type::Kill: {
                fx_.Blood(e.point, e.dir, e.heavy || e.crit ? 34 : 20, e.heavy ? 1.3f : 1.0f);
                hitStop_ = std::max(hitStop_, e.hitStop * (e.crit ? 1.4f : 1.0f));
                camera_.AddTrauma(byPlayer ? e.shake : e.shake + 0.25f);
                camera_.KickFov(byPlayer ? 1.5f : 3.0f);
                hud_.DamageNumber(e.point, e.damage, e.crit, byPlayer);
                if (!byPlayer) hud_.Flash({0.55f, 0.0f, 0.0f}, 0.8f);
                if (e.type == CombatEvent::Type::Kill) {
                    fx_.Blood(e.point, e.dir, 40, 1.4f);
                    slowMo_     = 1.7f;
                    slowScale_  = 0.22f;
                    focusEnemy_ = byPlayer;
                    hitStop_    = 0.0f;
                }
                break;
            }
            case CombatEvent::Type::Block:
                fx_.Sparks(e.point, kUp - e.dir * 0.5f, 16);
                hitStop_ = std::max(hitStop_, 0.045f);
                camera_.AddTrauma(0.15f);
                break;
            case CombatEvent::Type::Parry:
                fx_.Sparks(e.point, kUp - e.dir * 0.5f, 34);
                hitStop_   = std::max(hitStop_, 0.12f);
                slowMo_    = 0.45f;
                slowScale_ = 0.45f;
                camera_.AddTrauma(0.35f);
                camera_.KickFov(-3.0f);
                hud_.Callout(byPlayer ? "APARADO" : "APARO PERFEITO", byPlayer ? kBlood : kGold);
                break;
            case CombatEvent::Type::GuardBreak:
                fx_.Sparks(e.point, kUp + e.dir, 24);
                hitStop_ = std::max(hitStop_, 0.1f);
                camera_.AddTrauma(0.45f);
                hud_.Callout("GUARDA QUEBRADA", byPlayer ? kGold : kBlood);
                break;
            case CombatEvent::Type::Dodged: break;
        }
    }
}

void DuelLayer::OnUpdate(float ts) {
    se::Layer::OnUpdate(ts);
    if (!ready_) return;
    auto& input  = se::InputManager::Get();
    float realDt = std::min(ts, 1.0f / 20.0f);

    for (int key : kTrackedKeys) keyDown_[key] = input.IsKeyDown(key);
    for (int b = 0; b < 3; ++b) mouseDown_[b] = input.IsMouseButtonDown(b);
    RunDevHooks(ts);

    // --- System keys --------------------------------------------------------------------
    if (Pressed(se::Key::Escape) || Pressed(se::Key::Tab)) {
        mouseCaptured_ = !mouseCaptured_;
        input.SetCursorMode(mouseCaptured_ ? se::CursorMode::Locked : se::CursorMode::Normal);
    } else if (!mouseCaptured_ && MousePressed(se::Mouse::ButtonLeft) && !ImGui::GetIO().WantCaptureMouse) {
        mouseCaptured_ = true;
        input.SetCursorMode(se::CursorMode::Locked);
        keys_.mousePrev[se::Mouse::ButtonLeft] = true;
    }
    if (Pressed(se::Key::H)) showHelp_ = !showHelp_;
    if (Pressed(se::Key::F1)) showDebug_ = !showDebug_;
    if (Pressed(se::Key::F3)) se::perf::PerfOverlay::SetVisible(!se::perf::PerfOverlay::IsVisible());
    if (Pressed(se::Key::Z) || MousePressed(se::Mouse::ButtonMiddle)) lockOn_ = !lockOn_;
    if (Pressed(se::Key::R)) Restart();

    // --- Time: hit-stop freezes the action for a few frames, slow motion stretches it -------
    hitStop_ = std::max(0.0f, hitStop_ - realDt);
    slowMo_  = std::max(0.0f, slowMo_ - realDt);
    if (hitStop_ > 0.0f) timeScale_ = 0.04f;
    else timeScale_ = glm::mix(timeScale_, slowMo_ > 0.0f ? slowScale_ : 1.0f, Damp(slowMo_ > 0.0f ? 30.0f : 6.0f, realDt));
    float dt = realDt * timeScale_ * debugTimeScale_;

    matchTime_ += realDt;
    if (match_ == Match::Intro && matchTime_ > 1.6f) match_ = Match::Fighting;

    // --- Fighters ----------------------------------------------------------------------
    FighterInput pin;
    if (dev_.script) pin = ScriptedInput(dt);
    else if (dev_.autoplay) pin = match_ == Match::Fighting ? autoBrain_.Think(dt, player_, enemy_) : FighterInput{};
    else if (match_ != Match::Lost) pin = ReadPlayerInput(dt);
    FighterInput ein;
    if (match_ == Match::Fighting && !dev_.script) ein = brain_.Think(dt, enemy_, player_);
    player_.Update(dt, pin);
    enemy_.Update(dt, ein);
    Separate();
    player_.ClampToArena(arena_.FightRadius() + 1.5f);
    enemy_.ClampToArena(arena_.FightRadius() + 1.5f);

    std::vector<CombatEvent> events;
    ResolveSwing(player_, enemy_, rng_, events);
    ResolveSwing(enemy_, player_, rng_, events);
    HandleEvents(events);

    fx_.Update(dt);
    arena_.Update(dt);

    if (match_ == Match::Fighting || match_ == Match::Intro) {
        if (enemy_.IsDead()) {
            match_ = Match::Won;
            hud_.Banner("VITÓRIA", "Pressione R para um novo duelo", 1e9f, kGold);
        } else if (player_.IsDead()) {
            match_ = Match::Lost;
            hud_.Banner("VOCÊ MORREU", "Pressione R para tentar de novo", 1e9f, kBlood);
        }
    }

    // --- Camera ---------------------------------------------------------------------------
    glm::vec2 mouse = mouseCaptured_ ? glm::vec2(input.GetMouseDelta()) : glm::vec2(0.0f);
    auto&     pad   = se::GamepadManager::Get();
    if (pad.IsConnected(0)) {
        // Right stick turns the camera at a comfortable fixed rate.
        mouse += glm::vec2(pad.GetAxis(se::Gamepad::RightX), pad.GetAxis(se::Gamepad::RightY)) * (650.0f * realDt);
        if (pad.IsButtonPressed(se::Gamepad::RightThumb)) lockOn_ = !lockOn_;
        if (pad.IsButtonPressed(se::Gamepad::Start) && match_ != Match::Fighting && match_ != Match::Intro) Restart();
        if (pad.IsButtonPressed(se::Gamepad::Back)) showHelp_ = !showHelp_;
    }
    CameraTargets ct;
    ct.player        = player_.ChestPosition();
    ct.opponent      = enemy_.ChestPosition();
    ct.locked        = lockOn_ && !enemy_.IsDead() && !player_.IsDead();
    ct.focusOpponent = focusEnemy_ && slowMo_ > 0.0f;
    camera_.Update(realDt, mouse, ct);
    if (!dev_.camera.empty()) {
        glm::vec3 chest = player_.ChestPosition() - kUp * 0.25f;
        glm::vec3 fwd   = player_.Forward();
        glm::vec3 right = glm::normalize(glm::cross(fwd, kUp));
        glm::vec3 eye   = chest + right * 3.2f + fwd * 0.6f;
        if (dev_.camera == "front") eye = chest + fwd * 3.4f + right * 0.8f;
        if (dev_.camera == "back") eye = chest - fwd * 3.0f - right * 0.9f + kUp * 0.4f;
        camera_.Pin(eye, chest + fwd * 0.5f);
    }

    scene_->OnUpdate(dt);
    player_.SyncVisuals(camera_.Position());
    enemy_.SyncVisuals(camera_.Position());
    fx_.Sync();
    arena_.Sync();
    hud_.Update(realDt);

    for (int key : kTrackedKeys) keys_.prev[key] = keyDown_[key];
    for (int b = 0; b < 3; ++b) keys_.mousePrev[b] = mouseDown_[b];
}

void DuelLayer::OnRender() {
    se::Layer::OnRender();
    if (!ready_ || !scene_) return;
    scene_->OnRender();
    if (showDebug_) DrawDebug();
    se::DebugRenderer::Get().Flush(camera_.GetCamera());
    if (ownImGui_) {
        ownImGui_->Begin();
        DrawHud();
        if (showDebug_) DrawDebugPanel();
        ownImGui_->End();
    }
}

void DuelLayer::DrawDebug() {
    auto& dbg = se::DebugRenderer::Get();
    for (Fighter* f : {&player_, &enemy_}) {
        glm::vec3 capColor = f->IsInvulnerable() ? glm::vec3(0.3f, 0.6f, 1.0f) : glm::vec3(0.2f, 1.0f, 0.3f);
        for (const auto& c : f->HurtCapsules()) {
            dbg.DrawLine(c.a, c.b, capColor);
            dbg.DrawSphere(c.a, c.r, capColor, 8);
            dbg.DrawSphere(c.b, c.r, capColor, 8);
        }
        glm::vec3 base, tip;
        f->BladeSegment(base, tip);
        dbg.DrawLine(base, tip, f->InActiveWindow() ? glm::vec3(1.0f, 0.1f, 0.1f) : glm::vec3(1.0f, 1.0f, 0.2f));
        const auto& j = f->Rig().GetJoints();
        for (int s = 0; s < 2; ++s) {
            dbg.DrawLine(f->BonePosition(j.thigh[s]), f->BonePosition(j.calf[s]), {1.0f, 0.5f, 0.0f});
            dbg.DrawLine(f->BonePosition(j.calf[s]), f->BonePosition(j.foot[s]), {1.0f, 0.5f, 0.0f});
            dbg.DrawLine(f->BonePosition(j.upperArm[s]), f->BonePosition(j.lowerArm[s]), {0.0f, 0.8f, 1.0f});
            dbg.DrawLine(f->BonePosition(j.lowerArm[s]), f->BonePosition(j.hand[s]), {0.0f, 0.8f, 1.0f});
        }
    }
}

void DuelLayer::DrawDebugPanel() {
    ImGui::SetNextWindowPos(ImVec2(20, 140), ImGuiCond_FirstUseEver);
    ImGui::Begin("Duel Debug (F1)");
    ImGui::Text("FPS %.0f", ImGui::GetIO().Framerate);
    ImGui::Text("Player: %s  hp %.0f  st %.0f", player_.StateName(), player_.Health(), player_.Stamina());
    ImGui::Text("Enemy : %s  hp %.0f  intent %s", enemy_.StateName(), enemy_.Health(), brain_.Intent());
    ImGui::Text("Distance %.2f m  time scale %.2f", player_.DistanceTo(enemy_), timeScale_);
    ImGui::SliderFloat("Debug time scale", &debugTimeScale_, 0.05f, 1.5f);
    ImGui::Separator();
    ImGui::SliderFloat("AI block", &brain_.settings.blockChance, 0.0f, 1.0f);
    ImGui::SliderFloat("AI parry", &brain_.settings.parryChance, 0.0f, 1.0f);
    ImGui::SliderFloat("AI dodge", &brain_.settings.dodgeChance, 0.0f, 1.0f);
    ImGui::SliderFloat("AI aggression", &brain_.settings.aggression, 0.0f, 1.0f);
    ImGui::SliderFloat("Mouse sensitivity", &camera_.sensitivity, 0.0005f, 0.006f, "%.4f");
    if (ImGui::Button("Restart duel (R)")) Restart();
    ImGui::End();
}

void DuelLayer::OnImGuiRender() {
    se::Layer::OnImGuiRender();
    if (ownImGui_) return;
    DrawHud();
    if (showDebug_) DrawDebugPanel();
}

void DuelLayer::DrawHud() {
    if (!ready_) {
        ImGui::Begin("Sword Duel");
        ImGui::TextWrapped("Could not load '%s'. Run the game from the build folder that contains assets/.", kCharacterModel);
        ImGui::End();
        return;
    }
    auto&    window = se::Application::Get().GetWindow();
    HudFrame frame;
    frame.width    = static_cast<float>(window.GetWidth());
    frame.height   = static_cast<float>(window.GetHeight());
    auto& cam      = camera_.GetCamera();
    frame.viewProj = cam.getProjectionMatrix(frame.width / std::max(frame.height, 1.0f)) * cam.getViewMatrix();

    auto fill = [](HudFighter& h, const Fighter& f) {
        h.name       = f.Name();
        h.health     = f.Health();
        h.maxHealth  = f.MaxHealth();
        h.stamina    = f.Stamina();
        h.maxStamina = f.MaxStamina();
        h.head       = f.HeadPosition();
        h.chest      = f.ChestPosition();
        h.alive      = !f.IsDead();
    };
    fill(frame.player, player_);
    fill(frame.enemy, enemy_);
    frame.locked    = lockOn_;
    frame.showHelp  = showHelp_;
    frame.mouseFree = !mouseCaptured_ && !dev_.autoplay && !dev_.script;
    hud_.Draw(frame);
}

}  // namespace SwordDuel
