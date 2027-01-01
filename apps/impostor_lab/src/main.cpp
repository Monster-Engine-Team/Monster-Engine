// Octahedral impostors: a tree, the cameras that photograph it from all round, the atlas their pictures make, and the card that
// stands for the tree.
//
//   impostor_lab --model tree.gltf [--count 6] [--size 2048] [--dome upper|whole] [--out folder]
//                [--show both|tree|card|forest|none] [--strips 8] [--blend 3] [--relief 1] [--cutoff 0.5] [--soft 0] [--steps 1] [--miss 5] [--sharp 4] [--field 1] [--finer 1.5] [--fill 0.6] [--taa 1] [--fxaa 1] [--forest 16] [--orbit turn,height,away] [--bare 1]
//
// --count: cameras along each side of the grid (6: 36 cameras). --out: saves the first atlas there once it is whole.
// --strips: the card's (0: the whole square). --forest: trees along each side. --orbit: the camera round the tree, degrees and
// radii. --bare: no cameras and no atlas window. The rest of the command line is the cluster samples' (SampleBase.h):
// --capture x.bmp takes a picture of the window and ends.
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <gtc/matrix_transform.hpp>
#include <string>
#include <vector>

#include "SampleBase.h"
#include "TreeModel.h"
#include "engine/Application.h"
#include "engine/Log.h"
#include "engine/impostor/AtlasBaker.h"
#include "engine/impostor/ImpostorCard.h"
#include "engine/renderer/AutoClusters.h"
#include "engine/renderer/FXAAPass.h"
#include "engine/renderer/GpuMarks.h"
#include "engine/renderer/PostProcessPipeline.h"
#include "engine/resources/MeshManager.h"

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

namespace {

constexpr int   kFewest = 2, kMost = 32, kUsual = 6;  // cameras a side
constexpr float kCameraRing = 1.5f;                   // how far from the tree they are shown, in its radii: what they see has no perspective

constexpr float kBeside     = 2.1f;                   // how far from the tree its card stands, in radii
constexpr float kForestStep = 1.1f;                   // from one tree of the forest to the next, in radii
constexpr float kMarksEvery = 2.0f;                   // s between two readings of what the GPU took

enum class Show { Both, Tree, Card, Forest, Nothing };
constexpr const char* kShows[] = {"Tree and card", "Tree", "Card in its place", "Forest of cards", "Nothing"};
constexpr const char* kShowNames[] = {"both", "tree", "card", "forest", "none"};

struct LabOptions {
    int               size = 2048, show = 0, forest = 16;
    lab::Dome         dome = lab::Dome::Upper;
    lab::StripOptions card;
    bool              bare = false, orbits = false, taa = true, fxaa = true;
    glm::vec3         orbit{0.0f};  // degrees round, degrees up, radii away
    std::string       out;
};
LabOptions options;

std::shared_ptr<se::TextureMaterial> Flat(const glm::vec3& colour) {
    auto look             = std::make_shared<se::TextureMaterial>();
    look->BaseColor       = glm::vec4(colour, 1.0f);
    look->RoughnessFactor = 0.6f;
    return look;
}

// atlas_colour.png and atlas_normal_depth.png into `folder`. Waits for the GPU. False: one could not be written.
bool SaveAtlas(const lab::AtlasBaker& baker, const std::string& folder) {
    std::error_code ignored;
    std::filesystem::create_directories(folder, ignored);
    const int n = baker.Pixels();
    stbi_flip_vertically_on_write(1);
    const auto write = [&](const char* name, int picture) { return stbi_write_png((folder + "/" + name).c_str(), n, n, 4, baker.Read(picture).data(), n * 4) != 0; };
    const bool colour = write("atlas_colour.png", lab::AtlasBaker::kColour);
    return write("atlas_normal_depth.png", lab::AtlasBaker::kNormalDepth) && colour;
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
        card_  = std::make_unique<lab::ImpostorCard>();
        show_ = options.show, forestSide_ = options.forest, cut_ = options.card, showCameras_ = showAtlas_ = !options.bare;
        PlantForest();
        Marks().On = true;
        Bake();
    }

    void OnDetach() override {
        card_.reset();
        baker_.reset();
        tree_ = {};
        SampleLayer::OnDetach();
    }

    bool ShowsClusters() const override { return false; }

    void Bake() {
        const lab::ViewGrid grid(side_, static_cast<lab::Dome>(dome_));
        measure_  = grid.Measure();
        selected_ = -1;
        baker_->Start(tree_, grid, size_, cut_.field ? lab::Alpha::Distance : lab::Alpha::Share);
        PlaceCameras(grid);
    }

    static se::GpuMarks& Marks() { return se::Application::Get().GetRenderer().GetSceneRenderer().GiMarks(); }

    void Frame(float dt) override {
        if (!loaded_) return;
        ReadMarks(dt);
        se::SceneRenderer& r = se::Application::Get().GetRenderer().GetSceneRenderer();
        r.SetTaa(options.taa);
        if (auto* post = r.GetPostProcessPipeline())
            if (auto* fxaa = post->GetPass<se::FXAAPass>()) fxaa->SetEnabled(options.fxaa);
        if (!baker_->Step(tree_)) return;
        card_->Make(tree_, baker_->Grid(), lab::Develop(*baker_, cut_), cut_);
        TellCard();
        const lab::AtlasCheck check = baker_->Check();
        std::printf("## atlas: %d cameras (%d distinct), %d px, %d px a picture, %.2f cm a texel, gap %.1f mean %.1f most degrees, empty %d, clipped %d\n",
                    measure_.cameras, measure_.distinct, baker_->Pixels(), baker_->FramePixels(), baker_->TexelSize() * 100.0f, measure_.meanGap,
                    measure_.mostGap, check.empty, check.clipped);
        if (!options.out.empty() && !savedFirst_) Save(options.out), savedFirst_ = true;
        std::fflush(stdout);
    }

    void TellCard() const {
        std::printf("## card: %d strips, %.1f %% of the whole square, %d triangles\n", cut_.strips, card_->Area() * 100.0f, card_->Triangles());
    }

    // What the passes the cards are drawn in took on the GPU: a mean over the last frames.
    void ReadMarks(float dt) {
        sinceMarks_ += dt;
        if (sinceMarks_ < kMarksEvery) return;
        sinceMarks_ = 0.0f;
        double all  = 0.0;
        drawMs_ = shadowMs_ = lightMs_ = 0.0;
        for (const se::GpuMarks::Mean& m : Marks().Means()) {
            all += m.Ms;
            if (m.Name == "gbuffer: kept cutouts") drawMs_ = m.Ms;
            if (m.Name == "scene: kept") lightMs_ = m.Ms;
            if (m.Name.find("shadow") != std::string::npos || m.Name.find("sun") != std::string::npos) shadowMs_ += m.Ms;
            if (options.bare && m.Ms > 0.05) std::printf("##   %s %.3f ms\n", m.Name.c_str(), m.Ms);
        }
        std::printf("## gpu: cards %.3f ms, sun maps %.3f ms, their light %.3f ms, all marks %.3f ms\n", drawMs_, shadowMs_, lightMs_, all);
        std::fflush(stdout);
        Marks().Reset();
    }

    void Save(const std::string& folder) {
        saved_ = SaveAtlas(*baker_, folder) ? "Saved in " + folder : "Could not write in " + folder;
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

    // Rows of trees away from the camera, each turned and sized its own way.
    void PlantForest() {
        forest_.clear();
        const float step = kForestStep * tree_.radius;
        const auto  part = [](int i, float by) { return glm::fract(static_cast<float>(i) * by); };
        for (int i = 0; i < forestSide_ * forestSide_; ++i) {
            const glm::vec3 foot((static_cast<float>(i % forestSide_) - 0.5f * static_cast<float>(forestSide_ - 1) + 0.5f * part(i, 0.618f)) * step, tree_.foot,
                                 -(static_cast<float>(i / forestSide_) + 0.5f * part(i, 0.755f)) * step);
            const glm::mat4 turned = glm::rotate(glm::translate(glm::mat4(1.0f), foot), part(i, 0.414f) * 6.2832f, {0.0f, 1.0f, 0.0f});
            const glm::mat4 sized  = glm::scale(turned, glm::vec3(0.8f + 0.4f * part(i, 0.569f)));
            forest_.push_back(glm::translate(sized, {-tree_.center.x, -tree_.foot, -tree_.center.z}));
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
        const Show show = static_cast<Show>(show_);
        if (show == Show::Both || show == Show::Tree)
            for (const lab::PlantPart& part : tree_.parts) r.Submit(part.mesh, material_, glm::mat4(1.0f), true, true, tree_.radius, part.look);
        if (card_->Ready() && show == Show::Forest) r.SubmitBatch(card_->Mesh(), material_, card_->Look(), forest_.data(), nullptr, forest_.size());
        else if (card_->Ready() && (show == Show::Both || show == Show::Card)) {
            const float beside = show == Show::Both ? kBeside * tree_.radius : 0.0f;
            r.Submit(card_->Mesh(), material_, glm::translate(glm::mat4(1.0f), {beside, 0.0f, 0.0f}), true, true, tree_.radius, card_->Look());
        }
        // (From under the ground the whole sphere's lower cameras would not be seen.)
        if (dome_ == static_cast<int>(lab::Dome::Upper)) Floor(r, tree_.foot, 400.0f, {0.22f, 0.22f, 0.21f});
        if (!showCameras_ || show == Show::Forest) return;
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
        changed |= ImGui::Checkbox("Distance field", &cut_.field);
        if (changed) Bake();

        ImGui::SeparatorText("What it gives");
        ImGui::Text("Picture   %d x %d px", baker_->FramePixels(), baker_->FramePixels());
        ImGui::Text("Texel     %.2f cm of the tree", baker_->TexelSize() * 100.0f);
        ImGui::Text("Gap       %.1f deg mean, %.1f most", measure_.meanGap, measure_.mostGap);
        if (measure_.distinct < measure_.cameras) ImGui::Text("%d of them repeat a direction", measure_.cameras - measure_.distinct);
        CardControls();
        ImGui::SeparatorText("Scene");
        ImGui::Combo("Show", &show_, kShows, IM_ARRAYSIZE(kShows));
        if (static_cast<Show>(show_) == Show::Forest && ImGui::SliderInt("Trees a side", &forestSide_, 2, 64, "%d", ImGuiSliderFlags_AlwaysClamp)) PlantForest();
        ImGui::Checkbox("TAA", &options.taa);
        ImGui::SameLine();
        ImGui::Checkbox("FXAA", &options.fxaa);
        ImGui::Checkbox("Cameras", &showCameras_);
        ImGui::SameLine();
        ImGui::Checkbox("Atlas window", &showAtlas_);
        if (showAtlas_) AtlasWindow();
    }

    void CardControls() {
        ImGui::SeparatorText("Card");
        static constexpr int         kStrips[] = {0, 1, 4, 8, 16};
        static constexpr const char* kCuts[]   = {"Whole square", "One box", "4 strips", "8 strips", "16 strips"};
        int                          cut       = static_cast<int>(std::find(std::begin(kStrips), std::end(kStrips), cut_.strips) - std::begin(kStrips));
        bool                         changed   = ImGui::Combo("Cut", &cut, kCuts, IM_ARRAYSIZE(kCuts));
        if (changed) cut_.strips = kStrips[cut];
        static constexpr const char* kMixes[] = {"Nearest alone", "One picked by pixel", "Blended", "Traced"};
        int                          mix      = cut_.blended - 1;
        if (ImGui::Combo("Pictures", &mix, kMixes, IM_ARRAYSIZE(kMixes))) cut_.blended = mix + 1, changed = true;
        const auto slide = [&](const char* name, float& value, float from, float to) {
            ImGui::SliderFloat(name, &value, from, to, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            changed |= ImGui::IsItemDeactivatedAfterEdit();
        };
        slide("Soft cut-out", cut_.soft, 0.0f, 1.0f);
        slide("Nearest picture's weight", cut_.sharp, 1.0f, 8.0f);
        if (cut_.blended == 4) slide("Inside filled from (m)", cut_.fill, 0.1f, 7.0f);
        slide("Finer than a pixel", cut_.finer, 0.0f, 3.0f);
        slide("Relief", cut_.relief, 0.0f, 1.0f);
        ImGui::SliderInt("Relief steps", &cut_.steps, 1, 8, "%d", ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::IsItemDeactivatedAfterEdit();
        slide("Relief miss (m)", cut_.miss, 0.02f, 5.0f);
        if (changed && card_->Ready()) card_->Cut(cut_), TellCard();
        ImGui::Text("Area      %.0f %% of the square, %d triangles", card_->Area() * 100.0f, card_->Triangles());
        ImGui::Text("GPU       %.2f ms drawn, %.2f ms in the sun's maps", drawMs_, shadowMs_);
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

    int  Views() const override { return 5; }
    void GoTo(int view) override {
        if (!loaded_) return;
        const float     r = tree_.radius;
        const glm::vec3 c = tree_.center;
        if (options.orbits) return Orbit(options.orbit);
        if (view == 3) Look(c + glm::vec3(0.5f * kBeside, 0.1f, 4.0f) * r, -90.0f, -1.5f);
        if (view == 4) Look({c.x, tree_.foot + 1.7f, 1.2f * r}, -90.0f, 4.0f);
        // The atlas covers the right of the window: the tree is kept in the left.
        if (view == 0) Look(c + glm::vec3(0.35f, 0.25f, 1.0f) * 6.4f * r, -92.0f, -11.0f);
        if (view == 1) Look(c + glm::vec3(0.0f, 1.0f, 0.35f) * 6.4f * r, -90.0f, -70.0f);
        if (view == 2) Look(c + glm::vec3(0.0f, 0.0f, 1.0f) * 2.2f * r, -90.0f, 0.0f);
    }

    // `at`: degrees round the tree from the south, degrees over the horizon, radii away.
    void Orbit(const glm::vec3& at) {
        const float     turn = glm::radians(at.x), height = glm::radians(at.y);
        const glm::vec3 out(std::sin(turn) * std::cos(height), std::sin(height), std::cos(turn) * std::cos(height));
        Look(tree_.center + out * at.z * tree_.radius, glm::degrees(std::atan2(-out.z, -out.x)), -at.y);
    }

    lab::TreeModel                   tree_;
    std::unique_ptr<lab::ImpostorCard> card_;
    lab::StripOptions                cut_;
    std::vector<glm::mat4>           forest_;
    int                              show_ = 0, forestSide_ = 16;
    float                            sinceMarks_ = 0.0f;
    double                           drawMs_ = 0.0, shadowMs_ = 0.0, lightMs_ = 0.0;
    std::unique_ptr<lab::AtlasBaker> baker_;
    lab::GridMeasure                 measure_;
    std::string                      why_, saved_;
    std::vector<glm::mat4>           bodies_, lenses_, lines_;
    std::shared_ptr<se::TextureMaterial> bodyLook_ = Flat({0.05f, 0.05f, 0.06f}), lensLook_ = Flat({0.25f, 0.3f, 0.35f}), lineLook_ = Flat({0.9f, 0.9f, 0.9f}),
                                         chosenLook_ = Flat({1.0f, 0.3f, 0.02f});
    int  side_ = kUsual, size_ = 2048, dome_ = 0, view_ = 0, selected_ = -1;
    bool loaded_ = false, showAtlas_ = true, showCameras_ = true, showGrid_ = false, savedFirst_ = false;
};

// Takes this program's own switches out of the command line; the others stay for samples::ParseArgs.
std::vector<char*> TakeLabArgs(int argc, char** argv) {
    std::vector<char*> rest{argv[0]};
    for (int i = 1; i < argc; ++i) {
        const std::string key = argv[i];
        if (i + 1 < argc && key == "--size") options.size = std::clamp(std::atoi(argv[++i]), 256, 8192);
        else if (i + 1 < argc && key == "--dome") options.dome = std::string(argv[++i]) == "whole" ? lab::Dome::Whole : lab::Dome::Upper;
        else if (i + 1 < argc && key == "--out") options.out = argv[++i];
        else if (i + 1 < argc && key == "--show") options.show = std::max(0, static_cast<int>(std::find(std::begin(kShowNames), std::end(kShowNames), std::string(argv[++i])) - kShowNames)) % IM_ARRAYSIZE(kShowNames);
        else if (i + 1 < argc && key == "--strips") options.card.strips = std::clamp(std::atoi(argv[++i]), 0, 64);
        else if (i + 1 < argc && key == "--blend") options.card.blended = std::clamp(std::atoi(argv[++i]), 1, 4);
        else if (i + 1 < argc && key == "--relief") options.card.relief = std::clamp(static_cast<float>(std::atof(argv[++i])), 0.0f, 1.0f);
        else if (i + 1 < argc && key == "--cutoff") options.card.cutoff = std::clamp(static_cast<float>(std::atof(argv[++i])), 0.01f, 0.99f);
        else if (i + 1 < argc && key == "--soft") options.card.soft = std::clamp(static_cast<float>(std::atof(argv[++i])), 0.0f, 1.0f);
        else if (i + 1 < argc && key == "--steps") options.card.steps = std::clamp(std::atoi(argv[++i]), 1, 8);
        else if (i + 1 < argc && key == "--miss") options.card.miss = std::max(static_cast<float>(std::atof(argv[++i])), 0.001f);
        else if (i + 1 < argc && key == "--sharp") options.card.sharp = std::clamp(static_cast<float>(std::atof(argv[++i])), 1.0f, 16.0f);
        else if (i + 1 < argc && key == "--taa") options.taa = std::atoi(argv[++i]) != 0;
        else if (i + 1 < argc && key == "--fxaa") options.fxaa = std::atoi(argv[++i]) != 0;
        else if (i + 1 < argc && key == "--fill") options.card.fill = std::max(static_cast<float>(std::atof(argv[++i])), 0.0f);
        else if (i + 1 < argc && key == "--finer") options.card.finer = std::clamp(static_cast<float>(std::atof(argv[++i])), 0.0f, 4.0f);
        else if (i + 1 < argc && key == "--field") options.card.field = std::atoi(argv[++i]) != 0;
        else if (i + 1 < argc && key == "--forest") options.forest = std::clamp(std::atoi(argv[++i]), 2, 64);
        else if (i + 1 < argc && key == "--bare") options.bare = std::atoi(argv[++i]) != 0;
        else if (i + 1 < argc && key == "--orbit") options.orbits = std::sscanf(argv[++i], "%f,%f,%f", &options.orbit.x, &options.orbit.y, &options.orbit.z) == 3;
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
