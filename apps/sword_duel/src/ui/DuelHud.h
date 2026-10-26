#pragma once
/**
 * DuelHud - Witcher-style overlay drawn with ImGui's foreground draw list.
 *
 * Vitality and stamina top-left, the opponent's bar floating over the head with a
 * delayed "damage chunk", a lock-on marker, floating damage numbers, hit flashes,
 * banners and the controls card.
 */

#include <string>
#include <vector>

#include "../core/DuelMath.h"

struct ImFont;

namespace SwordDuel {

struct HudFighter {
    std::string name;
    float       health = 0.0f, maxHealth = 1.0f, stamina = 0.0f, maxStamina = 1.0f;
    glm::vec3   head{0.0f}, chest{0.0f};
    bool        alive = true;
};

struct HudFrame {
    float      width = 1280.0f, height = 720.0f;
    glm::mat4  viewProj{1.0f};
    HudFighter player, enemy;
    bool       locked = true;
    bool       showHelp = false;
    bool       mouseFree = false;
};

class DuelHud {
   public:
    void Init();
    void Reset();
    void Update(float dt);
    void Draw(const HudFrame& frame);

    void DamageNumber(const glm::vec3& world, float amount, bool crit, bool fromPlayer);
    void Flash(const glm::vec3& color, float strength);
    void Banner(const std::string& title, const std::string& subtitle, float duration, const glm::vec3& color);
    void Callout(const std::string& text, const glm::vec3& color);

   private:
    struct Number {
        glm::vec3   pos;
        std::string text;
        float       life, maxLife;
        bool        crit, fromPlayer;
    };
    struct BarMemory {
        float shown = 1.0f, trail = 1.0f, hold = 0.0f;
    };

    bool WorldToScreen(const HudFrame& f, const glm::vec3& p, float& x, float& y) const;
    void UpdateBar(BarMemory& bar, float value, float dt);

    ImFont*             font_ = nullptr;
    std::vector<Number> numbers_;
    glm::vec3           flashColor_{1.0f, 0.0f, 0.0f};
    float               flash_ = 0.0f;
    std::string         bannerTitle_, bannerSub_;
    glm::vec3           bannerColor_{1.0f};
    float               bannerTime_ = 0.0f, bannerDuration_ = 0.0f;
    std::string         callout_;
    glm::vec3           calloutColor_{1.0f};
    float               calloutTime_ = 0.0f;
    BarMemory           playerBar_, enemyBar_, staminaBar_;
    float               lastPlayerHealth_ = 1.0f, lastEnemyHealth_ = 1.0f, lastStamina_ = 1.0f;
    float               time_ = 0.0f;
};

}  // namespace SwordDuel
