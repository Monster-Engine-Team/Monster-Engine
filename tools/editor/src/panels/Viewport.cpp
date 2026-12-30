#include <ImGuizmo.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <gtc/type_ptr.hpp>
#include <limits>
#include <utility>

#include "../InterfaceTools.h"
#include "Panels.h"
#include "Picture.h"
#include "Platform.h"
#include "engine/Application.h"
#include "engine/animation/SkinnedModel.h"
#include "engine/core/ServiceLocator.h"
#include "engine/ecs/ModelComponent.h"
#include "engine/ecs/SceneFile.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/ecs/SkinnedModelComponent.h"
#include "engine/gameplay/PlayerController.h"
#include "engine/physics/Collider.h"
#include "engine/renderer/OverdrawView.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/resources/Model.h"
#include "engine/ui/ImGuiTheme.h"

namespace mst {
namespace {

// What is drawn of an entity, in its own space. False: nothing with a size.
bool LocalBox(se::Entity entity, glm::vec3& min, glm::vec3& max) {
    const auto of = [&](const se::BoundingBox& box) {
        min = box.Min, max = box.Max;
        return min != max;
    };
    if (entity.HasComponent<se::MeshRenderComponent>()) {
        min = glm::vec3(-0.5f), max = glm::vec3(0.5f);
        const auto& mesh = entity.GetComponent<se::MeshRenderComponent>().Mesh;
        if (mesh == "Capsule") min.y = -1.0f, max.y = 1.0f;
        if (mesh == "Plane") min.z = -0.01f, max.z = 0.01f;
        return true;
    }
    if (entity.HasComponent<se::ModelComponent>())
        if (const auto& model = entity.GetComponent<se::ModelComponent>().model)
            return of(model->GetBoundingBox());
    if (entity.HasComponent<se::SkinnedModelComponent>())
        if (const auto& model = entity.GetComponent<se::SkinnedModelComponent>().model)
            return of(model->GetBoundingBox());
    return false;
}

bool HasIcon(se::Entity entity) {
    glm::vec3 a, b;
    return !IsUI(entity) && !LocalBox(entity, a, b);
}

// How far along the ray the box is hit; negative when it is not.
float Hit(const glm::vec3& from, const glm::vec3& along, const glm::mat4& world,
          const glm::vec3& min, const glm::vec3& max) {
    const glm::mat4 inverse = glm::inverse(world);
    const glm::vec3 o       = glm::vec3(inverse * glm::vec4(from, 1.0f));
    const glm::vec3 d =
        glm::vec3(inverse * glm::vec4(along, 0.0f));  // (not normalized: t stays the world's)
    float first = 0.0f, last = std::numeric_limits<float>::max();
    for (int i = 0; i < 3; ++i) {
        if (std::abs(d[i]) < 1e-9f) {
            if (o[i] < min[i] || o[i] > max[i]) return -1.0f;
            continue;
        }
        float a = (min[i] - o[i]) / d[i], b = (max[i] - o[i]) / d[i];
        if (a > b) std::swap(a, b);
        first = std::max(first, a), last = std::min(last, b);
        if (first > last) return -1.0f;
    }
    return first;
}

// How far the mouse went this frame, in a drag begun with that button. At an edge of the screen it
// began on, the mouse goes on from the other side.
ImVec2 DragWithoutEdges(ImGuiMouseButton button) {
    const ImGuiIO& io     = ImGui::GetIO();
    GLFWwindow*    window = se::Application::Get().GetWindow().GetNativeWindow();
    int            left = 0, top = 0, count = 0;
    glfwGetWindowPos(window, &left, &top);
    const ImVec2 at(static_cast<float>(left), static_cast<float>(top));
    // (ImGui counts from the window's corner, or from the desktop's when panels may leave it.)
    const bool    desktop = (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) != 0;
    const ImVec2  corner  = desktop ? ImVec2(0, 0) : at;
    const ImVec2  began = io.MouseClickedPos[button], mouse = io.MousePos;
    const ImVec2  moved    = io.MouseDelta;
    GLFWmonitor** monitors = glfwGetMonitors(&count);
    for (int i = 0; i < count; ++i) {
        const GLFWvidmode* mode = glfwGetVideoMode(monitors[i]);
        int                x = 0, y = 0;
        glfwGetMonitorPos(monitors[i], &x, &y);
        const ImVec2 low(static_cast<float>(x) - corner.x, static_cast<float>(y) - corner.y);
        const ImVec2 high(low.x + static_cast<float>(mode->width) - 1,
                          low.y + static_cast<float>(mode->height) - 1);
        if (began.x < low.x || began.x > high.x || began.y < low.y || began.y > high.y) continue;
        ImVec2 to = mouse;
        if (mouse.x <= low.x) to.x = high.x - 1;
        if (mouse.x >= high.x) to.x = low.x + 1;
        if (mouse.y <= low.y) to.y = high.y - 1;
        if (mouse.y >= high.y) to.y = low.y + 1;
        if ((to.x != mouse.x || to.y != mouse.y) && glfwGetWindowAttrib(window, GLFW_FOCUSED)) {
            ImGui::TeleportMousePos(to);
            glfwSetCursorPos(window, to.x + corner.x - at.x, to.y + corner.y - at.y);
        }
        // (A move from before the jump may still arrive after it.)
        const bool jumped = std::abs(moved.x) > (high.x - low.x) * 0.5f ||
                            std::abs(moved.y) > (high.y - low.y) * 0.5f;
        return jumped ? ImVec2(0, 0) : moved;
    }
    return moved;
}

// Something in the scene brings a camera of its own when it runs.
bool MakesOwnCamera(se::Scene& scene) {
    for (const auto e : scene.GetRegistry().view<se::ScriptComponent>())
        if (se::Entity(e, &scene).FindComponent<se::PlayerController>()) return true;
    return false;
}

}  // namespace

void ViewportPanel::Render(Editor& editor) {
    const bool  fixed = editor.screen.x > 0.0f;
    const auto  width = static_cast<uint32_t>(std::max(16.0f, fixed ? editor.screen.x : room_.x)),
               height = static_cast<uint32_t>(std::max(16.0f, fixed ? editor.screen.y : room_.y));
    if (!target_) {
        target_ = std::make_unique<EditorFramebuffer>(width, height);
        grid_   = std::make_unique<EditorGrid>();
    }
    if (target_->GetWidth() != width || target_->GetHeight() != height)
        target_->Resize(width, height);

    auto&         scene  = editor.document.Scene();
    const Camera* camera = &camera_.GetCamera();
    noCamera_            = false;
    if (editor.document.Playing()) {
        if (scene.GetActiveCamera()) {
            camera = scene.GetActiveCamera();
        } else {
            noCamera_ = true;
        }
    } else if (se::Entity seen = Through(editor); seen.IsValid()) {
        se::Scene::SetUpCamera(lens_, seen.ComputeWorldMatrix(),
                               seen.GetComponent<se::CameraComponent>());
        camera = &lens_;
    }
    const float aspect = static_cast<float>(width) / static_cast<float>(height);
    view_              = camera->getViewMatrix();
    projection_        = camera->getProjectionMatrix(aspect);

    target_->Bind();
    glViewport(0, 0, static_cast<GLsizei>(width),
               static_cast<GLsizei>(height));  // (the scene renderer reads its size from it)
    glClearColor(0.08f, 0.08f, 0.09f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    auto& renderer = se::ServiceLocator::Get().GetSceneRenderer();
    editor.debug.Begin(renderer, static_cast<int>(width), static_cast<int>(height));
    scene.OnRender(*camera, aspect);
    target_->Bind();
    editor.debug.End(renderer, static_cast<int>(width), static_cast<int>(height));
    if (showGrid_ && !editor.document.Playing() && !editor.debug.Counting()) {
        const uint32_t depth = renderer.GetSceneDepthTexture();
        target_->Bind();
        grid_->RenderOver(view_, projection_, depth, {width, height});
    }
    if (editor.document.Playing() || showUI_) {
        target_->Bind();
        scene.GetUI().Draw(scene, {static_cast<float>(width), static_cast<float>(height)});
    }
    target_->Unbind();
    const auto& window = se::Application::Get().GetWindow();
    glViewport(0, 0, static_cast<GLsizei>(window.GetWidth()),
               static_cast<GLsizei>(window.GetHeight()));
}

se::Entity ViewportPanel::Through(Editor& editor) const {
    if (!editor.throughCamera || editor.document.Playing()) return {};
    const se::Entity selected = editor.document.Selected();
    if (selected.IsValid() && selected.HasComponent<se::CameraComponent>()) return selected;
    return editor.document.Scene().GetCameraEntity();
}

bool ViewportPanel::ToScreen(const glm::vec3& world, ImVec2& out) const {
    const glm::vec4 clip = projection_ * view_ * glm::vec4(world, 1.0f);
    if (clip.w <= 1e-4f) return false;
    out = {at_.x + (clip.x / clip.w * 0.5f + 0.5f) * size_.x,
           at_.y + (0.5f - clip.y / clip.w * 0.5f) * size_.y};
    return true;
}

void ViewportPanel::Line(const glm::vec3& a, const glm::vec3& b, ImU32 color, float width) const {
    // Cut at a plane in front of the eye, so that what is behind it does not come out mirrored.
    const float cut = 0.05f;
    glm::vec3 p = glm::vec3(view_ * glm::vec4(a, 1.0f)), q = glm::vec3(view_ * glm::vec4(b, 1.0f));
    if (p.z > -cut && q.z > -cut) return;
    glm::vec3 from = a, to = b;
    if (p.z > -cut) from = glm::mix(b, a, (q.z + cut) / (q.z - p.z));
    if (q.z > -cut) to = glm::mix(a, b, (p.z + cut) / (p.z - q.z));
    ImVec2 s, t;
    if (ToScreen(from, s) && ToScreen(to, t))
        ImGui::GetWindowDrawList()->AddLine(s, t, color, width);
}

void ViewportPanel::Box(const glm::mat4& world, const glm::vec3& min, const glm::vec3& max,
                        ImU32 color, float width) const {
    glm::vec3 corner[8];
    for (int i = 0; i < 8; ++i)
        corner[i] = glm::vec3(world * glm::vec4(i & 1 ? max.x : min.x, i & 2 ? max.y : min.y,
                                                i & 4 ? max.z : min.z, 1.0f));
    for (int i = 0; i < 8; ++i)
        for (const int bit : {1, 2, 4})
            if (!(i & bit)) Line(corner[i], corner[i | bit], color, width);
}

se::Vector3 ViewportPanel::RayThrough(ImVec2 screen) const {
    const float x       = (screen.x - at_.x) / size_.x * 2.0f - 1.0f,
                y       = 1.0f - (screen.y - at_.y) / size_.y * 2.0f;
    const glm::vec4 eye = glm::inverse(projection_) * glm::vec4(x, y, -1.0f, 1.0f);
    return glm::normalize(glm::vec3(glm::inverse(view_) * glm::vec4(glm::vec3(eye) / eye.w, 0.0f)));
}

se::Vector3 ViewportPanel::GroundUnder(ImVec2 screen) const {
    const glm::vec3 eye = glm::vec3(glm::inverse(view_)[3]), ray = RayThrough(screen);
    const float     t = std::abs(ray.y) > 1e-4f ? -eye.y / ray.y : -1.0f;
    return t > 0.0f && t < 200.0f ? eye + ray * t : eye + ray * 8.0f;
}

void ViewportPanel::MoveCamera(Editor& editor) {
    const ImGuiIO& io = ImGui::GetIO();
    if (hovered_ && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) looking_ = true;
    if (hovered_ && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) panning_ = true;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) looking_ = false;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Middle)) panning_ = false;
    const bool wheel = (hovered_ || looking_) && io.MouseWheel != 0.0f;
    if (editor.throughCamera && (looking_ || panning_ || wheel || editor.focusSelected)) {
        // To move is to leave the scene's camera, from where it stands.
        const glm::mat4 from = glm::inverse(view_);
        camera_.Look(glm::vec3(from[3]), glm::vec3(from[3] - from[2]));
        editor.throughCamera = false;
    }
    if (looking_ || panning_) {
        const ImVec2 moved =
            DragWithoutEdges(looking_ ? ImGuiMouseButton_Right : ImGuiMouseButton_Middle);
        camera_.OnMouseMove(moved.x, moved.y, false, panning_, looking_);
    }
    if (wheel) {
        if (looking_) {
            speed_ = std::clamp(speed_ * (io.MouseWheel > 0 ? 1.25f : 0.8f), 0.05f,
                                50.0f);  // while flying the wheel sets the speed
        } else {
            camera_.OnMouseScroll(io.MouseWheel);
        }
    }
    if (looking_) {
        const float step = io.DeltaTime * speed_ * (io.KeyShift ? 3.0f : 1.0f);
        const auto  way  = [](ImGuiKey plus, ImGuiKey minus) {
            return static_cast<float>(ImGui::IsKeyDown(plus)) -
                   static_cast<float>(ImGui::IsKeyDown(minus));
        };
        camera_.MoveForward(way(ImGuiKey_W, ImGuiKey_S) * step);
        camera_.MoveRight(way(ImGuiKey_D, ImGuiKey_A) * step);
        camera_.MoveUp(way(ImGuiKey_E, ImGuiKey_Q) * step);
    }
    if (const float flown = editor.debug.Flown(io.DeltaTime); flown != 0.0f) {
        const glm::vec3 from = camera_.GetPosition() - flown * glm::vec3(glm::inverse(view_)[2]);
        camera_.Look(from, from - glm::vec3(glm::inverse(view_)[2]));
    }
    if (editor.focusSelected && !IsUI(editor.document.Selected())) {
        editor.focusSelected = false;
        if (const auto entity = editor.document.Selected(); entity.IsValid()) {
            const glm::mat4 world  = entity.ComputeWorldMatrix();
            glm::vec3       center = glm::vec3(world[3]), min, max;
            float           size   = 1.0f;
            if (LocalBox(entity, min, max)) {
                center = glm::vec3(world * glm::vec4((min + max) * 0.5f, 1.0f));
                size   = glm::length(glm::vec3(world * glm::vec4(max - min, 0.0f)));
            }
            camera_.SetOrbitDistance(size * 1.4f + 1.0f);
            camera_.FocusOnPoint(center);
        }
    }
}

// Outlines, colliders and icons, over the picture.
void ViewportPanel::Shapes(Editor& editor) {
    auto&       scene    = editor.document.Scene();
    ImDrawList* list     = ImGui::GetWindowDrawList();
    const auto  selected = editor.document.Selected();
    const ImU32 accent   = ImGui::GetColorU32(se::theme::Accent);
    const ImU32 green    = ImGui::GetColorU32(se::theme::Fade(se::theme::AxisY, 0.75f));
    const auto  through  = Through(editor);

    const auto circle = [&](const glm::vec3& center, const glm::vec3& a, const glm::vec3& b,
                            float from, float to) {
        constexpr int kParts = 24;
        glm::vec3     last   = center + a * std::cos(from) + b * std::sin(from);
        for (int i = 1; i <= kParts; ++i) {
            const float     t    = from + (to - from) * static_cast<float>(i) / kParts;
            const glm::vec3 next = center + a * std::cos(t) + b * std::sin(t);
            Line(last, next, green, 1.0f);
            last = next;
        }
    };
    constexpr float kPi = 3.14159265f;

    for (const auto e : scene.GetRegistry().view<se::TransformComponent, se::NameComponent>()) {
        se::Entity entity(e, &scene);
        if (entity == through) continue;
        const glm::mat4 world  = entity.ComputeWorldMatrix();
        const bool      chosen = entity == selected;
        if (chosen) {
            glm::vec3 min, max;
            if (LocalBox(entity, min, max)) Box(world, min, max, accent, 1.5f);
        }
        // Colliders as the physics makes them: the shape is scaled, the parent's turn is not used.
        if (chosen && showColliders_) {
            const glm::vec3 scale = entity.GetComponent<se::TransformComponent>().Scale;
            glm::mat4       place = world;
            for (int i = 0; i < 3; ++i)
                place[i] = glm::vec4(glm::normalize(glm::vec3(world[i])), 0.0f);
            const glm::vec3 x(place[0]), y(place[1]), z(place[2]);
            if (entity.HasComponent<se::BoxCollider>()) {
                const auto&     box    = entity.GetComponent<se::BoxCollider>();
                const glm::vec3 half   = glm::vec3(box.Size) * 0.5f * scale,
                                offset = glm::vec3(box.Offset) * scale;
                Box(place, offset - half, offset + half, green, 1.0f);
            }
            if (entity.HasComponent<se::SphereCollider>()) {
                const auto&     ball = entity.GetComponent<se::SphereCollider>();
                const float     r    = ball.Radius * std::max({scale.x, scale.y, scale.z});
                const glm::vec3 center =
                    glm::vec3(place * glm::vec4(glm::vec3(ball.Offset) * scale, 1.0f));
                circle(center, x * r, y * r, 0, 2 * kPi), circle(center, x * r, z * r, 0, 2 * kPi),
                    circle(center, y * r, z * r, 0, 2 * kPi);
            }
            if (entity.HasComponent<se::CapsuleCollider>()) {
                const auto&     capsule = entity.GetComponent<se::CapsuleCollider>();
                const float     r       = capsule.Radius * std::max(scale.x, scale.z);
                const glm::vec3 center =
                    glm::vec3(place * glm::vec4(glm::vec3(capsule.Offset) * scale, 1.0f));
                const glm::vec3 up = y * (capsule.Height * scale.y * 0.5f);
                circle(center + up, x * r, z * r, 0, 2 * kPi),
                    circle(center - up, x * r, z * r, 0, 2 * kPi);
                for (const glm::vec3& side : {x, z}) {
                    circle(center + up, side * r, y * r, 0, kPi),
                        circle(center - up, side * r, y * -r, 0, kPi);
                    Line(center + up + side * r, center - up + side * r, green, 1.0f),
                        Line(center + up - side * r, center - up - side * r, green, 1.0f);
                }
            }
        }
        const glm::vec3 center(world[3]);
        ImVec2          screen;
        if (showIcons_ && HasIcon(entity) && ToScreen(center, screen)) {
            const float r = ui::Em(0.95f);
            list->AddCircleFilled(screen, r,
                                  ImGui::GetColorU32(se::theme::Fade(se::theme::Bar, 0.75f)));
            ui::DrawIcon(list, IconOf(entity), screen, ui::Em(1.1f),
                         chosen ? accent : ImGui::GetColorU32(se::theme::Text));
        }
        if (!chosen) continue;
        const glm::vec3 forward = -glm::normalize(glm::vec3(world[2])),
                        right   = glm::normalize(glm::vec3(world[0])),
                        up      = glm::normalize(glm::vec3(world[1]));
        if (entity.HasComponent<se::DirectionalLightComponent>()) {
            const ImU32 yellow = ImGui::GetColorU32(se::theme::Warning);
            for (const glm::vec3& o :
                 {glm::vec3(0), right * 0.35f, -right * 0.35f, up * 0.35f, -up * 0.35f})
                Line(center + o, center + o - forward * 1.6f, yellow, 1.5f);
        }
        if (entity.HasComponent<se::CameraComponent>()) {
            const auto& lens = entity.GetComponent<se::CameraComponent>();
            const float away = 1.5f, h = std::tan(glm::radians(lens.FieldOfView) * 0.5f) * away,
                        w = h * size_.x / std::max(1.0f, size_.y);
            glm::vec3 corner[4];
            for (int i = 0; i < 4; ++i)
                corner[i] = center + forward * away + right * (i == 0 || i == 3 ? -w : w) +
                            up * (i < 2 ? h : -h);
            for (int i = 0; i < 4; ++i)
                Line(center, corner[i], accent, 1.0f),
                    Line(corner[i], corner[(i + 1) % 4], accent, 1.0f);
        }
    }
}

void ViewportPanel::Gizmo(Editor& editor) {
    const auto entity = editor.document.Selected();
    if (!entity.IsValid() || IsUI(entity) || editor.tool == Tool::Select ||
        editor.document.Playing() || entity == Through(editor))
        return;
    ImGuizmo::SetOrthographic(false);
    ImGuizmo::SetDrawlist();
    ImGuizmo::SetRect(at_.x, at_.y, size_.x, size_.y);

    const auto operation = editor.tool == Tool::Move     ? ImGuizmo::TRANSLATE
                           : editor.tool == Tool::Rotate ? ImGuizmo::ROTATE
                                                         : ImGuizmo::SCALE;
    const auto space =
        editor.worldSpace && editor.tool != Tool::Scale ? ImGuizmo::WORLD : ImGuizmo::LOCAL;
    const float     step = editor.tool == Tool::Move     ? editor.snapMove
                           : editor.tool == Tool::Rotate ? editor.snapAngle
                                                         : editor.snapScale;
    const glm::vec3 steps(step);
    const bool      snap  = editor.snap != ImGui::GetIO().KeyCtrl;  // Ctrl does the other one
    glm::mat4       world = entity.ComputeWorldMatrix();
    if (!ImGuizmo::Manipulate(glm::value_ptr(view_), glm::value_ptr(projection_), operation, space,
                              glm::value_ptr(world), nullptr,
                              snap ? glm::value_ptr(steps) : nullptr))
        return;

    // Only what the tool changes: the rest keeps the values that were typed.
    PlaceInWorld(entity, world, editor.tool == Tool::Move, editor.tool == Tool::Rotate,
                 editor.tool == Tool::Scale);
    editor.document.Touch();
}

void ViewportPanel::Pick(Editor& editor) {
    if (!hovered_ || !ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::GetIO().KeyAlt) return;
    const auto now = editor.document.Selected();
    if (editor.tool != Tool::Select && now.IsValid() && !IsUI(now) && ImGuizmo::IsOver()) return;
    auto&           scene = editor.document.Scene();
    const ImVec2    mouse = ImGui::GetMousePos();
    const glm::vec3 eye = glm::vec3(glm::inverse(view_)[3]), ray = RayThrough(mouse);
    se::Entity      best;
    float           nearest = std::numeric_limits<float>::max();
    for (const auto e : scene.GetRegistry().view<se::TransformComponent, se::NameComponent>()) {
        se::Entity entity(e, &scene);
        if (IsUI(entity)) continue;
        const glm::mat4 world = entity.ComputeWorldMatrix();
        glm::vec3       min, max;
        if (LocalBox(entity, min, max)) {
            const float t = Hit(eye, ray, world, min, max);
            if (t >= 0.0f && t < nearest) nearest = t, best = entity;
        } else if (ImVec2 screen; showIcons_ && ToScreen(glm::vec3(world[3]), screen)) {
            // An icon is in front of what is behind it, whatever its distance.
            if (std::hypot(screen.x - mouse.x, screen.y - mouse.y) < ui::Em(0.95f))
                nearest = 0.0f, best = entity;
        }
    }
    editor.document.Select(best);
}

void ViewportPanel::DropTarget(Editor& editor) {
    if (editor.document.Playing() || !ImGui::BeginDragDropTarget()) return;
    if (const auto* payload = ImGui::AcceptDragDropPayload(kDragAsset)) {
        const auto        file      = FromUtf8(static_cast<const char*>(payload->Data));
        const std::string extension = ToUtf8(file.extension());
        const auto        at        = GroundUnder(ImGui::GetMousePos());
        if (extension == ".mstscene" || extension == ".mstmap") {
            editor.openScene(file);
        } else if (extension == ".fbx" || extension == ".gltf" || extension == ".glb" ||
                   extension == ".obj" || extension == ".FBX") {
            editor.next = [&editor, file, at] { editor.CreateFromAsset(file, at); };
        }
    }
    ImGui::EndDragDropTarget();
}

void ViewportPanel::CameraMenu(Editor& editor) {
    auto&            camera   = camera_.GetCamera();
    const se::Entity selected = editor.document.Selected();
    const bool       placed   = selected.IsValid() && !IsUI(selected);
    const bool       through  = Through(editor).IsValid();
    float angle = camera.GetZoom(), nearest = camera.GetNear(), furthest = camera.GetFar();
    ImGui::SetNextItemWidth(ui::Em(9));
    if (ImGui::SliderFloat("Field of view", &angle, 20, 90, "%.0f")) camera.SetZoom(angle);
    ImGui::SetNextItemWidth(ui::Em(9));
    ImGui::SliderFloat("Camera speed", &speed_, 0.05f, 50, "%.2f", ImGuiSliderFlags_Logarithmic);
    constexpr auto kClip = ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp;
    ImGui::SetNextItemWidth(ui::Em(9));
    bool clip = ImGui::SliderFloat("Draw from, m", &nearest, 0.01f, 10, "%.2f", kClip);
    ui::Tip("What is nearer is not drawn. Raise it if distant surfaces flicker.");
    ImGui::SetNextItemWidth(ui::Em(9));
    clip |= ImGui::SliderFloat("Draw up to, m", &furthest, 50, 100000, "%.0f", kClip);
    if (clip) camera.SetClip(nearest, furthest);
    ImGui::Separator();
    if (ImGui::MenuItem("Look through the game's camera", nullptr, through,
                        through || editor.document.Scene().GetCameraEntity().IsValid()))
        editor.throughCamera = !through;
    if (ImGui::MenuItem("Go to the selected entity", "F", false, placed))
        editor.focusSelected = true;
    if (ImGui::MenuItem("Move the selected entity here", "Ctrl+Shift+F", false, placed))
        editor.moveToView = true;
    if (ImGui::MenuItem("Back to the center")) {
        camera_ = EditorCamera();
        camera_.GetCamera().SetZoom(angle), camera_.GetCamera().SetClip(nearest, furthest);
        editor.throughCamera = false;
    }
}

void ViewportPanel::Controls(Editor& editor) {
    const ImVec2 corner{roomAt_.x + ui::Em(0.6f), roomAt_.y + ui::Em(0.6f)};
    ImGui::SetCursorScreenPos(corner);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ui::Em(0.5f), ui::Em(0.2f)));
    if (!editor.document.Playing()) {
        const se::Entity seen = Through(editor);
        std::string      name = "Perspective";
        if (seen.IsValid()) name = seen.GetComponent<se::NameComponent>().Name;
        if (ui::TextButton((name + "###view").c_str(),
                           seen.IsValid() ? ui::Icon::Camera : ui::Icon::None, seen.IsValid()))
            ImGui::OpenPopup("view");
        if (ImGui::BeginPopup("view")) {
            CameraMenu(editor);
            ImGui::EndPopup();
        }
        ui::Space(0.35f);
        if (ui::TextButton("Show")) ImGui::OpenPopup("show");
        if (ImGui::BeginPopup("show")) {
            ImGui::MenuItem("Grid", nullptr, &showGrid_);
            ImGui::MenuItem("Collider of the selected entity", nullptr, &showColliders_);
            ImGui::MenuItem("Icons", nullptr, &showIcons_);
            ImGui::MenuItem("Interface", nullptr, &showUI_);
            ImGui::EndPopup();
        }
        if (auto& scene = editor.document.Scene();
            !scene.GetCameraEntity().IsValid() && !MakesOwnCamera(scene)) {
            ui::Space(0.35f);
            if (ui::TextButton("No camera", ui::Icon::Camera, true))
                editor.next = [&editor] { editor.Create("Main Camera", "Camera"); };
            ui::Tip("The game has no active camera to look through. Click to add one here.");
        }
        char text[64];
        std::snprintf(text, sizeof(text), "Snap %g m, %g°###snap", editor.snapMove,
                      editor.snapAngle);
        const float more = ImGui::GetFrameHeight() * 1.15f;
        const float snap =
            roomAt_.x + room_.x - ui::ButtonWidth(text, ui::Icon::Magnet) - more - ui::Em(0.8f);
        DebugMenu(editor, snap - ui::Em(0.35f));
        ImGui::SetCursorScreenPos({snap, corner.y});
        if (ui::TextButton(text, ui::Icon::Magnet, editor.snap)) editor.snap = !editor.snap;
        ui::Tip("Move, rotate and scale by steps. Hold Ctrl for the other way.");
        ui::Space(0.2f);
        if (ui::IconButton("##steps", ui::Icon::More, "Steps")) ImGui::OpenPopup("steps");
        if (ImGui::BeginPopup("steps")) {
            ImGui::SetNextItemWidth(ui::Em(6));
            ImGui::DragFloat("Move, m", &editor.snapMove, 0.01f, 0.01f, 100, "%g");
            ImGui::SetNextItemWidth(ui::Em(6));
            ImGui::DragFloat("Rotate, degrees", &editor.snapAngle, 0.5f, 0.5f, 180, "%g");
            ImGui::SetNextItemWidth(ui::Em(6));
            ImGui::DragFloat("Scale", &editor.snapScale, 0.01f, 0.01f, 10, "%g");
            ImGui::EndPopup();
        }
    } else {
        DebugMenu(editor, roomAt_.x + room_.x - ui::Em(0.6f));
    }
    ImGui::PopStyleVar();
}

void ViewportPanel::DebugMenu(Editor& editor, float right) {
    const DebugView*  chosen = editor.debug.Chosen();
    const std::string label =
        (chosen ? "Debug: " + std::string(chosen->name) : "Debug") + "###debug";
    ImGui::SetCursorScreenPos(
        {right - ui::ButtonWidth(label.c_str(), ui::Icon::Eye), roomAt_.y + ui::Em(0.6f)});
    if (ui::TextButton(label.c_str(), ui::Icon::Eye, chosen != nullptr)) ImGui::OpenPopup("debug");
    if (!ImGui::BeginPopup("debug")) return;
    editor.debug.Menu(se::ServiceLocator::Get().GetSceneRenderer());
    ImGui::EndPopup();
}

// What the colours of the view mean, at the bottom of the picture.
void ViewportPanel::DebugLegend(const Editor& editor) const {
    const DebugView* chosen = editor.debug.Chosen();
    if (!chosen || !chosen->legend[0]) return;
    if (chosen->source == DebugView::Source::Overdraw) OverdrawBar();
    const float  wrap = std::max(ui::Em(8), size_.x - ui::Em(2.6f));
    const ImVec2 size = ImGui::CalcTextSize(chosen->legend, nullptr, false, wrap);
    const ImVec2 from{at_.x + ui::Em(1.3f), at_.y + size_.y - size.y - ui::Em(0.9f)};
    ImDrawList*  list = ImGui::GetWindowDrawList();
    list->AddRectFilled({from.x - ui::Em(0.7f), from.y - ui::Em(0.3f)},
                        {from.x + size.x + ui::Em(0.7f), from.y + size.y + ui::Em(0.3f)},
                        ImGui::GetColorU32(se::theme::Fade(se::theme::Bar, 0.85f)), ui::Em(0.4f));
    list->AddText(nullptr, 0.0f, from, ImGui::GetColorU32(ImGuiCol_Text), chosen->legend, nullptr,
                  wrap);
}

// The colours with how often each stands for, bottom right, and the picture's mean marked on them.
void ViewportPanel::OverdrawBar() const {
    using View               = se::OverdrawView;
    const View::Summary sum  = View::Get().Sum();
    ImDrawList*         list = ImGui::GetWindowDrawList();
    const float         cell = ui::Em(2.7f), high = ui::Em(1.5f), pad = ui::Em(0.7f);
    const float         line = ImGui::GetTextLineHeight(), wide = cell * View::kSteps;
    const ImVec2        from{at_.x + size_.x - wide - pad - ui::Em(0.6f),
                      at_.y + size_.y - high - line - 3 * pad - ui::Em(3.2f)};
    const ImU32         ink = ImGui::GetColorU32(ImGuiCol_Text);
    list->AddRectFilled({from.x - pad, from.y - pad},
                        {from.x + wide + pad, from.y + line + pad + high + pad},
                        ImGui::GetColorU32(se::theme::Fade(se::theme::Bar, 0.85f)), ui::Em(0.4f));

    char text[96];
    int  told = std::snprintf(text, sizeof text, "%.2f times a pixel", sum.perPixel);
    if (sum.most)
        std::snprintf(text + told, sizeof text - told, ", %u at most in a pass", sum.most);
    list->AddText(from, ink, sum.passes ? text : "Counting...");

    const float top = from.y + line + pad;
    for (int i = 0; i < View::kSteps; ++i) {
        const glm::vec3 c = View::Colour(i);
        const float     x = from.x + cell * static_cast<float>(i);
        list->AddRectFilled({x, top}, {x + cell, top + high},
                            ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, 1.0f)));
        const ImVec2 size  = ImGui::CalcTextSize(View::StepName(i));
        const bool   light = c.x + c.y > 1.3f;
        list->AddText({x + 0.5f * (cell - size.x), top + 0.5f * (high - size.y)},
                      light ? IM_COL32_BLACK : IM_COL32_WHITE, View::StepName(i));
    }
    if (!sum.passes) return;
    // Each cell from its number to the next; the last three from 5, 9 and 17.
    constexpr float kStarts[View::kSteps + 1] = {0, 1, 2, 3, 4, 5, 9, 17, 33};
    const float     mean = std::min(static_cast<float>(sum.perPixel), kStarts[View::kSteps]);
    int             at   = 0;
    while (at + 1 < View::kSteps && mean >= kStarts[at + 1]) ++at;
    const float x = from.x + cell * (static_cast<float>(at) + (mean - kStarts[at]) /
                                                                  (kStarts[at + 1] - kStarts[at]));
    const float tip = ui::Em(0.35f);
    list->AddTriangleFilled({x - tip, top - 2 * tip}, {x + tip, top - 2 * tip}, {x, top}, ink);
}

bool ViewportPanel::Pixels(std::vector<uint8_t>& rgba, int& width, int& height) const {
    if (!target_) return false;
    width  = static_cast<int>(target_->GetWidth());
    height = static_cast<int>(target_->GetHeight());
    rgba.resize(static_cast<size_t>(width) * height * 4);
    target_->Bind();
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    target_->Unbind();
    return true;
}

void ViewportPanel::SavePicture(const std::filesystem::path& file) const {
    std::vector<uint8_t> pixels;
    int                  width = 0, height = 0;
    if (!Pixels(pixels, width, height)) return;
    if (!mst::SavePicture(file, pixels, width, height, 320, 180))
        SE_LOG_WARN("Cannot write {}", ToUtf8(file));
}

void ViewportPanel::Draw(Editor& editor) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    const bool visible = ImGui::Begin(
        "Viewport", nullptr, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    focused_          = visible && ImGui::IsWindowFocused();
    const ImVec2 room = ImGui::GetContentRegionAvail();
    if (!visible || !target_ || room.x < 16 || room.y < 16) {
        ImGui::End();
        return;
    }
    roomAt_ = ImGui::GetCursorScreenPos(), room_ = room;
    at_ = roomAt_, size_ = room;
    const ImVec2 own(static_cast<float>(target_->GetWidth()),
                     static_cast<float>(target_->GetHeight()));
    if (editor.screen.x > 0.0f) {
        // All of a screen of a chosen size, in the middle of the panel.
        const float fit = std::min(room.x / own.x, room.y / own.y);
        size_           = {std::max(1.0f, std::round(own.x * fit)),
                           std::max(1.0f, std::round(own.y * fit))};
        at_ = {roomAt_.x + std::floor((room.x - size_.x) * 0.5f),
               roomAt_.y + std::floor((room.y - size_.y) * 0.5f)};
    }
    // Where the game's mouse is, for its interface.
    const ImVec2 window = ImGui::GetMainViewport()->Pos;
    editor.document.Scene().GetUI().SetScreen({at_.x - window.x, at_.y - window.y},
                                              {size_.x, size_.y}, {own.x, own.y});
    // The buttons come first, though drawn on top: what is under the mouse is then known.
    ImDrawList* list = ImGui::GetWindowDrawList();
    list->ChannelsSplit(2);
    list->ChannelsSetCurrent(1);
    Controls(editor);
    list->ChannelsSetCurrent(0);
    ImGui::SetCursorScreenPos(at_);
    ImGui::Image(static_cast<ImTextureID>(target_->GetColorAttachment()), size_, {0, 1}, {1, 0});
    hovered_ = ImGui::IsItemHovered() && !ImGui::IsAnyItemHovered();
    DropTarget(editor);
    if (hovered_ && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) ImGui::SetWindowFocus();

    const bool playing = editor.document.Playing();
    list->PushClipRect(at_, {at_.x + size_.x, at_.y + size_.y}, true);
    if (!playing) {
        editor.view         = glm::inverse(view_);
        const auto selected = editor.document.Selected();
        if (std::exchange(editor.moveToView, false) && selected.IsValid() && !IsUI(selected)) {
            PlaceInWorld(selected, editor.view, true, true, false);
            editor.document.Touch();
        }
        MoveCamera(editor);
        Shapes(editor);
        Gizmo(editor);
        Pick(editor);
        editor.newEntityAt = GroundUnder({at_.x + size_.x * 0.5f, at_.y + size_.y * 0.6f});
    } else {
        const float line = ui::Em(0.2f);
        list->AddRect({at_.x + line * 0.5f, at_.y + line * 0.5f},
                      {at_.x + size_.x - line * 0.5f, at_.y + size_.y - line * 0.5f},
                      ImGui::GetColorU32(se::theme::Accent), 0, 0, line);
        // (Nothing else over the picture: the game has its own things there.)
        if (noCamera_) {
            const char*  text = "The scene has no active camera: this is the editor's view.";
            const ImVec2 wide = ImGui::CalcTextSize(text);
            const ImVec2 from{at_.x + (size_.x - wide.x) * 0.5f, at_.y + ui::Em(0.8f)};
            list->AddRectFilled({from.x - ui::Em(0.7f), from.y - ui::Em(0.3f)},
                                {from.x + wide.x + ui::Em(0.7f), from.y + wide.y + ui::Em(0.3f)},
                                ImGui::GetColorU32(se::theme::Fade(se::theme::Bar, 0.85f)),
                                ui::Em(0.4f));
            list->AddText(from, ImGui::GetColorU32(se::theme::Accent), text);
        }
    }
    DebugLegend(editor);
    list->PopClipRect();
    list->ChannelsMerge();
    ImGui::End();
    editor.debug.MeterWindow(se::ServiceLocator::Get().GetSceneRenderer());
}

}  // namespace mst
