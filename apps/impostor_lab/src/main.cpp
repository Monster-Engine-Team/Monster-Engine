// Octahedral impostors, step one: a tree, the cameras that photograph it from all round, and the atlas their pictures make.
//
//   impostor_lab --model tree.gltf [--count 6] [--size 2048] [--dome upper|whole] [--out folder]
//
// --count: cameras along each side of the grid (6: 36 cameras). --out: saves the first atlas there once it is whole. The rest of the
// command line is the cluster samples' (SampleBase.h): --capture x.bmp takes a picture of the window and ends.
#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <gtc/matrix_transform.hpp>
#include <string>
#include <vector>

#include "AtlasBaker.h"
#include "SampleBase.h"
#include "TreeModel.h"
#include "ViewGrid.h"
#include "engine/Application.h"
#include "engine/Log.h"
#include "engine/renderer/AutoClusters.h"
#include "engine/resources/MeshManager.h"

namespace {

constexpr int   kFewest = 2, kMost = 32, kUsual = 6;  // cameras a side
constexpr float kCameraRing = 1.5f;                   // how far from the tree they are shown, in its radii: what they see has no perspective

struct LabOptions {
    int         size = 2048;
    lab::Dome   dome = lab::Dome::Upper;
    std::string out;
};
LabOptions options;

std::shared_ptr<se::TextureMaterial> Flat(const glm::vec3& colour) {
    auto look             = std::make_shared<se::TextureMaterial>();
    look->BaseColor       = glm::vec4(colour, 1.0f);
    look->RoughnessFactor = 0.6f;
    return look;
}

class ImpostorLab : public samples::SampleLayer {
   public:
    ImpostorLab() : SampleLayer("Impostor lab") {}

   private:
    void Build() override {
        // The tree of the scene is what the atlas is compared with: every triangle of it, from any distance.
        se::AutoClusters::SetEnabled(false);
        side_   = std::clamp(samples::Args().count > 0 ? samples::Args().count : kUsual, kFewest, kMost);
        size_   = options.size;
        dome_   = static_cast<int>(options.dome);
        loaded_ = tree_.Load(samples::Args().model, why_);
        if (!loaded_) {
            SE_LOG_ERROR("[impostor] cannot read '{}': {}", samples::Args().model, why_);
            return;
        }
        baker_ = std::make_unique<lab::AtlasBaker>();
        Bake();
    }

    void OnDetach() override {
        baker_.reset();
        tree_ = {};
        SampleLayer::OnDetach();
    }

    bool ShowsClusters() const override { return false; }

    void Bake() {
        const lab::ViewGrid grid(side_, static_cast<lab::Dome>(dome_));
        measure_  = grid.Measure();
        selected_ = -1;
        baker_->Start(tree_, grid, size_);
        PlaceCameras(grid);
    }

    void Frame(float) override {
        if (!loaded_ || !baker_->Step(tree_)) return;
        const lab::AtlasCheck check = baker_->Check();
        std::printf("## atlas: %d cameras (%d distinct), %d px, %d px a picture, %.2f cm a texel, gap %.1f mean %.1f most degrees, empty %d, clipped %d\n",
                    measure_.cameras, measure_.distinct, baker_->Pixels(), baker_->FramePixels(), baker_->TexelSize() * 100.0f, measure_.meanGap,
                    measure_.mostGap, check.empty, check.clipped);
        if (!options.out.empty() && !savedFirst_) Save(options.out), savedFirst_ = true;
        std::fflush(stdout);
    }

    void Save(const std::string& folder) {
        saved_ = baker_->Save(folder) ? "Saved in " + folder : "Could not write in " + folder;
        std::printf("## %s\n", saved_.c_str());
    }

    // --- The scene

    glm::vec3 CameraAt(const glm::vec3& toEye) const { return tree_.center + toEye * tree_.radius * kCameraRing; }

    void PlaceCameras(const lab::ViewGrid& grid) {
        bodies_.clear(), lenses_.clear(), lines_.clear();
        // Small enough to stand apart when they are many.
        const float scale = std::min(0.16f, 0.9f / static_cast<float>(grid.Side())) * tree_.radius;
        for (int row = 0; row < grid.Side(); ++row)
            for (int column = 0; column < grid.Side(); ++column) {
                const lab::ViewFrame view = grid.Frame(column, row);
                const glm::vec3      at   = CameraAt(view.toEye);
                const glm::mat4      turn(glm::vec4(view.right, 0.0f), glm::vec4(view.up, 0.0f), glm::vec4(view.toEye, 0.0f), glm::vec4(at, 1.0f));
                bodies_.push_back(glm::scale(turn, glm::vec3(0.6f, 0.6f, 1.0f) * scale));
                lenses_.push_back(glm::scale(glm::translate(turn, {0.0f, 0.0f, -0.7f * scale}), glm::vec3(0.35f, 0.35f, 0.4f) * scale));
                if (column + 1 < grid.Side()) Line(at, CameraAt(grid.ToEye(column + 1, row)));
                if (row + 1 < grid.Side()) Line(at, CameraAt(grid.ToEye(column, row + 1)));
            }
    }

    void Line(const glm::vec3& a, const glm::vec3& b) {
        const glm::vec3 along = b - a;
        const float     length = glm::length(along);
        if (length < 1e-4f) return;
        const glm::vec3 z     = along / length;
        const glm::vec3 x     = glm::normalize(glm::cross(std::abs(z.y) > 0.9f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 1.0f, 0.0f), z));
        const float     thick = 0.006f * tree_.radius;
        lines_.push_back(glm::scale(glm::mat4(glm::vec4(x, 0.0f), glm::vec4(glm::cross(z, x), 0.0f), glm::vec4(z, 0.0f), glm::vec4(0.5f * (a + b), 1.0f)),
                                    {thick, thick, length}));
    }

    void Submit(se::SceneRenderer& r) override {
        if (!loaded_) return;
        if (showTree_)
            for (const lab::TreePart& part : tree_.parts) r.Submit(part.mesh, material_, glm::mat4(1.0f), true, true, tree_.radius, part.look);
        // (From under the ground the whole sphere's lower cameras would not be seen.)
        if (dome_ == static_cast<int>(lab::Dome::Upper)) Floor(r, tree_.foot, 400.0f, {0.22f, 0.22f, 0.21f});
        if (!showCameras_) return;
        const auto cube = se::MeshManager::GetPrimitive(se::PrimitiveMeshType::Cube);
        const auto put  = [&](const std::vector<glm::mat4>& places, const std::shared_ptr<se::TextureMaterial>& look) {
            for (const glm::mat4& place : places) r.Submit(cube, material_, place, false, true, tree_.radius, look);
        };
        put(lines_, lineLook_);
        put(lenses_, lensLook_);
        for (size_t i = 0; i < bodies_.size(); ++i) {
            const bool chosen = static_cast<int>(i) == selected_;
            r.Submit(cube, material_, chosen ? glm::scale(bodies_[i], glm::vec3(1.6f)) : bodies_[i], false, true, tree_.radius, chosen ? chosenLook_ : bodyLook_);
        }
    }

    // --- The panels

    void Panel() override {
        if (!loaded_) {
            ImGui::Text("Cannot read '%s': %s", samples::Args().model.c_str(), why_.c_str());
            ImGui::TextUnformatted("Give a tree with --model file.gltf");
            return;
        }
        ImGui::SeparatorText("Cameras");
        bool changed = false;
        ImGui::SliderInt("A side", &side_, kFewest, kMost, "%d", ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::IsItemDeactivatedAfterEdit();
        static constexpr int kPresets[] = {4, 6, 8, 12, 16, 24, 32};
        for (const int preset : kPresets) {
            ImGui::PushID(preset);
            if (preset != kPresets[0]) ImGui::SameLine();
            if (ImGui::SmallButton(std::to_string(preset).c_str())) side_ = preset, changed = true;
            ImGui::PopID();
        }
        ImGui::Text("%d x %d = %d cameras", side_, side_, side_ * side_);
        static const char* const kDomes[] = {"Upper half", "Whole sphere"};
        changed |= ImGui::Combo("Around", &dome_, kDomes, IM_ARRAYSIZE(kDomes));
        static constexpr int kSizes[] = {1024, 2048, 4096, 8192};
        if (ImGui::BeginCombo("Atlas", std::to_string(size_).c_str())) {
            for (const int size : kSizes)
                if (ImGui::Selectable(std::to_string(size).c_str(), size == size_)) size_ = size, changed = true;
            ImGui::EndCombo();
        }
        if (changed) Bake();

        ImGui::SeparatorText("What it gives");
        ImGui::Text("Picture   %d x %d px", baker_->FramePixels(), baker_->FramePixels());
        ImGui::Text("Texel     %.2f cm of the tree", baker_->TexelSize() * 100.0f);
        ImGui::Text("Gap       %.1f deg mean, %.1f most", measure_.meanGap, measure_.mostGap);
        if (measure_.distinct < measure_.cameras) ImGui::Text("%d of them repeat a direction", measure_.cameras - measure_.distinct);
        ImGui::SeparatorText("Scene");
        ImGui::Checkbox("Cameras", &showCameras_);
        ImGui::SameLine();
        ImGui::Checkbox("Tree", &showTree_);
        AtlasWindow();
    }

    void AtlasWindow() {
        const ImVec2 screen = ImGui::GetIO().DisplaySize;
        const float  room   = std::min(screen.x * 0.5f, screen.y - 90.0f);
        ImGui::SetNextWindowPos({screen.x - room - 30.0f, 12.0f}, ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize({room + 16.0f, room + 64.0f}, ImGuiCond_FirstUseEver);
        ImGui::Begin("Atlas");
        static const char* const kViews[] = {"Colour", "Normal", "Depth", "Coverage"};
        ImGui::SetNextItemWidth(120.0f);
        ImGui::Combo("##view", &view_, kViews, IM_ARRAYSIZE(kViews));
        ImGui::SameLine();
        ImGui::Checkbox("Grid", &showGrid_);
        ImGui::SameLine();
        if (ImGui::Button("Save PNG")) Save(options.out.empty() ? "atlas" : options.out);
        ImGui::SameLine();
        if (!baker_->Done()) ImGui::Text("%d of %d", baker_->Taken(), baker_->Grid().Count());
        else ImGui::TextUnformatted(saved_.c_str());

        const ImVec2 left = ImGui::GetContentRegionAvail(), at = ImGui::GetCursorScreenPos();
        const float  wide = std::max(std::min(left.x, left.y), 64.0f);
        ImGui::Image(static_cast<ImTextureID>(baker_->Picture(static_cast<lab::AtlasView>(view_))), {wide, wide}, {0.0f, 1.0f}, {1.0f, 0.0f});
        const int   side = baker_->Grid().Side();
        const float cell = wide / static_cast<float>(side);
        selected_        = -1;
        if (ImGui::IsItemHovered()) {
            const ImVec2 mouse  = ImGui::GetMousePos();
            const int    column = std::clamp(static_cast<int>((mouse.x - at.x) / cell), 0, side - 1);
            const int    down   = std::clamp(static_cast<int>((mouse.y - at.y) / cell), 0, side - 1);
            selected_           = (side - 1 - down) * side + column;
            ImGui::GetWindowDrawList()->AddRect({at.x + cell * column, at.y + cell * down}, {at.x + cell * (column + 1), at.y + cell * (down + 1)},
                                                IM_COL32(255, 120, 30, 255), 0.0f, 0, 2.0f);
        }
        if (showGrid_) DrawGrid({at.x, at.y}, cell, side);
        ImGui::End();
    }

    // Lines from picture to picture: each crossing is a camera.
    static void DrawGrid(const glm::vec2& at, float cell, int side) {
        ImDrawList* draw  = ImGui::GetWindowDrawList();
        const float first = 0.5f * cell, last = (static_cast<float>(side) - 0.5f) * cell;
        for (int i = 0; i < side; ++i) {
            const float along = (static_cast<float>(i) + 0.5f) * cell;
            draw->AddLine({at.x + first, at.y + along}, {at.x + last, at.y + along}, IM_COL32(255, 255, 255, 170));
            draw->AddLine({at.x + along, at.y + first}, {at.x + along, at.y + last}, IM_COL32(255, 255, 255, 170));
        }
    }

    int  Views() const override { return 3; }
    void GoTo(int view) override {
        if (!loaded_) return;
        const float     r = tree_.radius;
        const glm::vec3 c = tree_.center;
        // The atlas covers the right of the window: the tree is kept in the left.
        if (view == 0) Look(c + glm::vec3(0.35f, 0.25f, 1.0f) * 6.4f * r, -92.0f, -11.0f);
        if (view == 1) Look(c + glm::vec3(0.0f, 1.0f, 0.35f) * 6.4f * r, -90.0f, -70.0f);
        if (view == 2) Look(c + glm::vec3(0.0f, 0.0f, 1.0f) * 2.2f * r, -90.0f, 0.0f);
    }

    lab::TreeModel                   tree_;
    std::unique_ptr<lab::AtlasBaker> baker_;
    lab::GridMeasure                 measure_;
    std::string                      why_, saved_;
    std::vector<glm::mat4>           bodies_, lenses_, lines_;
    std::shared_ptr<se::TextureMaterial> bodyLook_ = Flat({0.05f, 0.05f, 0.06f}), lensLook_ = Flat({0.25f, 0.3f, 0.35f}), lineLook_ = Flat({0.9f, 0.9f, 0.9f}),
                                         chosenLook_ = Flat({1.0f, 0.3f, 0.02f});
    int  side_ = kUsual, size_ = 2048, dome_ = 0, view_ = 0, selected_ = -1;
    bool loaded_ = false, showTree_ = true, showCameras_ = true, showGrid_ = false, savedFirst_ = false;
};

// Takes this program's own switches out of the command line; the others stay for samples::ParseArgs.
std::vector<char*> TakeLabArgs(int argc, char** argv) {
    std::vector<char*> rest{argv[0]};
    for (int i = 1; i < argc; ++i) {
        const std::string key = argv[i];
        if (i + 1 < argc && key == "--size") options.size = std::clamp(std::atoi(argv[++i]), 256, 8192);
        else if (i + 1 < argc && key == "--dome") options.dome = std::string(argv[++i]) == "whole" ? lab::Dome::Whole : lab::Dome::Upper;
        else if (i + 1 < argc && key == "--out") options.out = argv[++i];
        else rest.push_back(argv[i]);
    }
    return rest;
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<char*> rest = TakeLabArgs(argc, argv);
    if (!samples::ParseArgs(static_cast<int>(rest.size()), rest.data())) return 1;
    samples::HideWhileOpening();
    se::Application app({.Name = "Impostor lab", .WindowWidth = 1600, .WindowHeight = 900, .WindowDecorated = true, .VSync = true, .StartMaximized = false});
    samples::PlaceWindow();
    app.PushLayer<ImpostorLab>();
    return app.Run();
}
