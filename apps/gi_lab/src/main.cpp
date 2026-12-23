// Without arguments: two rooms lit by Split Radiance Cascades alone, live, with the same by path tracing a key away
// (RoomLight.h). --shot prefix [--paths 1024] [--view 0..4] [--door 1] [--texels 128] [--every 4] saves both to pictures.
// The rest is the cube they came from, one method beside another (Lab.h):
//   gi_lab --scene cube          live, with the scene's controls and the other methods in the panel
//   gi_lab --scene stress        live Split RC, fly with WASD and Q/E, drag to look
//   gi_lab --bench prefix        256 measured updates, the table, prefix_light.bmp, _error.bmp and
//                                _change.bmp, then ends; the window opens on the second monitor
//   --on 7 --world-budget 128 --mesh wall   world probes with an optional moving occluder (wall or triangulated OBJ)
//   --on 6 turns on another method (its place in lab::Method; the split cascades always are), once for each
//   --n 16 --light 1 --box 1 --boxalbedo 0.7 --contact 1 --balls 0 --place 0 --move 0 --part 0 --bright 4 --cascades 0 --gap 0 --refine 0 --parallax 1 --slack 0.003 --side 8
#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "Lab.h"
#include "RoomLayer.h"
#include "Shaders.h"
#include "StressLighting.h"
#include "engine/Application.h"
#include "engine/ImGuiLayer.h"

namespace {

lab::Settings gSettings;
bool gMeasure = false, gLockDoor = false;
int gCloseAt = -1;
lab::Scene    gScene;
int           gOn = 0;       // methods turned on whatever the size, a bit each
int           gBalls = -1;   // (-1: ten in the window, none in the bench: there is no exact answer with them)
int           gUpdates = 0;  // the bench's length (0: the settled updates and then 256 measured)
int           gMove = 0;  // the bench moves the box a step every this many updates (0: it stands)
std::string   gBench;
constexpr int kMeasured = 256;

GLFWwindow* Window() { return static_cast<GLFWwindow*>(se::Application::Get().GetWindow().GetNativeWindow()); }

uint32_t Program(const std::string& vert, const std::string& frag) {
    const uint32_t p = glCreateProgram();
    for (const auto& [type, text] : {std::pair{GL_VERTEX_SHADER, &vert}, std::pair{GL_FRAGMENT_SHADER, &frag}}) {
        const uint32_t s = glCreateShader(type);
        const char*    c = text->c_str();
        glShaderSource(s, 1, &c, nullptr), glCompileShader(s);
        int ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[1024];
            glGetShaderInfoLog(s, sizeof(log), nullptr, log), std::printf("SHADER FAILED: %s\n", log);
        }
        glAttachShader(p, s), glDeleteShader(s);
    }
    glLinkProgram(p);
    return p;
}

void SaveWindow(const std::string& path) {
    int w = 0, h = 0;
    glfwGetFramebufferSize(Window(), &w, &h);
    const int            row = (w * 3 + 3) & ~3;
    std::vector<uint8_t> rgb(static_cast<size_t>(row) * h);
    glReadBuffer(GL_FRONT);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());
    glReadBuffer(GL_BACK);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) std::swap(rgb[static_cast<size_t>(y) * row + x * 3], rgb[static_cast<size_t>(y) * row + x * 3 + 2]);
    uint8_t    head[54] = {'B', 'M'};
    const auto put      = [&](int at, uint32_t v) { for (int i = 0; i < 4; ++i) head[at + i] = static_cast<uint8_t>(v >> (8 * i)); };
    put(2, static_cast<uint32_t>(54 + rgb.size())), put(10, 54), put(14, 40), put(18, static_cast<uint32_t>(w)), put(22, static_cast<uint32_t>(h));
    head[26] = 1, head[28] = 24;
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(head), sizeof(head));
    out.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
}

class LabLayer : public se::Layer {
   public:
    LabLayer() : Layer("GI lab") {}

    void OnAttach() override {
        if (!ImGui::GetCurrentContext()) {  // (the application draws ImGui in Debug builds only)
            ownImGui_ = std::make_unique<se::ImGuiLayer>("gi_lab");
            ownImGui_->SetWindow(Window());
            ownImGui_->OnAttach();
        }
        ImGui::GetIO().IniFilename = nullptr;
        std::string       common = lab::kCommon;
        const std::string none   = "const int kBalls = 0;";
        show_ = Program(lab::kShowVert, common.replace(common.find(none), none.size(), "uniform int kBalls;") + lab::kShowFrag);
        if (gSettings.Stress || !gSettings.Mesh.vertices.empty()) meshShow_ = Program(lab::kShowVert, common + "\n#define WORLD_MESH\n" + (gSettings.Stress ? lab::kStressGeometry : lab::kWorldMesh) + lab::kShowFrag);
        glGenVertexArrays(1, &none_);
        base_ = gSettings, scene_ = gScene, wall_ = glm::vec3(base_.Albedo), box_ = glm::vec3(base_.BoxAlbedo), ball_ = glm::vec3(base_.BallAlbedo);
        for (int m = 0; m < lab::kMethods; ++m) on_[m] = m == lab::kSplitCascades || (gOn >> m & 1);
        while ((16 << sizeIndex_) < base_.N) ++sizeIndex_;
        if (!gBench.empty()) moveBox_ = moveLight_ = false;
        if (base_.Stress) {
            turn_ = {-0.58f, 0.26f};
            light_ = {1.0f, 0.95f, 0.87f};
            box_ = {0.68f, 0.24f, 0.24f};
            cycle_ = !gLockDoor;
            picked_ = lab::kSplitCascades;
        }
        Defaults();
        Build();
    }

    void OnDetach() override {
        labs_.clear();
        if (meshShow_) glDeleteProgram(meshShow_);
        glDeleteProgram(show_), glDeleteVertexArrays(1, &none_);
        if (ownImGui_) ownImGui_->OnDetach();
    }

    void OnUpdate(float dt) override {
        if (!gBench.empty()) {
            if (Main().Updates() < (gUpdates > 0 ? gUpdates : lab::Lab::kSettled + kMeasured)) {
                if (gMeasure && Main().Updates() == 5)
                    for (auto& l : labs_) l->SetSplitSampling(base_);  // exclude compilation and the delayed warm-up queries
                if (base_.Stress && Main().Updates() == gCloseAt) scene_.Opening = 0.0f;
                if (gMove > 0 && Main().Updates() % gMove == 0) ++scene_.Box;
                Step();
            } else Finish();
            return;
        }
        if (base_.Stress) {
            LiveUpdate(std::clamp(dt, 0.0f, 0.1f));
            return;
        }
        wait_ += dt * rate_;
        if ((running_ && wait_ >= 1.0f) || step_) {
            if (moveBox_ && (base_.Box || !base_.Mesh.vertices.empty()) && Main().Updates() % everyBox_ == 0) ++scene_.Box;
            if (moveLight_ && Main().Updates() % everyLight_ == 0) ++scene_.Light;
            Step(), wait_ = 0.0f;
        }
        step_ = false;
    }

    void OnRender() override {
        if (gMeasure) return;
        int w = 0, h = 0;
        glfwGetFramebufferSize(Window(), &w, &h);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDisable(GL_DEPTH_TEST), glDisable(GL_CULL_FACE), glDisable(GL_BLEND);
        if (ownImGui_) ownImGui_->Begin(), Draw(w, h), ownImGui_->End();
        glViewport(0, 0, w, h);
        glEnable(GL_DEPTH_TEST);
    }
    void OnImGuiRender() override {
        if (gMeasure) return;
        if (ownImGui_) return;
        int w = 0, h = 0;
        glfwGetFramebufferSize(Window(), &w, &h);
        Draw(w, h);
    }

   private:
    float     Brightest() const { return std::max(std::max(wall_.r, std::max(wall_.g, wall_.b)), 1e-3f); }
    lab::Lab& Main() const { return *labs_[of_[0]]; }
    int       Side() const { return base_.N; }
    // The exact answer takes a tenth of a second to work out at 16 texels a side and several at 32: only while
    // nothing moves (one worked out before is still used).
    bool CanExact() const { return !base_.Stress && Side() <= lab::Lab::kExactMost && base_.Balls == 0; }
    bool ExactNow() const { return CanExact() && (!gBench.empty() || (exact_ && !((moveBox_ && base_.Box) || moveLight_))); }

    void Defaults() {
        exact_ = Side() <= 16;  // (from 32 texels a side it is asked for in the panel)
        if (Side() > 128 && !(gOn >> lab::kPatchesMethod & 1)) on_[lab::kPatchesMethod] = false;  // (they cost most by far)
    }

    // A lab for each different part of the walls' and the box's colours: red, green and blue of one grey share one.
    void Build() {
        labs_.clear();
        std::vector<glm::vec3> made;
        for (int c = 0; c < 3; ++c) {
            const auto      part = [&](const glm::vec3& v) { return std::clamp(std::round(v[c] * 100.0f) / 100.0f, 0.0f, 0.95f); };
            const glm::vec3 a(part(wall_), base_.Box ? part(box_) : 0.0f, base_.Balls > 0 ? part(ball_) : 0.0f);
            size_t          k = 0;
            while (k < made.size() && made[k] != a) ++k;
            if (k == made.size()) {
                lab::Settings s = base_;
                s.Albedo = a.x, s.BoxAlbedo = a.y, s.BallAlbedo = a.z;
                made.push_back(a), labs_.push_back(std::make_unique<lab::Lab>(s));
            }
            of_[c] = static_cast<int>(k);
        }
        for (auto& l : labs_)
            for (int m = 0; m < lab::kMethods; ++m) l->SetOn(m, on_[m]);
        PlaceAll();
        scene_ = Main().Where();
        const float most = std::max(wall_.r, std::max(wall_.g, wall_.b));
        if (base_.Stress) {
            gain_ = 0.28f * static_cast<float>(Main().Count()) * Brightest() / base_.Glow;
            return;
        }
        gain_ = 0.35f * (1.0f - std::min(most, 0.95f)) * static_cast<float>(Main().Count()) / base_.Glow;
    }
    void PlaceAll() {
        for (auto& l : labs_) l->Place(scene_, ExactNow());
    }
    void Step() {
        PlaceAll();
        for (auto& l : labs_) l->Update();
    }

    // One picture in the box from at0, from the top left: of a method's light, or of the exact answer (-1).
    void Tile(ImVec2 at0, float w, float h, int method, bool solid, const char* name) {
        const float bar  = 22.0f, fit = solid ? w : std::min(w, (h - bar) * 4.0f / 3.0f), tall = solid ? h - bar : fit * 0.75f;
        const float left = at0.x + (w - fit) * 0.5f;
        glViewport(static_cast<int>(left), static_cast<int>(static_cast<float>(high_) - at0.y - bar - tall), static_cast<int>(fit), static_cast<int>(tall));
        const auto program = Main().ExtraGeometry(method) && meshShow_ ? meshShow_ : show_;
        glUseProgram(program);
        if (program == meshShow_) {
            if (base_.Stress) Main().BindStress(program);
            else Main().Get().Mesh.Bind(program, Main().Where().Box);
            glUniform4f(glGetUniformLocation(program, "uCamera"), eye_.x, eye_.y, eye_.z, base_.Stress && inside_ ? 0.68f * zoom_ : 0.0f);
        }
        const auto at = [&](const char* n) { return glGetUniformLocation(program, n); };
        const glm::vec3 lit = Main().Lit(), wall = wall_ / Brightest(), box = box_ / Brightest();
        glUniform1i(at("uN"), Side()), glUniform3fv(at("uLit"), 1, &lit.x), glUniform1i(at("uView"), method < 0 || (Main().ExtraGeometry(method) && view_ == 1) ? 0 : view_), glUniform1i(at("uSolid"), solid ? 1 : 0);
        glUniform1f(at("uGain"), gain_ * std::exp2(stops_)), glUniform1f(at("uRange"), range_ * 0.01f), glUniform1f(at("uAspect"), fit / tall);
        glUniform2f(at("uTurn"), turn_.x, turn_.y), glUniform1i(at("uHasWanted"), !Main().ExtraGeometry(method) && Main().WantedBuffer() ? 1 : 0);
        glUniform3fv(at("uBoxLo"), 1, &Main().BoxLo().x), glUniform3fv(at("uBoxHi"), 1, &Main().BoxHi().x);
        glUniform3fv(at("uLightColour"), 1, &light_.x), glUniform3fv(at("uWallColour"), 1, &wall.x), glUniform3fv(at("uBoxColour"), 1, &box.x);
        const uint32_t units[3] = {1, 9, 10};
        for (int c = 0; c < 3; ++c) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, units[c], method < 0 ? labs_[of_[c]]->WantedBuffer() : labs_[of_[c]]->Arrives(method));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, Main().ExactBuffer());
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, method < 0 ? Main().WantedBuffer() : Main().Before(method));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, Main().WantedBuffer());
        const lab::Lab& in = Main();
        glUniform1i(at("kBalls"), base_.Balls), glUniform1f(at("uScale"), 1.0f / Brightest()), glUniform3fv(at("uBallColour"), 1, &ball_.x);
        glUniform3f(at("uLook"), zoom_, pan_.x, pan_.y), glUniform1i(at("uApart"), method >= 0 && in.Lights(method) ? 1 : 0);
        if (base_.Balls > 0 && method >= 0) {
            glm::vec3 lo(1e9f), hi(-1e9f);
            for (int i = 0; i < base_.Balls; ++i) {
                const glm::vec4 b = in.Ball(i);
                glUniform4fv(at(("uBall[" + std::to_string(i) + "]").c_str()), 1, &b.x);
                lo = glm::min(lo, glm::vec3(b) - b.w), hi = glm::max(hi, glm::vec3(b) + b.w);
            }
            glUniform3fv(at("uBallLo"), 1, &lo.x), glUniform3fv(at("uBallHi"), 1, &hi.x);
            const uint32_t leaves[3] = {0, 11, 12}, bright[3] = {8, 13, 14};
            for (int c = 0; c < 3; ++c)
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, leaves[c], labs_[of_[c]]->Leaves(method)), glBindBufferBase(GL_SHADER_STORAGE_BUFFER, bright[c], labs_[of_[c]]->Bright(method));
        }
        glBindVertexArray(none_);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        const ImVec2 origin = ImGui::GetMainViewport()->Pos;  // (ImGui counts from the desktop's corner)
        ImGui::GetBackgroundDrawList()->AddText({origin.x + left + 4.0f, origin.y + at0.y + 4.0f}, IM_COL32(225, 225, 225, 255), name);
    }

    void LiveUpdate(float dt) {
        if (inside_ && glfwGetWindowAttrib(Window(), GLFW_FOCUSED) && !ImGui::GetIO().WantCaptureKeyboard) {
            const auto key = [](int k) { return glfwGetKey(Window(), k) == GLFW_PRESS ? 1.0f : 0.0f; };
            const glm::vec3 forward(-std::sin(turn_.x), 0, -std::cos(turn_.x)), right(-forward.z, 0, forward.x);
            glm::vec3 motion = forward * (key(GLFW_KEY_W) - key(GLFW_KEY_S)) + right * (key(GLFW_KEY_D) - key(GLFW_KEY_A));
            motion.y = key(GLFW_KEY_E) - key(GLFW_KEY_Q);
            motion *= dt * 0.33f / std::max(1.0f, glm::length(motion));
            lab::StressScene room;
            room.Place(scene_.Opening);
            for (int axis = 0; axis < 3; ++axis) {
                glm::vec3 next = eye_;
                next[axis] = std::clamp(next[axis] + motion[axis], 0.015f, 0.985f);
                if (room.Distance(next) < 0.012f) continue;
                const glm::vec3 p = next * static_cast<float>(Side());
                if (base_.Box && glm::distance(p, glm::clamp(p, Main().BoxLo(), Main().BoxHi())) < 0.012f * Side()) continue;
                bool clear = true;
                for (int i = 0; i < base_.Balls; ++i) {
                    const auto b = Main().Ball(i);
                    if (glm::distance(p, glm::vec3(b)) < b.w + 0.012f * Side()) clear = false;
                }
                if (clear) eye_ = next;
            }
        }
        if (!running_ && !step_) return;
        const float elapsed = step_ ? 1.0f / 60.0f : dt;
        if (moveBox_) scene_.Phase = std::fmod(scene_.Phase + elapsed * 0.85f, 6.2831853f);
        if (cycle_) {
            doorTime_ = std::fmod(doorTime_ + elapsed * 0.60f, 6.2831853f);
            scene_.Opening = std::clamp(0.5f + 0.72f * std::cos(doorTime_), 0.0f, 1.0f);
        }
        // Keep a clear exit if the animated shutter closes while the eye is crossing it.
        if (std::abs(eye_.x - 0.5f) < 0.025f && eye_.z > 0.34f && eye_.z < 0.66f)
            scene_.Opening = std::max(scene_.Opening, std::min(1.0f, (eye_.y + 0.02f) / 0.52f));
        Step();
        step_ = false;
    }

    void LiveView(int w, int h) {
        const ImGuiIO& io = ImGui::GetIO();
        if (!io.WantCaptureMouse) {
            if (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) {
                turn_.x -= io.MouseDelta.x * 0.005f;
                turn_.y = std::clamp(turn_.y + io.MouseDelta.y * 0.005f, -1.5f, 1.5f);
            }
            zoom_ = std::clamp(zoom_ * std::pow(0.9f, io.MouseWheel), 0.35f, 1.5f);
        }
        Tile({0, 0}, static_cast<float>(w), static_cast<float>(h), lab::kSplitCascades, true, "Split RC   /   Two rooms");
        ImGui::SetNextWindowPos({12, 32}, ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowBgAlpha(0.87f);
        if (ImGui::Begin("Split RC", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::PushID("split");
            ImGui::PushItemWidth(155.0f);
            const int method = lab::kSplitCascades;
            int cascades = Main().Cascades(method), gap = Main().Gap();
            ImGui::Text("%.1f FPS   |   %.2f ms/frame", io.Framerate, 1000.0f / std::max(io.Framerate, 1.0f));
            const char* levels[] = {"16 rays / probe", "64 rays / probe", "144 rays / probe", "256 rays / probe"};
            int qualityIndex = base_.ProbeGrid - 1;
            bool changed = ImGui::Combo("Split RC quality", &qualityIndex, levels, 4);
            if (changed) base_.ProbeGrid = qualityIndex + 1;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Samples per directional bin: %d. Contact rays are separate.", base_.ProbeGrid * base_.ProbeGrid);
            if (ImGui::BeginCombo("Cascades", std::to_string(cascades).c_str())) {
                for (int n = 1; n <= 4; ++n) {
                    ImGui::PushID(n);
                    if (ImGui::Selectable(std::to_string(n).c_str(), n == cascades)) cascades = n;
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            if (ImGui::BeginCombo("Probe spacing", (std::to_string(gap) + " texels").c_str())) {
                for (int n = 1; n <= Main().MostGap(); n *= 2) {
                    ImGui::PushID(n);
                    if (ImGui::Selectable((std::to_string(n) + " texels").c_str(), n == gap)) gap = n;
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            changed |= ImGui::SliderFloat("First range", &base_.FirstRange, 0.5f, 4.0f, "%.2f x spacing", ImGuiSliderFlags_AlwaysClamp);
            ImGui::Text("First interval: %.2f texels", gap * base_.FirstRange);
            ImGui::SeparatorText("Contact shadows");
            ImGui::BeginDisabled(gap == 1);
            changed |= ImGui::Checkbox("Enabled", &base_.Contact);
            ImGui::BeginDisabled(!base_.Contact);
            changed |= ImGui::SliderFloat("Radius", &base_.ContactRadius, 1.0f, 6.0f, "%.2f cells", ImGuiSliderFlags_AlwaysClamp);
            const char* rays[] = {"16", "64", "144", "256"};
            int quality = base_.ContactGrid - 1;
            if (ImGui::Combo("Rays per cell", &quality, rays, 4)) base_.ContactGrid = quality + 1, changed = true;
            ImGui::EndDisabled();
            ImGui::EndDisabled();
            if (gap == 1) ImGui::TextDisabled("Contact needs spacing above 1 texel.");
            if (ImGui::Button("Reset Split RC")) {
                cascades = Side() >= 64 ? 4 : 3;
                gap = std::min(4, Main().MostGap());
                base_.Contact = true;
                base_.FirstRange = 1.5958f;
                base_.ContactRadius = 3.0f;
                base_.ProbeGrid = 1;
                base_.ContactGrid = 2;
                changed = true;
            }
            if (cascades != Main().Cascades(method) || gap != Main().Gap()) {
                base_.Cascades = cascades;
                base_.Gap = gap;
                Build();
            } else if (changed) {
                for (auto& l : labs_) l->SetSplitSampling(base_);
            }
            if (base_.Contact && gap > 1) {
                for (const auto& mark : Main().Times())
                    if (mark.Name == "Split cascades: near surfaces") ImGui::Text("Contact GPU average: %.3f ms", mark.Ms);
            }
            ImGui::SeparatorText("Colours");
            ImGui::PushID("materials");
            ImGui::ColorEdit3("Light", &light_.x, ImGuiColorEditFlags_NoInputs);
            bool edited = ImGui::ColorEdit3("Walls", &wall_.x, ImGuiColorEditFlags_NoInputs);
            if (base_.Box) edited |= ImGui::ColorEdit3("Box", &box_.x, ImGuiColorEditFlags_NoInputs);
            if (base_.Balls > 0) edited |= ImGui::ColorEdit3("Balls", &ball_.x, ImGuiColorEditFlags_NoInputs);
            coloursPending_ |= edited;
            if (coloursPending_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                coloursPending_ = false;
                Build();
            }
            ImGui::SliderFloat("Exposure", &stops_, -3.0f, 4.0f, "%+.1f EV");
            ImGui::PopID();
            ImGui::PopItemWidth();
            ImGui::PopID();
        }
        ImGui::End();
    }

    void Draw(int w, int h) {
        high_ = h;
        if (base_.Stress && gBench.empty()) {
            if (w > 0 && h > 24) LiveView(w, h);
            return;
        }
        std::vector<int> tiles;
        if (Main().HasExact()) tiles.push_back(-1);
        for (int m = 0; m < lab::kMethods; ++m)
            if (on_[m]) tiles.push_back(m);
        const int   from  = picked_ >= 0 && on_[picked_] ? picked_ : Main().HasExact() ? -1 : tiles.empty() ? -2 : tiles[0];
        const int   count = static_cast<int>(tiles.size()) + (from > -2 ? 1 : 0), cols = count <= 4 ? 2 : 3, rows = std::max((count + cols - 1) / cols, 1);
        const float side = 470.0f, tw = (static_cast<float>(w) - side) / static_cast<float>(cols), th = static_cast<float>(h) / static_cast<float>(rows);
        const auto  box = [&](int i) { return ImVec2(side + static_cast<float>(i % cols) * tw, static_cast<float>(i / cols) * th); };
        for (size_t i = 0; i < tiles.size(); ++i) Tile(box(static_cast<int>(i)), tw, th, tiles[i], false, tiles[i] < 0 ? "Exact answer" : lab::kNames[tiles[i]]);
        if (from > -2) {
            char name[128];
            std::snprintf(name, sizeof(name), "%s, seen from outside (drag: turn, wheel: zoom, right drag: move)", from < 0 ? "Exact answer" : lab::kNames[from]);
            Tile(box(static_cast<int>(tiles.size())), tw, th, from, true, name);
        }
        const ImGuiIO& io = ImGui::GetIO();
        if (!io.WantCaptureMouse && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f))
            turn_.x -= io.MouseDelta.x * 0.01f, turn_.y = std::clamp(turn_.y + io.MouseDelta.y * 0.01f, -1.5f, 1.5f);
        if (!io.WantCaptureMouse) {
            zoom_ = std::clamp(zoom_ * std::pow(0.9f, io.MouseWheel), 0.05f, 1.5f);
            if (ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0.0f)) pan_.x -= io.MouseDelta.x * 0.0015f * zoom_, pan_.y += io.MouseDelta.y * 0.0015f * zoom_;
        }
        Panel(side, static_cast<float>(h));
    }

    void Panel(float w, float h) {
        ImGui::SetNextWindowViewport(ImGui::GetMainViewport()->ID);
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->Pos), ImGui::SetNextWindowSize({w, h});
        ImGui::Begin("GI lab", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse);
        bool placed = false;

        ImGui::SeparatorText("Room");
        ImGui::PushID("room");
        char label[32];
        std::snprintf(label, sizeof(label), "%d x %d texels", 16 << sizeIndex_, 16 << sizeIndex_);
        ImGui::SliderInt("Face", &sizeIndex_, 0, 6, label, ImGuiSliderFlags_AlwaysClamp);
        if (ImGui::IsItemDeactivatedAfterEdit() && (16 << sizeIndex_) != Side()) {
            base_.N = 16 << sizeIndex_, base_.Gap = 0;
            Defaults(), Build();
        }
        double mb = 0.0;
        for (auto& l : labs_) mb += l->Megabytes();
        ImGui::Text("%.0f MB on the GPU, %d cascades before the cache", mb, Main().Cascades(lab::kCascadesCache));
        ImGui::ColorEdit3("Walls", &wall_.x, ImGuiColorEditFlags_NoInputs);
        if (ImGui::IsItemDeactivatedAfterEdit()) Build();
        ImGui::SameLine(), ImGui::TextUnformatted("(each different part: one more room to light)");
        ImGui::PopID();

        ImGui::SeparatorText("Light");
        ImGui::PushID("light");
        ImGui::ColorEdit3("Colour", &light_.x, ImGuiColorEditFlags_NoInputs);
        placed |= ImGui::SliderInt("Side, texels", &scene_.Size, 1, Side() / 2, "%d", ImGuiSliderFlags_AlwaysClamp);
        placed |= ImGui::SliderInt("Place", &scene_.Light, 0, lab::Lab::kSteps - 1, "%d", ImGuiSliderFlags_AlwaysClamp);
        placed |= ImGui::Checkbox("Move round", &moveLight_);
        ImGui::SameLine(), ImGui::SetNextItemWidth(150.0f);
        ImGui::SliderInt("updates a step", &everyLight_, 1, 16);
        ImGui::PopID();

        ImGui::SeparatorText("Box");
        ImGui::PushID("box");
        if (ImGui::Checkbox("In the room", &base_.Box)) Build();
        if (base_.Box || !base_.Mesh.vertices.empty()) {
            ImGui::SameLine(), ImGui::ColorEdit3("Colour", &box_.x, ImGuiColorEditFlags_NoInputs);
            if (ImGui::IsItemDeactivatedAfterEdit()) Build();
            placed |= ImGui::SliderInt("Place", &scene_.Box, 0, lab::Lab::kSteps - 1, "%d", ImGuiSliderFlags_AlwaysClamp);
            placed |= ImGui::Checkbox("Move round", &moveBox_);
            ImGui::SameLine(), ImGui::SetNextItemWidth(150.0f);
            ImGui::SliderInt("updates a step", &everyBox_, 1, 16);
        }
        ImGui::PopID();
        if (placed) PlaceAll();

        ImGui::SeparatorText("PBR balls");
        ImGui::PushID("balls");
        bool balls = base_.Balls > 0;
        if (ImGui::Checkbox("In the room", &balls)) base_.Balls = balls ? 10 : 0, Build();
        if (balls) {
            ImGui::SameLine(), ImGui::ColorEdit3("Colour", &ball_.x, ImGuiColorEditFlags_NoInputs);
            if (ImGui::IsItemDeactivatedAfterEdit()) Build();
            ImGui::TextUnformatted("On the floor: plastic. Above: metal.\nRoughness from left: 0.05, 0.29, 0.53, 0.76, 1.");
        }
        ImGui::PopID();

        ImGui::SeparatorText("Updates");
        if (ImGui::Button("Restart"))
            for (auto& l : labs_) l->Restart();
        ImGui::SameLine();
        if (ImGui::Button(running_ ? "Pause" : "Run")) running_ = !running_;
        ImGui::SameLine();
        if (ImGui::Button("One update")) running_ = false, step_ = true;
        ImGui::SameLine();
        ImGui::Text("update %d", Main().Updates());
        ImGui::SliderFloat("a second", &rate_, 1.0f, 60.0f, "%.0f");

        ImGui::SeparatorText("Pictures");
        ImGui::RadioButton("Light", &view_, 0), ImGui::SameLine();
        ImGui::RadioButton("Error", &view_, 1), ImGui::SameLine();
        ImGui::RadioButton("Change since last update", &view_, 2);
        if (view_ == 0) ImGui::SliderFloat("Exposure", &stops_, -4.0f, 6.0f, "%+.1f stops");
        else {
            ImGui::SliderFloat("Full colour at", &range_, 1.0f, 100.0f, "%.0f %%");
            ImGui::TextUnformatted("Blue: too dark. Red: too bright. White: right.");
        }
        if (ImGui::BeginCombo("From outside", picked_ < 0 ? "Exact answer" : lab::kNames[picked_])) {
            for (int m = -1; m < lab::kMethods; ++m)
                if ((m < 0 || on_[m]) && ImGui::Selectable(m < 0 ? "Exact answer" : lab::kNames[m], m == picked_)) picked_ = m;
            ImGui::EndCombo();
        }

        ImGui::SeparatorText("Methods");
        if (CanExact() && ImGui::Checkbox(Side() > 16 ? "Exact answer (takes seconds to work out)" : "Exact answer", &exact_)) Build();
        if (Main().MostGap() > 1) {
            int gap = 0, most = 0;
            while ((1 << gap) < Main().Gap()) ++gap;
            while ((1 << most) < Main().MostGap()) ++most;
            std::snprintf(label, sizeof(label), "%d texels", 1 << gap);
            if (ImGui::SliderInt("Cascade probe every", &gap, 0, most, label, ImGuiSliderFlags_AlwaysClamp)) base_.Gap = 1 << gap, Build();
            if (Main().Gap() > 1 && ImGui::Checkbox("Contact shadows (finer cells near surfaces)", &base_.Contact)) Build();
        }
        const bool exact = Main().HasExact();
        if (!exact) {
            if (!CanExact()) ImGui::TextWrapped("No exact answer above %d texels a side, or with the balls in: the error shown is against Patches, when it is on. No numbers.", lab::Lab::kExactMost);
            else ImGui::TextWrapped("The exact answer, when asked for, is worked out while nothing moves. Without it the error shown is against Patches, when it is on.");
        }
        if (on_[lab::kWorld]) {
            ImGui::PushID("world");
            bool changed = ImGui::SliderInt("Probes per channel", &base_.WorldBudget, 0, lab::WorldProbes::kCapacity);
            changed |= ImGui::SliderFloat("Cache target (ms/channel)", &base_.CacheMs, 0.0f, 8.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            changed |= ImGui::SliderFloat3("Clipmap focus", &base_.Focus.x, 0.0f, 1.0f);
            if (changed)
                for (auto& l : labs_) l->SetWorld(base_.WorldBudget, base_.Focus, base_.CacheMs);
            const auto& world = Main().World();
            ImGui::Text("%d / %d valid, %d cache rays per channel", world.valid, world.count, world.batch * lab::WorldProbes::kDirections);
            if (base_.CacheMs > 0.0f) ImGui::Text("Last cache dispatch %.3f ms", world.lastMs);
            if (Main().ExtraGeometry(lab::kWorld)) ImGui::TextWrapped("Extra occluders affect World probes only. No exact comparison for this tile.");
            ImGui::PopID();
        }
        if (ImGui::BeginTable("numbers", exact ? 8 : 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
            for (const char* c : {"", "noise", "error", "worst", "uneven", "light", "reads", "ms"})
                if (exact || !c[0] || c[0] == 'm') ImGui::TableSetupColumn(c);
            ImGui::TableHeadersRow();
            for (int m = 0; m < lab::kMethods; ++m) {
                ImGui::PushID(m);
                ImGui::TableNextRow(), ImGui::TableNextColumn();
                if (ImGui::Checkbox(lab::kNames[m], &on_[m]))
                    for (auto& l : labs_) l->SetOn(m, on_[m]);
                const lab::Report r = Main().Measure(m);
                for (double v : {r.Noise, r.Error, r.Worst, r.Uneven, r.Energy}) {
                    if (!exact) break;
                    ImGui::TableNextColumn();
                    if (r.Over < 2) ImGui::TextUnformatted("-");
                    else ImGui::Text("%.1f", v);
                }
                if (exact && on_[m]) ImGui::TableNextColumn(), ImGui::Text("%.0f", r.Reads);
                if (on_[m]) ImGui::TableNextColumn(), ImGui::Text("%.2f", r.Ms);
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (exact)
            ImGui::TextWrapped("In %% of the exact light, from update %d on.\nnoise: a texel's change from update to update.\nerror: of what an update shows.\nworst: the texel furthest off.\n"
                               "uneven: error between neighbours (blotches).\nlight: all of it, 100 is right.\nreads: rays or patches a texel an update.\nms: on the GPU, an update.", lab::Lab::kSettled);
        else ImGui::TextUnformatted("ms: on the GPU, an update.");
        ImGui::End();
    }

    void Finish() {
        if (gMeasure) {
            // Read back only after the last update. Face 3 and the steps are entirely in the second room.
            const int n = Side();
            std::vector<float> values(n * n);
            double peak = 0.0, total = 0.0, stairs = 0.0, lit = 0.0;
            double ms = 0.0;
            for (const auto& l : labs_) {
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, l->Arrives(lab::kSplitCascades));
                const auto sample = [&](int first, int count, double& sum, double& maximum) {
                    values.resize(count);
                    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, first * sizeof(float), count * sizeof(float), values.data());
                    for (double v : values) {
                        if (!std::isfinite(v)) maximum = 1e30;
                        sum += v;
                        maximum = std::max(maximum, std::abs(v));
                    }
                };
                double unused = 0.0;
                sample(2 * n * n, n * n, lit, unused);
                sample(3 * n * n, n * n, total, peak);
                const int perPart = lab::StressScene::kCells / lab::StressScene::kParts;
                sample(l->Count() + base_.Balls * 512 + 4 * perPart, 3 * perPart, stairs, peak);
                ms += l->Measure(lab::kSplitCascades).Ms;
            }
            std::printf("MEASURE rays=%d opening=%.2f left=%.6g right=%.6g steps=%.6g peak=%.6g gpu=%.3f ms\n",
                        16 * base_.ProbeGrid * base_.ProbeGrid, scene_.Opening, lit, total, stairs, peak, ms);
            std::fflush(stdout);
            se::Application::Get().Close();
            return;
        }
        static const char* const kViews[3] = {"light", "error", "change"};
        if (frames_ == 0) Print();
        // (a view set now is on the screen a few frames later)
        if (frames_ % 4 == 3) SaveWindow(gBench + "_" + kViews[view_] + ".bmp"), ++view_;
        ++frames_;
        if (view_ == 3) view_ = 2, se::Application::Get().Close();
    }

    void Print() const {
        const lab::Settings& s = Main().Get();
        std::printf("## light %d x %d, box %s, moving a step every %d updates\n", scene_.Size, scene_.Size, s.Box ? "in" : "out", gMove);
        std::printf("## cube %d, albedo %.2f, exact energy %.6f\n%-18s%8s%8s%8s%8s%8s%8s%8s%8s%9s\n", s.N, s.Albedo, Main().ExactEnergy(), "## %", "noise", "error", "fixed", "worst",
                    "uneven", "light", "settle", "reads", "gpu ms");
        for (int m = 0; m < lab::kMethods; ++m) {
            if (!on_[m]) continue;
            const lab::Report r = Main().Measure(m);
            if (Main().ExtraGeometry(m)) {
                std::printf("%s: extra occluders, no reference, %.4f ms\n", lab::kNames[m], r.Ms);
                continue;
            }
            std::printf("%-18s%8.2f%8.2f%8.2f%8.2f%8.2f%8.2f%8d%8.1f%9.4f\n", lab::kNames[m], r.Noise, r.Error, r.Fixed, r.Worst, r.Uneven, r.Energy, r.Settle, r.Reads, r.Ms);
        }
        for (const auto& t : Main().Times()) std::printf("## ms %-44s%10.3f\n", t.Name.c_str(), t.Ms);
        std::fflush(stdout);
    }

    std::vector<std::unique_ptr<lab::Lab>> labs_;
    int                                    of_[3] = {0, 0, 0};  // the lab of the red, the green and the blue light
    lab::Settings                          base_;
    lab::Scene                             scene_;
    glm::vec3                              light_{1.0f}, wall_{0.7f}, box_{0.7f}, ball_{0.7f};
    bool                                   on_[lab::kMethods]{};
    std::unique_ptr<se::ImGuiLayer>        ownImGui_;
    uint32_t                               show_ = 0, meshShow_ = 0, none_ = 0;
    int                                    view_ = 0, picked_ = -1, high_ = 0, frames_ = 0, sizeIndex_ = 0, everyBox_ = 2, everyLight_ = 2;
    float                                  rate_ = 8.0f, wait_ = 0.0f, stops_ = 0.0f, gain_ = 1.0f, range_ = 20.0f;
    bool                                   exact_ = true, running_ = true, step_ = false, moveBox_ = true, moveLight_ = false;
    glm::vec3 eye_{0.19f, 0.34f, 0.93f};
    bool inside_ = true, cycle_ = true, coloursPending_ = false;
    float doorTime_ = 0.0f;
    ImVec2                                 turn_{0.4f, 0.3f}, pan_{0.0f, 0.0f};  // from a little above: the floor and two walls
    float                                  zoom_ = 1.0f;
};

}  // namespace

int main(int argc, char** argv) {
    bool sized = false, lightSet = false, rooms = true;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string key = argv[i];
        const char*       v   = argv[i + 1];
        if (key == "--bench") gBench = v;
        else if (key == "--close-at") gCloseAt = std::max(0, std::atoi(v));
        else if (key == "--first-range" || key == "--contact-radius") {
            const float value = static_cast<float>(std::atof(v));
            if (!std::isfinite(value)) return 1;
            if (key == "--first-range") room::gOptions.First = gSettings.FirstRange = std::clamp(value, 0.5f, 4.0f);
            else gSettings.ContactRadius = std::clamp(value, 1.0f, 6.0f);
        } else if (key == "--contact-rays") {
            const int rays = std::atoi(v);
            if (rays != 16 && rays != 64 && rays != 144 && rays != 256) return 1;
            gSettings.ContactGrid = rays == 16 ? 1 : rays == 64 ? 2 : rays == 144 ? 3 : 4;
        } else if (key == "--probe-rays") {
            const int rays = std::atoi(v);
            if (rays != 16 && rays != 64 && rays != 144 && rays != 256) return 1;
            gSettings.ProbeGrid = rays == 16 ? 1 : rays == 64 ? 2 : rays == 144 ? 3 : 4;
        } else if (key == "--door") {
            const float opening = static_cast<float>(std::atof(v));
            if (!std::isfinite(opening)) return 1;
            gLockDoor = true;
            room::gOptions.Door = gScene.Opening = std::clamp(opening, 0.0f, 1.0f);
        } else if (key == "--measure") {
            gMeasure = true;
            gBench = "measure";
            gUpdates = std::clamp(std::atoi(v), 12, 512);
        } else if (key == "--scene") rooms = std::string(v) == "rooms", gSettings.Stress = std::string(v) == "stress";
        else if (key == "--shot") room::gOptions.Shot = v;
        else if (key == "--close") room::gOptions.Close = static_cast<float>(std::atof(v));
        else if (key == "--paths") room::gOptions.Paths = std::max(std::atoi(v), 0);
        else if (key == "--view") room::gOptions.View = std::clamp(std::atoi(v), 0, 4);
        else if (key == "--glow") room::gOptions.Glow = static_cast<float>(std::atof(v));
        else if (key == "--torch") room::gOptions.Torch = static_cast<float>(std::atof(v));
        else if (key == "--lamp") room::gOptions.Lamp = static_cast<float>(std::atof(v));
        else if (key == "--ghost") room::gOptions.Ghost = v;
        else if (key == "--world") room::gOptions.World = std::atoi(v) != 0;
        else if (key == "--truth") room::gOptions.Truth = v;
        else if (key == "--frames") room::gOptions.Frames = std::clamp(std::atoi(v), 1, 2000);
        else if (key == "--world-set") room::gOptions.Set = v;
        else if (key == "--eye") {  // x,y,z,yaw,pitch
            room::Eye& eye = room::gOptions.At;
            room::gOptions.AtEye = std::sscanf(v, "%f,%f,%f,%f,%f", &eye.At.x, &eye.At.y, &eye.At.z, &eye.Yaw, &eye.Pitch) == 5;
            if (!room::gOptions.AtEye) return 1;
        } else if (key == "--texels") room::gOptions.Texels = std::atoi(v);
        else if (key == "--every") room::gOptions.Every = std::atoi(v) >= 4 ? 4 : std::max(std::atoi(v), 1);
        else if (key == "--show") room::gOptions.Part = std::clamp(std::atoi(v), 0, 2);
        else if (key == "--n") gSettings.N = std::clamp(std::atoi(v), 16, 1024), sized = true;
        else if (key == "--balls") gBalls = std::clamp(std::atoi(v), 0, 10);
        else if (key == "--side") gSettings.Side = std::atoi(v);
        else if (key == "--light") gScene.Size = std::max(std::atoi(v), 1), lightSet = true;
        else if (key == "--box") gSettings.Box = std::atoi(v) != 0;
        else if (key == "--boxalbedo") gSettings.BoxAlbedo = static_cast<float>(std::atof(v));
        else if (key == "--contact") gSettings.Contact = std::atoi(v) != 0;
        else if (key == "--place") gScene.Box = std::atoi(v);
        else if (key == "--move") gMove = std::atoi(v);
        else if (key == "--updates") gUpdates = std::atoi(v), gSettings.Timed = true;
        else if (key == "--on") {
            const int method = std::atoi(v);
            if (method >= 0 && method < lab::kMethods) gOn |= 1 << method;
        } else if (key == "--world-budget") gSettings.WorldBudget = std::clamp(std::atoi(v), 0, lab::WorldProbes::kCapacity);
        else if (key == "--cache-ms") {
            const float ms = static_cast<float>(std::atof(v));
            gSettings.CacheMs = std::isfinite(ms) ? std::clamp(ms, 0.0f, 8.0f) : 0.0f;
        } else if (key == "--mesh") {
            if (std::string(v) == "wall") gSettings.Mesh.Wall();
            else if (!gSettings.Mesh.Load(v)) {
                std::fprintf(stderr, "Expected triangulated OBJ in [0,1], up to 48 triangles: %s\n", v);
                return 1;
            }
            gOn |= 1 << lab::kWorld;
        }
        else if (key == "--cascades") gSettings.Cascades = std::clamp(std::atoi(v), 1, 4);
        else if (key == "--gap") gSettings.Gap = std::max(std::atoi(v), 0);
        else if (key == "--bright") gSettings.Bright = static_cast<float>(std::atof(v));
        else if (key == "--part") gSettings.Part = std::atoi(v);
        else if (key == "--refine") gSettings.Refine = std::atoi(v) != 0;
        else if (key == "--parallax") gSettings.Parallax = std::atoi(v) != 0;
        else if (key == "--slack") gSettings.Slack = static_cast<float>(std::atof(v));
    }
    gSettings.Balls = gBalls >= 0 ? gBalls : gBench.empty() ? 10 : 0;
    if (gBench.empty() && !sized) gSettings.N = 256;  // (the balls are a texel across in a room of 16)
    int side = 16;  // (a power of two)
    while (side * 2 <= gSettings.N) side *= 2;
    if (gSettings.Stress) {
        if (gOn || !gSettings.Mesh.vertices.empty()) {
            std::fprintf(stderr, "The stress preset runs Split RC alone. Omit --mesh and --on.\n");
            return 1;
        }
        if (!sized) side = 128;
        if (!lightSet) gScene.Size = std::max(2, side / 6);
        if (gBalls < 0) gSettings.Balls = 5;
        if (gSettings.Gap == 0) gSettings.Gap = std::min(4, side / 16);
    }
    if (gMeasure && (!gSettings.Stress || gSettings.Timed)) return 1;
    gSettings.N = side;
#ifdef _WIN32
    _putenv_s("SE_GFX", "gl");  // the lab calls OpenGL itself
#endif
    rooms &= gBench.empty() && gOn == 0;
    const bool shots = rooms && !room::gOptions.Shot.empty();
    if ((shots || !gBench.empty()) && glfwInit()) {
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE), glfwWindowHint(GLFW_FOCUSED, GLFW_FALSE), glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
    }
    se::Application app({.Name = "GI lab", .WindowWidth = 1600, .WindowHeight = 900, .WindowDecorated = true, .VSync = false, .StartMaximized = false});
    if (shots || !gBench.empty()) {
        int           monitors = 0, x = 0, y = 0;
        GLFWmonitor** all      = glfwGetMonitors(&monitors);
        if (monitors > 1) glfwGetMonitorWorkarea(all[1], &x, &y, nullptr, nullptr), glfwSetWindowPos(Window(), x + 40, y + 60);
        if (!gMeasure) glfwShowWindow(Window());
    }
    if (rooms) app.PushLayer<room::RoomLayer>();
    else app.PushLayer<LabLayer>();
    return app.Run();
}
