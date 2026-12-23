#include "RoomLayer.h"

#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "engine/Application.h"

namespace room {

Options gOptions;

namespace {

GLFWwindow* Window() { return static_cast<GLFWwindow*>(se::Application::Get().GetWindow().GetNativeWindow()); }

// Views for the pictures: the whole first room, its table and balls, the stairs, the balls of the dark room, the box.
const Eye kViews[] = {{{0.19f, 0.34f, 0.93f}, -0.58f, 0.26f}, {{0.40f, 0.33f, 0.62f}, 0.44f, 0.30f}, {{0.54f, 0.36f, 0.62f}, -0.84f, 0.40f}, {{0.60f, 0.20f, 0.50f}, -0.325f, 0.33f}, {{0.20f, 0.17f, 0.86f}, -0.62f, 0.42f}};
constexpr int kShots = static_cast<int>(std::size(kViews));
constexpr int kSteps = 160;
constexpr float kTorch = 3.0f;

// The bound framebuffer, from the bottom row up as a BMP keeps it.
void Save(const std::string& path, int w, int h) {
    const int            row = (w * 3 + 3) & ~3;
    std::vector<uint8_t> bgr(static_cast<size_t>(row) * h);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, w, h, GL_BGR, GL_UNSIGNED_BYTE, bgr.data());
    uint8_t    head[54] = {'B', 'M'};
    const auto put      = [&](int at, uint32_t v) { for (int i = 0; i < 4; ++i) head[at + i] = static_cast<uint8_t>(v >> (8 * i)); };
    put(2, static_cast<uint32_t>(54 + bgr.size())), put(10, 54), put(14, 40), put(18, static_cast<uint32_t>(w)), put(22, static_cast<uint32_t>(h));
    head[26] = 1, head[28] = 24;
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(head), sizeof(head));
    out.write(reinterpret_cast<const char*>(bgr.data()), static_cast<std::streamsize>(bgr.size()));
}

}  // namespace

void RoomLayer::OnAttach() {
    if (!ImGui::GetCurrentContext()) {  // (the application draws ImGui in Debug builds only)
        ownImGui_ = std::make_unique<se::ImGuiLayer>("two_rooms");
        ownImGui_->SetWindow(Window());
        ownImGui_->OnAttach();
    }
    ImGui::GetIO().IniFilename = nullptr;
    light_ = std::make_unique<RoomLight>(gOptions.Texels);
    light_->Every = gOptions.Every, light_->First = gOptions.First, light_->Close = gOptions.Close, light_->Marks.On = true;
    stops_ = gOptions.Stops, part_ = gOptions.Part;
    light_->World = gOptions.World, light_->Grid.Count = !gOptions.Shot.empty();
    auto& grid = light_->Grid.Config();
    grid.Smallest = 0.008f;  // (a room is 5 m wide, and 1 here)
    std::istringstream set(gOptions.Set);
    for (std::string one; std::getline(set, one, ',');) {
        const size_t      at = one.find('=');
        const std::string name = one.substr(0, at);
        const float       v = at == std::string::npos ? 0.0f : std::strtof(one.c_str() + at + 1, nullptr);
        if (name == "cell") grid.CellPixels = v;
        else if (name == "smallest") grid.Smallest = v;
        else if (name == "first") grid.First = v;
        else if (name == "apart") grid.Apart = static_cast<int>(v);
        else if (name == "second") grid.Second = static_cast<int>(v);
        else if (name == "kept") grid.Kept = v;
        else if (name == "life") grid.Life = static_cast<int>(v);
        else if (name == "walls") light_->Walls = v != 0.0f;
        else std::printf("No setting named %s\n", name.c_str());
    }
    if (gOptions.Door >= 0.0f) door_ = false, light_->Rooms.Opening = gOptions.Door;
    if (gOptions.View >= 0) eye_ = kViews[gOptions.View % kShots];
    if (gOptions.AtEye) eye_ = gOptions.At;
    light_->Rooms.Glow = gOptions.Glow, light_->Rooms.Torch = gOptions.Torch, light_->Rooms.LampShare = gOptions.Lamp;
    lit_ = gOptions.Lamp > 0.0f, torch_ = gOptions.Torch > 0.0f;
}

void RoomLayer::OnDetach() {
    light_.reset();
    if (ownImGui_) ownImGui_->OnDetach();
}

float RoomLayer::Exposure() const { return std::exp2(stops_ - 0.6f); }

void RoomLayer::Walk(float dt) {
    if (!glfwGetWindowAttrib(Window(), GLFW_FOCUSED) || ImGui::GetIO().WantCaptureKeyboard) return;
    const auto      key = [](int k) { return glfwGetKey(Window(), k) == GLFW_PRESS ? 1.0f : 0.0f; };
    const glm::vec3 forward(-std::sin(eye_.Yaw), 0, -std::cos(eye_.Yaw)), right(-forward.z, 0, forward.x);
    glm::vec3       motion = forward * (key(GLFW_KEY_W) - key(GLFW_KEY_S)) + right * (key(GLFW_KEY_D) - key(GLFW_KEY_A));
    motion.y = key(GLFW_KEY_E) - key(GLFW_KEY_Q);
    motion *= dt * 0.33f / std::max(1.0f, glm::length(motion));
    for (int axis = 0; axis < 3; ++axis) {
        glm::vec3 next = eye_.At;
        next[axis]     = std::clamp(next[axis] + motion[axis], 0.015f, 0.985f);
        if (light_->Rooms.Distance(next) >= 0.012f) eye_.At = next;
    }
}

// The box and the lamp on their rounds.
void RoomLayer::Move(float dt) {
    Scene& rooms = light_->Rooms;
    if (box_) rooms.Phase = std::fmod(rooms.Phase + dt * 0.85f, 6.2831853f);
    if (!lamp_) return;
    lampTime_    = std::fmod(lampTime_ + dt * 1.2f, 6.2831853f);
    rooms.LampAt = {0.25f + 0.13f * std::sin(2.0f * lampTime_), 0.5f + 0.38f * std::sin(lampTime_)};
}

// In the right hand: a little to the side of the eye and below it.
void RoomLayer::HoldTorch(const Eye& eye) {
    const glm::vec3 ahead = Ahead(eye), right = glm::normalize(glm::cross(ahead, glm::vec3(0.0f, 1.0f, 0.0f)));
    light_->Rooms.TorchAt  = eye.At + 0.012f * right - 0.010f * glm::cross(right, ahead);
    light_->Rooms.TorchWay = ahead;
}

void RoomLayer::OnUpdate(float dt) {
    if (!gOptions.Shot.empty()) return;
    dt = std::clamp(dt, 0.0f, 0.1f);
    const Eye before = eye_;
    Walk(dt);
    if (before.At != eye_.At) again_ = true;
    if (!running_ || reference_) return;  // (the paths are traced of a scene that stands still)
    Scene& rooms = light_->Rooms;
    Move(dt);
    if (door_) {
        doorTime_     = std::fmod(doorTime_ + dt * 0.60f, 6.2831853f);
        rooms.Opening = std::clamp(0.5f + 0.72f * std::cos(doorTime_), 0.0f, 1.0f);
    }
    // (it does not close on an eye that is in the doorway)
    if (std::abs(eye_.At.x - 0.5f) < 0.025f && eye_.At.z > 0.34f && eye_.At.z < 0.66f) rooms.Opening = std::max(rooms.Opening, std::min(1.0f, (eye_.At.y + 0.02f) / 0.52f));
}

void RoomLayer::OnRender() {
    glDisable(GL_DEPTH_TEST), glDisable(GL_CULL_FACE), glDisable(GL_BLEND);
    if (!gOptions.Shot.empty()) return gOptions.Ghost.empty() ? Shoot() : Ghost();
    int w = 0, h = 0;
    glfwGetFramebufferSize(Window(), &w, &h);
    if (w > 0 && h > 0) {
        Eye eye = eye_;
        eye.Half *= zoom_;
        HoldTorch(eye_);
        light_->Marks.Frame();
        if (reference_) light_->Rooms.Place(), light_->Reference(eye, w, h, 4, again_, part_), again_ = false;
        else light_->Draw(eye, w, h, part_);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        light_->Picture(0, 0, reference_, Exposure());
    }
    if (ownImGui_) ownImGui_->Begin(), Panel(), ownImGui_->End();
    glEnable(GL_DEPTH_TEST);
}

void RoomLayer::Panel() {
    const ImGuiIO& io = ImGui::GetIO();
    if (!io.WantCaptureMouse) {
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f) && (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f)) {
            eye_.Yaw -= io.MouseDelta.x * 0.005f, eye_.Pitch = std::clamp(eye_.Pitch + io.MouseDelta.y * 0.005f, -1.5f, 1.5f);
            again_ = true;
        }
        if (io.MouseWheel != 0.0f) zoom_ = std::clamp(zoom_ * std::pow(0.9f, io.MouseWheel), 0.35f, 1.5f), again_ = true;
    }
    if (!io.WantCaptureKeyboard && ImGui::IsKeyPressed(ImGuiKey_P, false)) reference_ = !reference_, again_ = true;

    if (!io.WantCaptureKeyboard && ImGui::IsKeyPressed(ImGuiKey_L, false)) torch_ = !torch_, light_->Rooms.Torch = torch_ ? kTorch : 0.0f, again_ = true;

    ImGui::SetNextWindowPos({ImGui::GetMainViewport()->Pos.x + 12, ImGui::GetMainViewport()->Pos.y + 12}, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowBgAlpha(0.87f);
    if (ImGui::Begin("Split RC", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        Scene& rooms = light_->Rooms;
        ImGui::PushItemWidth(155.0f);
        ImGui::Text("%.0f FPS   |   %.2f ms/frame", io.Framerate, 1000.0f / std::max(io.Framerate, 1.0f));
        if (ImGui::Checkbox("Path tracing, for comparison (P)", &reference_)) again_ = true;
        if (reference_) ImGui::Text("%d paths a pixel, the scene stands still", light_->Paths());

        ImGui::SeparatorText("Split RC");
        ImGui::PushID("split");
        const char* sizes[] = {"64", "128", "256"};
        int         size    = rooms.Texels == 64 ? 0 : rooms.Texels == 128 ? 1 : 2;
        if (ImGui::Combo("Probes a wall's side", &size, sizes, 3)) light_->SetTexels(64 << size), light_->Marks.Reset();
        const char* turns[] = {"every frame", "every 2 frames", "every 4 frames"};
        int         every   = light_->Every == 1 ? 0 : light_->Every == 2 ? 1 : 2;
        if (ImGui::Combo("Each ray traced", &every, turns, 3)) light_->Every = 1 << every, light_->Marks.Reset();
        ImGui::SliderFloat("First range", &light_->First, 0.5f, 4.0f, "%.2f probes", ImGuiSliderFlags_AlwaysClamp);
        ImGui::Text("%.2f million rays a frame, %.0f MB", static_cast<double>(light_->Rays()) * 1e-6, light_->Megabytes());
        ImGui::PopID();

        ImGui::SeparatorText("On the GPU, ms");
        double all = 0.0;
        for (const auto& mark : light_->Marks.Means()) ImGui::Text("%-24s %6.2f", mark.Name.c_str(), mark.Ms), all += mark.Ms;
        ImGui::Text("%-24s %6.2f", "all", all);
        if (ImGui::SmallButton("Measure again")) light_->Marks.Reset();

        ImGui::SeparatorText("Scene");
        ImGui::PushID("scene");
        ImGui::Checkbox("Run", &running_), ImGui::SameLine(), ImGui::Checkbox("Box moves", &box_), ImGui::SameLine(), ImGui::Checkbox("Door moves", &door_);
        if (ImGui::SliderFloat("Door", &rooms.Opening, 0.0f, 1.0f, "%.2f open", ImGuiSliderFlags_AlwaysClamp)) door_ = false, again_ = true;
        if (ImGui::Checkbox("Lamp", &lit_)) rooms.LampShare = lit_ ? 1.0f : 0.0f, again_ = true;
        ImGui::SameLine(), ImGui::Checkbox("Lamp moves", &lamp_), ImGui::SameLine();
        if (ImGui::Checkbox("Torch (L)", &torch_)) rooms.Torch = torch_ ? kTorch : 0.0f, again_ = true;
        again_ |= ImGui::SliderFloat("Box glows", &rooms.Glow, 0.0f, 60.0f, "%.0f");
        bool edited = ImGui::ColorEdit3("Lamp's", &rooms.Colours.Light.x, ImGuiColorEditFlags_NoInputs);
        ImGui::SameLine(), edited |= ImGui::ColorEdit3("Walls", &rooms.Colours.Walls.x, ImGuiColorEditFlags_NoInputs);
        ImGui::SameLine(), edited |= ImGui::ColorEdit3("Box", &rooms.Colours.Box.x, ImGuiColorEditFlags_NoInputs);
        ImGui::SameLine(), edited |= ImGui::ColorEdit3("Balls", &rooms.Colours.Balls.x, ImGuiColorEditFlags_NoInputs);
        again_ |= edited;
        ImGui::SliderFloat("Exposure", &stops_, -3.0f, 6.0f, "%+.1f EV");
        const char* parts[] = {"everything", "light alone", "light, without the lamp's"};
        if (ImGui::Combo("Show", &part_, parts, 3)) again_ = true;
        ImGui::PopID();
        ImGui::TextUnformatted("WASD, Q and E: walk. Drag: look. Wheel: zoom.");
        ImGui::PopItemWidth();
    }
    ImGui::End();
}

// How far the light lags behind what moves. Moving for 45 frames at 60 a second: a picture of the last of them
// (_split), and of the same instant once the light has had all the time it wants (_paths).
// A measuring run draws into a picture of its own: the window shows it too.
static void ToWindow(uint32_t frame, int w, int h) {
    int ww = 0, wh = 0;
    glfwGetFramebufferSize(Window(), &ww, &wh);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, frame), glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glBlitFramebuffer(0, 0, w, h, 0, 0, ww, wh, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, frame);
}

void RoomLayer::Ghost() {
    static int      done = 0;
    static uint32_t frame = 0, target = 0;
    if (done++) return;
    const int w = gOptions.Width, h = gOptions.Height;
    glGenFramebuffers(1, &frame), glGenTextures(1, &target);
    glBindTexture(GL_TEXTURE_2D, target), glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
    Eye        eye  = gOptions.AtEye ? gOptions.At : kViews[std::max(gOptions.View, 0) % kShots];
    const auto what = gOptions.Ghost;
    const auto see  = [&](const char* name) {
        light_->View(eye, w, h, part_);
        glBindFramebuffer(GL_FRAMEBUFFER, frame), glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
        light_->Picture(0, 0, false, Exposure());
        Save(gOptions.Shot + "_0_" + name + ".bmp", w, h);
        ToWindow(frame, w, h), glfwSwapBuffers(Window()), glfwPollEvents();
    };
    const auto wait = [&](int frames) {
        for (int i = 0; i < frames; ++i) light_->Update();
        glFinish();
    };
    Scene& rooms = light_->Rooms;
    HoldTorch(eye), wait(120);
    box_ = what == "box", lamp_ = what == "lamp";
    if (what == "off") {
        rooms.LampShare = rooms.Glow = rooms.Torch = 0.0f;
        for (const int n : {1, 1, 1, 1, 2, 2, 4, 4, 8}) {
            static int all = 0;
            wait(n), all += n;
            see(("off" + std::to_string(all)).c_str());
        }
    }
    for (int i = 0; i < 45; ++i) {
        if (what == "torch") eye.Yaw += 2.0f / 60.0f, HoldTorch(eye);  // (radians a second: a quick look round)
        if (what == "door") rooms.Opening = std::max(rooms.Opening - 1.2f / 60.0f, 0.0f);
        Move(1.0f / 60.0f), light_->Update();
    }
    see("split"), wait(120), see("paths");
    se::Application::Get().Close();
}

// How far the light is from the paths', in numbers.
void RoomLayer::Tell(const char* what, const std::string& map) const {
    if (part_ == 0) return;
    if (const char* to = std::getenv("XDUMP")) {
        const auto v = light_->Colours();
        std::ofstream(std::string(to) + "_" + what + ".bin", std::ios::binary).write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size() * 4));
    }
    const auto e = light_->Compare(map);
    std::printf("ERROR %-8s mean %6.2f %%  signed %+6.2f %%  95th %6.2f %%  patches %5.2f %%\n", what, e.Mean, e.Bias, e.Worst, e.Patches);
    std::fflush(stdout);
}

// Three frames a view: its light settled and the picture, the paths, on.
void RoomLayer::Shoot() {
    static uint32_t frame = 0, target = 0;
    const int       w = gOptions.Width, h = gOptions.Height;
    if (!frame) {
        glGenFramebuffers(1, &frame), glGenTextures(1, &target);
        glBindTexture(GL_TEXTURE_2D, target), glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
        glBindFramebuffer(GL_FRAMEBUFFER, frame), glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, frame);
    const int  view = gOptions.View >= 0 ? gOptions.View % kShots : shot_;
    const Eye& eye  = gOptions.AtEye ? gOptions.At : kViews[view];
    const auto name = [&](const char* what) { return gOptions.Shot + "_" + std::to_string(view) + "_" + what + ".bmp"; };
    const std::string truth = gOptions.Truth + "_" + std::to_string(view) + "_" + std::to_string(part_) + ".bin";
    static int step = 0;
    HoldTorch(eye);
    if (step < kSteps) {  // (to settle, and then enough to time)
        if (step == 60) light_->Marks.Reset();
        for (int i = 0; i < 10; ++i, ++step) {
            light_->Marks.Frame();
            light_->Draw(eye, w, h, part_), light_->Picture(0, 0, false, Exposure());
            glFlush();
        }
        if (step == kSteps) {
            Save(name("split"), w, h);
            double all = 0.0;
            for (const auto& mark : light_->Marks.Means()) std::printf("MS %d %-26s %7.3f\n", view, mark.Name.c_str(), mark.Ms), all += mark.Ms;
            const auto& n = light_->Grid.LastCounts();
            std::printf("MS %d %-26s %7.3f  probes %u %u %u %u, free %d %d %d %d, %.0f MB\n", view, "all", all, n.Active[0], n.Active[1], n.Active[2], n.Active[3], n.Free[0], n.Free[1], n.Free[2], n.Free[3], se::gi::WorldCascades::Megabytes());
            std::fflush(stdout);
        }
        if (step == kSteps && !gOptions.Truth.empty() && light_->TakeReference(truth, w, h)) again_ = false;
    } else if (gOptions.Paths == 0) step = 0, ++shot_;
    else if (light_->Paths() < gOptions.Paths || again_) light_->Reference(eye, w, h, 8, again_, part_), again_ = false, light_->Picture(0, 0, true, Exposure()), glFinish();
    else {
        if (!gOptions.Truth.empty()) light_->KeepReference(truth);
        light_->Picture(0, 0, true, Exposure());
        Save(name("paths"), w, h);
        Tell(std::to_string(view).c_str(), gOptions.Shot + "_" + std::to_string(view) + "_error.ppm");
        step = 0, again_ = true, ++shot_;
    }
    ToWindow(frame, w, h);
    if (shot_ >= kShots || ((gOptions.View >= 0 || gOptions.AtEye) && shot_ > 0)) se::Application::Get().Close();
}

}  // namespace room
