#include "DuelHud.h"

#include <cfloat>
#include <cstdio>

#include <imgui.h>

namespace SwordDuel {

namespace {

ImU32 Col(const glm::vec3& c, float a = 1.0f) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, std::clamp(a, 0.0f, 1.0f)));
}

ImVec2 Measure(ImFont* font, float size, const char* text) {
    ImFont* f = font ? font : ImGui::GetFont();
    return f->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
}

void Text(ImDrawList* dl, ImFont* font, float size, ImVec2 pos, ImU32 col, const char* text, float alpha = 1.0f) {
    dl->AddText(font, size, ImVec2(pos.x + 1.5f, pos.y + 1.5f), IM_COL32(0, 0, 0, int(200 * alpha)), text);
    dl->AddText(font, size, pos, col, text);
}

void TextCentered(ImDrawList* dl, ImFont* font, float size, float cx, float y, ImU32 col, const char* text,
                  float alpha = 1.0f) {
    ImVec2 m = Measure(font, size, text);
    Text(dl, font, size, ImVec2(cx - m.x * 0.5f, y), col, text, alpha);
}

void Bar(ImDrawList* dl, ImVec2 p, float w, float h, float value, float trail, const glm::vec3& color, float alpha = 1.0f) {
    int a = int(alpha * 255);
    dl->AddRectFilled(ImVec2(p.x - 2, p.y - 2), ImVec2(p.x + w + 2, p.y + h + 2), IM_COL32(8, 6, 6, int(a * 0.8f)), 2.0f);
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(38, 30, 28, int(a * 0.85f)));
    if (trail > value) {
        dl->AddRectFilled(ImVec2(p.x + w * value, p.y), ImVec2(p.x + w * trail, p.y + h), IM_COL32(235, 225, 205, int(a * 0.85f)));
    }
    ImU32 top    = Col(color * 1.15f, alpha);
    ImU32 bottom = Col(color * 0.55f, alpha);
    dl->AddRectFilledMultiColor(p, ImVec2(p.x + w * value, p.y + h), top, top, bottom, bottom);
    dl->AddRect(ImVec2(p.x - 2, p.y - 2), ImVec2(p.x + w + 2, p.y + h + 2), IM_COL32(160, 135, 95, int(a * 0.7f)), 2.0f, 0, 1.0f);
}

}  // namespace

void DuelHud::Init() {
    ImGuiIO& io = ImGui::GetIO();
    font_       = io.Fonts->AddFontFromFileTTF("assets/fonts/Roboto-Regular.ttf", 20.0f);
}

void DuelHud::Reset() {
    numbers_.clear();
    flash_          = 0.0f;
    bannerTime_     = bannerDuration_ = 0.0f;
    calloutTime_    = 10.0f;
    playerBar_      = enemyBar_ = staminaBar_ = BarMemory{};
}

void DuelHud::DamageNumber(const glm::vec3& world, float amount, bool crit, bool fromPlayer) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%d", int(std::round(amount)));
    numbers_.push_back({world, buf, 0.0f, crit ? 1.3f : 1.0f, crit, fromPlayer});
}

void DuelHud::Flash(const glm::vec3& color, float strength) {
    flashColor_ = color;
    flash_      = std::max(flash_, strength);
}

void DuelHud::Banner(const std::string& title, const std::string& subtitle, float duration, const glm::vec3& color) {
    bannerTitle_    = title;
    bannerSub_      = subtitle;
    bannerTime_     = 0.0f;
    bannerDuration_ = duration;
    bannerColor_    = color;
}

void DuelHud::Callout(const std::string& text, const glm::vec3& color) {
    callout_      = text;
    calloutColor_ = color;
    calloutTime_  = 0.0f;
}

void DuelHud::UpdateBar(BarMemory& bar, float value, float dt) {
    if (value < bar.shown - 1e-4f) bar.hold = 0.55f;
    bar.shown = value;
    if (bar.hold > 0.0f) bar.hold -= dt;
    else bar.trail = std::max(value, bar.trail - dt * 0.7f);
    if (value > bar.trail) bar.trail = value;
}

void DuelHud::Update(float dt) {
    time_ += dt;
    for (auto& n : numbers_) n.life += dt;
    numbers_.erase(std::remove_if(numbers_.begin(), numbers_.end(), [](const Number& n) { return n.life >= n.maxLife; }),
                   numbers_.end());
    flash_ = std::max(0.0f, flash_ - dt * 2.2f);
    bannerTime_ += dt;
    calloutTime_ += dt;
    UpdateBar(playerBar_, lastPlayerHealth_, dt);
    UpdateBar(enemyBar_, lastEnemyHealth_, dt);
    UpdateBar(staminaBar_, lastStamina_, dt);
}

bool DuelHud::WorldToScreen(const HudFrame& f, const glm::vec3& p, float& x, float& y) const {
    glm::vec4 clip = f.viewProj * glm::vec4(p, 1.0f);
    if (clip.w <= 0.05f) return false;
    glm::vec3 ndc = glm::vec3(clip) / clip.w;
    x             = (ndc.x * 0.5f + 0.5f) * f.width;
    y             = (1.0f - (ndc.y * 0.5f + 0.5f)) * f.height;
    return true;
}

void DuelHud::Draw(const HudFrame& f) {
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    // Shapes are laid out in window space and moved to desktop space at the end, so ImGui
    // must not clip them against the viewport while they are being built.
    dl->PushClipRect(ImVec2(-16384.0f, -16384.0f), ImVec2(16384.0f, 16384.0f), false);
    const int firstVertex = dl->VtxBuffer.Size;
    const float W = f.width, H = f.height;
    const float s = std::max(0.6f, H / 1080.0f);

    lastPlayerHealth_ = Clamp01(f.player.health / f.player.maxHealth);
    lastEnemyHealth_  = Clamp01(f.enemy.health / f.enemy.maxHealth);
    lastStamina_      = Clamp01(f.player.stamina / f.player.maxStamina);

    // --- Hit flash on the screen edges -------------------------------------------------------
    if (flash_ > 0.01f) {
        ImU32 c0 = Col(flashColor_, 0.55f * flash_), c1 = Col(flashColor_, 0.0f);
        float bw = W * 0.16f, bh = H * 0.2f;
        dl->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(W, bh), c0, c0, c1, c1);
        dl->AddRectFilledMultiColor(ImVec2(0, H - bh), ImVec2(W, H), c1, c1, c0, c0);
        dl->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(bw, H), c0, c1, c1, c0);
        dl->AddRectFilledMultiColor(ImVec2(W - bw, 0), ImVec2(W, H), c1, c0, c0, c1);
    }

    // --- Player: medallion, vitality and stamina ---------------------------------------------
    {
        ImVec2 c(70.0f * s, 70.0f * s);
        float  r      = 34.0f * s;
        float  danger = lastPlayerHealth_ < 0.3f ? 0.5f + 0.5f * std::sin(time_ * 8.0f) : 0.0f;
        dl->AddCircleFilled(c, r, IM_COL32(20, 18, 16, 210), 40);
        dl->AddCircle(c, r, IM_COL32(190, 165, 110, 230), 40, 3.0f * s);
        dl->AddCircle(c, r * 0.72f, IM_COL32(150, 130, 90, 180), 40, 1.5f * s);
        // Wolf head: ears, muzzle and eyes.
        ImU32  silver = IM_COL32(205, 205, 210, 235);
        dl->AddTriangleFilled(ImVec2(c.x - 14 * s, c.y - 4 * s), ImVec2(c.x - 9 * s, c.y - 20 * s), ImVec2(c.x - 3 * s, c.y - 8 * s), silver);
        dl->AddTriangleFilled(ImVec2(c.x + 14 * s, c.y - 4 * s), ImVec2(c.x + 9 * s, c.y - 20 * s), ImVec2(c.x + 3 * s, c.y - 8 * s), silver);
        dl->AddTriangleFilled(ImVec2(c.x - 14 * s, c.y - 6 * s), ImVec2(c.x + 14 * s, c.y - 6 * s), ImVec2(c.x, c.y + 18 * s), silver);
        ImU32 eye = Col(glm::mix(glm::vec3(0.9f, 0.15f, 0.1f), glm::vec3(1.0f, 0.5f, 0.3f), danger));
        dl->AddCircleFilled(ImVec2(c.x - 6 * s, c.y - 2 * s), 2.2f * s, eye);
        dl->AddCircleFilled(ImVec2(c.x + 6 * s, c.y - 2 * s), 2.2f * s, eye);

        ImVec2 p(c.x + r + 16.0f * s, c.y - 16.0f * s);
        Text(dl, font_, 19.0f * s, ImVec2(p.x, p.y - 24.0f * s), IM_COL32(225, 215, 195, 255), f.player.name.c_str());
        Bar(dl, p, 330.0f * s, 13.0f * s, lastPlayerHealth_, playerBar_.trail, {0.72f, 0.10f, 0.08f});
        char buf[48];
        std::snprintf(buf, sizeof(buf), "%d / %d", int(std::ceil(f.player.health)), int(f.player.maxHealth));
        Text(dl, font_, 15.0f * s, ImVec2(p.x + 338.0f * s, p.y - 2.0f * s), IM_COL32(220, 210, 190, 220), buf);
        Bar(dl, ImVec2(p.x, p.y + 22.0f * s), 250.0f * s, 7.0f * s, lastStamina_, staminaBar_.trail, {0.85f, 0.66f, 0.15f});
    }

    // --- Opponent bar over the head ------------------------------------------------------------
    if (f.enemy.alive || enemyBar_.trail > 0.002f) {
        float x, y;
        if (WorldToScreen(f, f.enemy.head + kUp * 0.42f, x, y)) {
            float alpha = f.enemy.alive ? 1.0f : Clamp01(enemyBar_.trail * 8.0f);
            float w     = 170.0f * s;
            TextCentered(dl, font_, 17.0f * s, x, y - 26.0f * s, IM_COL32(230, 205, 190, int(255 * alpha)), f.enemy.name.c_str(), alpha);
            Bar(dl, ImVec2(x - w * 0.5f, y), w, 8.0f * s, lastEnemyHealth_, enemyBar_.trail, {0.75f, 0.09f, 0.07f}, alpha);
        }
    }

    // --- Lock-on marker ----------------------------------------------------------------------
    if (f.locked && f.enemy.alive) {
        float x, y;
        if (WorldToScreen(f, f.enemy.chest, x, y)) {
            float d     = 6.0f * s;
            float pulse = 0.65f + 0.35f * std::sin(time_ * 5.0f);
            dl->AddQuadFilled(ImVec2(x, y - d), ImVec2(x + d, y), ImVec2(x, y + d), ImVec2(x - d, y), IM_COL32(210, 30, 25, 230));
            dl->AddCircle(ImVec2(x, y), 13.0f * s, IM_COL32(220, 60, 40, int(160 * pulse)), 24, 1.5f * s);
        }
    }

    // --- Floating damage numbers -----------------------------------------------------------
    for (const auto& n : numbers_) {
        float t = n.life / n.maxLife;
        float x, y;
        if (!WorldToScreen(f, n.pos + kUp * (0.25f + 0.6f * ApplyEase(Ease::OutCubic, t)), x, y)) continue;
        float     alpha = 1.0f - SmoothStep(0.6f, 1.0f, t);
        float     size  = (n.crit ? 34.0f : 25.0f) * s * (1.0f + 0.35f * (1.0f - SmoothStep(0.0f, 0.15f, t)));
        glm::vec3 color = n.fromPlayer ? (n.crit ? glm::vec3(1.0f, 0.85f, 0.3f) : glm::vec3(1.0f)) : glm::vec3(1.0f, 0.35f, 0.25f);
        TextCentered(dl, font_, size, x, y, Col(color, alpha), n.text.c_str(), alpha);
    }

    // --- Callout (parry, guard break...) ----------------------------------------------------
    if (calloutTime_ < 1.3f) {
        float a    = 1.0f - SmoothStep(0.8f, 1.3f, calloutTime_);
        float size = 34.0f * s * (1.0f + 0.25f * (1.0f - SmoothStep(0.0f, 0.12f, calloutTime_)));
        TextCentered(dl, font_, size, W * 0.5f, H * 0.62f, Col(calloutColor_, a), callout_.c_str(), a);
    }

    // --- Banner ---------------------------------------------------------------------------
    if (bannerTime_ < bannerDuration_) {
        float a = SmoothStep(0.0f, 0.4f, bannerTime_) * (1.0f - SmoothStep(bannerDuration_ - 0.6f, bannerDuration_, bannerTime_));
        if (bannerDuration_ > 100.0f) a = SmoothStep(0.0f, 0.4f, bannerTime_);
        float y = H * 0.30f;
        dl->AddRectFilledMultiColor(ImVec2(0, y - 20 * s), ImVec2(W * 0.5f, y + 120 * s), IM_COL32(0, 0, 0, 0),
                                    IM_COL32(0, 0, 0, int(150 * a)), IM_COL32(0, 0, 0, int(150 * a)), IM_COL32(0, 0, 0, 0));
        dl->AddRectFilledMultiColor(ImVec2(W * 0.5f, y - 20 * s), ImVec2(W, y + 120 * s), IM_COL32(0, 0, 0, int(150 * a)),
                                    IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, int(150 * a)));
        TextCentered(dl, font_, 72.0f * s, W * 0.5f, y, Col(bannerColor_, a), bannerTitle_.c_str(), a);
        TextCentered(dl, font_, 24.0f * s, W * 0.5f, y + 82.0f * s, Col(glm::vec3(0.92f, 0.88f, 0.8f), a), bannerSub_.c_str(), a);
    }

    // --- Controls card -----------------------------------------------------------------------
    if (f.showHelp) {
        const char* lines[] = {
            "WASD  mover        Shift  correr",
            "Botão esquerdo  ataque rápido",
            "Shift + botão esquerdo  ataque forte",
            "Botão direito  bloquear  (no tempo certo: aparo)",
            "Alt / Ctrl  esquiva        Espaço  rolamento",
            "Botão do meio / Z  travar alvo",
            "R  novo duelo    H  ajuda    Esc  soltar mouse",
        };
        float lh = 22.0f * s, pad = 14.0f * s, w = 470.0f * s;
        float h  = pad * 2 + lh * (float)IM_ARRAYSIZE(lines);
        ImVec2 p(28.0f * s, H - h - 28.0f * s);
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(12, 10, 9, 170), 6.0f * s);
        dl->AddRect(p, ImVec2(p.x + w, p.y + h), IM_COL32(160, 135, 95, 140), 6.0f * s, 0, 1.0f);
        for (int i = 0; i < IM_ARRAYSIZE(lines); ++i) {
            Text(dl, font_, 16.0f * s, ImVec2(p.x + pad, p.y + pad + lh * i), IM_COL32(225, 215, 195, 235), lines[i]);
        }
    }

    if (f.mouseFree) {
        TextCentered(dl, font_, 20.0f * s, W * 0.5f, H * 0.9f, IM_COL32(240, 230, 210, 230),
                     "Mouse livre  -  clique na janela para voltar ao duelo");
    }

    // Everything above is laid out in window space; with multi-viewports ImGui works in
    // desktop space, so shift this frame's vertices to the window's position.
    const ImVec2 origin = ImGui::GetMainViewport()->Pos;
    for (int i = firstVertex; i < dl->VtxBuffer.Size; ++i) {
        dl->VtxBuffer[i].pos.x += origin.x;
        dl->VtxBuffer[i].pos.y += origin.y;
    }
    dl->PopClipRect();
}

}  // namespace SwordDuel
