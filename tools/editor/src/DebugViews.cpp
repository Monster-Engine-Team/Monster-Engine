#include "DebugViews.h"

#include <cstdio>
#include <algorithm>
#include <cstdlib>

#include <imgui.h>

#include "engine/console/ConsoleSystem.h"
#include "engine/core/ServiceLocator.h"
#include "engine/renderer/ClusterRenderer.h"
#include "engine/renderer/LeafVoxels.h"
#include "engine/renderer/Wind.h"
#include "engine/renderer/OverdrawView.h"
#include "engine/renderer/PictureMeter.h"
#include "engine/renderer/PostProcessPipeline.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/renderer/ScreenProbeGather.h"
#include "ui/Widgets.h"

namespace mst {
namespace {

using Source = DebugView::Source;
using Stages = se::gi::StageViews;
using Show   = se::OverdrawView::Show;

const DebugCategory kMeshClusters{
    "Mesh clusters",
    {{"triangles", "Triangles", "A colour for each triangle. What has no clusters keeps its look.",
      Source::Clusters, se::ClusterRenderer::kViewTriangles},
     {"clusters", "Clusters", "A colour for each cluster. What has no clusters keeps its look.",
      Source::Clusters, se::ClusterRenderer::kViewClusters},
     {"groups", "Groups", "A colour for each group of clusters simplified together.",
      Source::Clusters, se::ClusterRenderer::kViewGroups},
     {"levels", "Levels of detail", "Blue: full detail. Then cyan, green, yellow, red: coarser.",
      Source::Clusters, se::ClusterRenderer::kViewLevels},
     {"leaf_voxels", "Leaf voxels", "Orange: leaves drawn as voxels. Grey: triangles.",
      Source::Clusters, se::ClusterRenderer::kViewVoxels}}};

const DebugCategory kSurfaces{
    "Surfaces",
    {{"unlit", "Colours without light", "Each surface in its own colour.", Source::Unlit, 1},
     {"normals", "Normals", "The way a surface faces, as a colour.", Source::Surface, 2},
     {"roughness", "Roughness", "Black: smooth. White: rough.", Source::Surface, 3},
     {"metallic", "Metallic", "White: metal.", Source::Surface, 4},
     {"emissive", "Emissive", "The light a surface gives off. Animated models keep their look.",
      Source::Surface, 15}}};

const DebugCategory kLight{
    "Light and shadow",
    {{"ao", "Ambient occlusion", "White: open. Black: shut in.", Source::Surface, 1},
     {"sun", "Sun alone", "The sun's light with its shadow. Animated models keep their look.",
      Source::Surface, 11},
     {"lamps", "Lamps alone", "Point and spot lights. Animated models keep their look.",
      Source::Surface, 12},
     {"sky", "Diffuse light of the sky", "Animated models keep their look.", Source::Surface, 8},
     {"reflections", "Reflected light", "Animated models keep their look.", Source::Surface, 7},
     {"baked", "Baked light", "On white. Animated models keep their look.", Source::Surface, 13},
     {"baked_texels", "Baked light: texels",
      "Orange lines: the map's texels. Blue: lit by the light probes.", Source::Surface, 14},
     {"cascades", "Shadow cascades", "A tint for each of the sun's shadow maps.", Source::Cascades,
      1}}};

const DebugCategory kVoxels{
    "Voxels",
    {{"voxel_light", "Light",
      "Red: no voxel, still (a gap). Yellow: no voxel, moves (meant). Dark grey: out of reach.",
      Source::Gi, 2},
     {"voxel_color", "Colour",
      "Red: no voxel, still (a gap). Yellow: no voxel, moves (meant). Dark grey: out of reach.",
      Source::Gi, 3},
     {"voxel_levels", "Levels and gaps",
      "Green, cyan, blue, violet: level 0 to 3. Red: no voxel, still. Yellow: no voxel, moves.",
      Source::Gi, 6},
     {"voxel_seen", "Seen from the camera: light", "The voxels as a ray of the GI meets them.",
      Source::Gi, Stages::kRaysSee},
     {"voxel_shape", "Seen from the camera: shape",
      "Red, green, blue: a side along x, y, z. Magenta: a surface's back.", Source::Gi,
      Stages::kRaysMeet},
     {"voxel_bounce", "Light from other surfaces", "As each voxel is given it, between blocks.",
      Source::Gi, Stages::kBounceRead},
     {"voxel_block", "Light from other surfaces: blocks", "As each block of voxels holds it.",
      Source::Gi, Stages::kBounceBlock},
     {"voxel_received", "All light received", "What a voxel sends back, over its colour.",
      Source::Gi, Stages::kVoxelLight},
     {"voxel_state", "State of the blocks",
      "Green: updates so far. Blue: holds two surfaces. Red: no light yet.", Source::Gi,
      Stages::kBlockState},
     {"voxel_uneven", "Uneven blocks", "Red: brighter than its neighbours. Blue: darker.",
      Source::Gi, Stages::kBlockUneven}}};

const DebugCategory kGi{
    "Global illumination",
    {{"gi", "GI alone", "The light from round about, on white.", Source::Gi, 1},
     {"gi_ao", "GI and short range occlusion", "The two multiplied.", Source::Gi, 5},
     {"short_ao", "Short range occlusion", "White: open. Black: shut in.", Source::Gi, 4},
     {"gi_source", "Where the light comes from",
      "Red: the screen. Green: voxels and world probes. Blue: the sky.", Source::Gi, 7},
     {"gi_surfaces", "Surfaces the GI is given",
      "The normal as a colour. Black: none there. Magenta or red: a bad normal.", Source::Gi, 10},
     {"gi_gathered", "Light before the history", "This frame's light alone.", Source::Gi, 15},
     {"gi_history", "History kept", "Green: frames kept. Blue: fast update. Red: history lost.",
      Source::Gi, 9},
     {"gi_change", "Change since the last frame", "Black: none. Red: 10 %. Yellow: 20 % and over.",
      Source::Gi, 8},
     {"gi_trail", "Trail behind what moves",
      "What was uncovered lately. Red: brighter than beside it. Blue: darker.", Source::Gi, 11},
     {"gi_uncovered", "Uncovered and moving",
      "Orange: uncovered now. Red: from nothing. Yellow to black: a few frames ago. Blue: moves.",
      Source::Gi, 12}}};

const DebugCategory kProbes{
    "Screen probes",
    {{"rays_traced", "Rays as traced", "The nearest probe's light, before the filter.", Source::Gi,
      13},
     {"rays_filtered", "Rays as filtered", "The nearest probe's light, after the filter.",
      Source::Gi, 14},
     {"rays_uneven", "Uneven rays",
      "The brightest ray over the mean. Black: 1. Blue: 4. Green: 16. Red: 64.", Source::Gi, 16},
     {"gi_steps", "Six steps at once",
      "Above: voxels' light, rays as traced, filtered. Below: gathered, GI, GI and occlusion.",
      Source::Gi, 17}}};

const DebugCategory kWorldProbes{
    "World probes",
    {{"world_light", "Light", "What they hold for each surface. Dim magenta: no probe there.",
      Source::Gi, 18},
     {"world_age", "Age of the light",
      "Green: this frame. Yellow: a round ago. Red: two and over. Magenta stripes: missing.",
      Source::Gi, 19},
     {"world_atlas", "Atlas", "A tile for each probe. Black: free. Dark blue: nothing seen.",
      Source::Gi, 20}}};

const DebugCategory kCascades{
    "Radiance cascades",
    {{"cascade1", "From the first cascade on", "This frame's rays.", Source::Gi, Stages::kCascade1},
     {"cascade2", "From the second", "This frame's rays.", Source::Gi, Stages::kCascade2},
     {"cascade3", "From the third", "This frame's rays.", Source::Gi, Stages::kCascade3},
     {"cascade1_kept", "First, with its history", "", Source::Gi, Stages::kCascade1Kept},
     {"cascade_cover", "Directions with light",
      "Green: their share. Blue: frames kept. Red: a probe no block answers for.", Source::Gi,
      Stages::kCoverage},
     {"cascade_distance", "How far the light comes from",
      "Red: before the first cascade. Green: up to the third. Blue: beyond.", Source::Gi,
      Stages::kFromHowFar}}};

const DebugCategory kOverdraw{
    "Overdraw",
    {{"overdraw", "Times shaded",
      "How often a pixel was worked out. Slow while it is shown: judge no frame rate by it.",
      Source::Overdraw, static_cast<int>(Show::Shaded)},
     {"overdraw_layers", "Layers", "All triangles over a pixel, hidden ones too.",
      Source::Overdraw, static_cast<int>(Show::Layers)},
     {"overdraw_written", "Times written", "Times shaded, less what a cut-out left out.",
      Source::Overdraw, static_cast<int>(Show::Written)},
     {"overdraw_lanes", "Cost of small triangles",
      "Times shaded in the blocks of 2 x 2 pixels the GPU works in.", Source::Overdraw,
      static_cast<int>(Show::Lanes)}}};

se::PictureMeter* Meter(se::SceneRenderer& renderer) {
    auto* chain = renderer.GetPostProcessPipeline();
    return chain ? chain->GetPass<se::PictureMeter>() : nullptr;
}

// Why the views of a category have nothing to show; null: they have. The GI's rays end in the
// cascades or in the world probes, never in both.
const char* WhyEmpty(const std::string& category, se::SceneRenderer& renderer) {
    const bool cascades = renderer.ScreenProbes().Config().Split;
    if (category == kWorldProbes.name && cascades)
        return "Not in use: the radiance cascades take their place. SE_GI_SPLIT=0 brings them "
               "back.";
    if (category == kOverdraw.name && !se::vkgl::OverdrawSupported())
        return "Needs Vulkan and a graphics card with VK_EXT_fragment_shader_interlock.";
    if (category == kCascades.name && !cascades) return "Not in use: SE_GI_SPLIT is 0.";
    return nullptr;
}

}  // namespace

const std::vector<DebugCategory>& DebugCategories() {
    static const std::vector<DebugCategory> all{
        kMeshClusters, kOverdraw, kSurfaces, kLight, kVoxels, kGi, kProbes, kWorldProbes, kCascades};
    return all;
}

const DebugView* DebugViews::Find(const std::string& id) {
    for (const DebugCategory& category : DebugCategories())
        for (const DebugView& view : category.views)
            if (id == view.id) return &view;
    return nullptr;
}

void DebugViews::Set(se::SceneRenderer& renderer, const DebugView& view, bool on) {
    switch (view.source) {
        case Source::Surface:
            renderer.SetDebugMode(on ? view.number : 0);
            break;
        case Source::Unlit:
            renderer.SetUnlit(on);
            break;
        case Source::Cascades:
            renderer.SetVisualizeCascades(on);
            break;
        case Source::Clusters:
            se::ClusterRenderer::View() = on ? view.number : 0;
            break;
        case Source::Gi:
            renderer.ScreenProbes().Config().DebugView = on ? view.number : 0;
            break;
        case Source::Overdraw:  // (counted from one frame to the next: Begin)
            break;
    }
}

void DebugViews::Begin(se::SceneRenderer& renderer, int width, int height) {
    auto&      overdraw = se::OverdrawView::Get();
    const bool counts   = chosen_ && chosen_->source == Source::Overdraw;
    if (counts != counts_) overdraw.Set(counts, counts ? overdraw.Pass() : "geometry");
    counts_ = counts;
    overdraw.Within(static_cast<uint32_t>(width), static_cast<uint32_t>(height));
    if (counts) overdraw.SetShown(static_cast<Show>(chosen_->number));
    if (auto* meter = Meter(renderer)) meter->SetEnabled(meter_);
    if (chosen_) Set(renderer, *chosen_, true);
}

void DebugViews::End(se::SceneRenderer& renderer, int width, int height) const {
    if (counts_) se::OverdrawView::Get().DrawHere(width, height);
    if (auto* meter = Meter(renderer)) meter->SetEnabled(false);
    if (chosen_) Set(renderer, *chosen_, false);
}

void DebugViews::Menu(se::SceneRenderer& renderer) {
    if (ImGui::MenuItem("Final picture", nullptr, !chosen_)) chosen_ = nullptr;
    ImGui::Separator();
    for (const DebugCategory& category : DebugCategories()) {
        const char* empty = WhyEmpty(category.name, renderer);
        const bool  open  = ImGui::BeginMenu(category.name, !empty);
        if (empty && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", empty);
        if (!open) continue;
        for (const DebugView& view : category.views) {
            if (ImGui::MenuItem(view.name, nullptr, chosen_ == &view)) chosen_ = &view;
            if (view.legend[0]) ui::Tip(view.legend);
        }
        if (counts_ && category.name == kOverdraw.name) PassMenu();
        ImGui::EndMenu();
    }
    ImGui::Separator();
    if (ImGui::BeginMenu("Detail")) {
        DetailMenu(renderer);
        ImGui::EndMenu();
    }
    ImGui::MenuItem("Picture meter", nullptr, &meter_);
    ui::Tip("Histogram, waveform, vectorscope and false colour of the picture, and its exposure.");
    ImGui::MenuItem("Freeze the levels of detail", nullptr, &se::ClusterRenderer::Frozen());
    ui::Tip("Clusters and leaf voxels stay as they are, to look at them from near.");
    if (se::LeafVoxels::Enabled()) {
        ImGui::MenuItem("Leaf voxels fill their cells", nullptr, &se::LeafVoxels::Whole());
        ui::Tip("A voxel of leaves keeps the size of its cell, not the size its leaves cover from the camera.");
        if (ImGui::BeginMenu("Plain leaf voxels (a test)")) {
            static const char* const kPlain[] = {"As they are", "Colour, no other map", "One colour a material", "One colour, no bones"};
            for (int i = 0; i < 4; ++i) {
                ImGui::PushID(i);
                if (ImGui::MenuItem(kPlain[i], nullptr, se::LeafVoxels::Plain() == i)) se::LeafVoxels::Plain() = i;
                ImGui::PopID();
            }
            ImGui::EndMenu();
        }
    }
    if (se::gi::VoxelLighting* voxels = renderer.GetVoxelLighting()) {
        if (ImGui::MenuItem("Freeze the GI voxels", nullptr, voxels->Frozen()))
            voxels->SetFrozen(!voxels->Frozen());
        ui::Tip("The voxels and their light stay as they are.");
    }
}

bool DebugViews::Changes(se::SceneRenderer& renderer) const {
    auto* meter = meter_ ? Meter(renderer) : nullptr;
    return chosen_ || (meter && meter->Shows().falseColour);
}

void DebugViews::MeterWindow(se::SceneRenderer& renderer) {
    auto* meter = meter_ ? Meter(renderer) : nullptr;
    if (!meter) return;
    ImGui::SetNextWindowSize({ui::Em(44), ui::Em(34)}, ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Picture meter", &meter_)) meter->RenderUI();
    ImGui::End();
}

void DebugViews::PassMenu() {
    auto& overdraw = se::OverdrawView::Get();
    ImGui::Separator();
    if (ImGui::MenuItem("All passes", nullptr, overdraw.Pass() == "geometry"))
        overdraw.Set(true, "geometry");
    for (const se::vkgl::OverdrawPass& pass : se::vkgl::OverdrawPasses()) {
        if (!pass.depth || pass.fullScreen || pass.covered == 0) continue;
        char mean[32];
        std::snprintf(mean, sizeof mean, "%.1f x",
                      static_cast<double>(pass.shaded) / static_cast<double>(pass.covered));
        if (ImGui::MenuItem(pass.label.c_str(), mean, overdraw.Pass() == pass.label))
            overdraw.Set(true, pass.label);
    }
}

// By what the clusters and the GI's voxels are chosen: these change the final picture too, until
// reset.
void DebugViews::DetailMenu(se::SceneRenderer& renderer) {
    constexpr auto kSlider = ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp;
    ImGui::SetNextItemWidth(ui::Em(12));
    ImGui::SliderFloat("Cluster error, pixels", &se::ClusterRenderer::Pixels(), 0.25f, 64.0f,
                       "%.2f", kSlider);
    ui::Tip(
        "How far a coarser cluster may be from the full mesh on the screen. Higher: coarser "
        "clusters nearer to the camera.");
    if (se::LeafVoxels::Enabled()) {
        ImGui::SetNextItemWidth(ui::Em(12));
        ImGui::SliderFloat("Leaf voxel, pixels", &se::LeafVoxels::Pixels(), 0.25f, 64.0f, "%.2f",
                           kSlider);
        ui::Tip(
            "How large a voxel of a tree's leaves may be on the screen. Higher: leaves turn into "
            "voxels nearer to the camera.");
        ImGui::SetNextItemWidth(ui::Em(12));
        ImGui::SliderFloat("Wind, m/s", &se::Wind::Speed(), 0.0f, 30.0f, "%.1f",
                           ImGuiSliderFlags_AlwaysClamp);
        ui::Tip(
            "10 m above the ground. 4: a breeze that keeps the twigs moving. 15: whole trees sway. "
            "0: nothing moves.");
        ImGui::SetNextItemWidth(ui::Em(12));
        ImGui::SliderFloat("Wind blows to, degrees", &se::Wind::Way(), 0.0f, 360.0f, "%.0f",
                           ImGuiSliderFlags_AlwaysClamp);
        ui::Tip("0: along +X, 90: along +Z.");
        ImGui::SetNextItemWidth(ui::Em(12));
        ImGui::SliderFloat("Still under, pixels", &se::Wind::StillUnder(), 0.0f, 64.0f, "%.2f",
                           ImGuiSliderFlags_AlwaysClamp);
        ui::Tip(
            "A plant whose top the wind moves by less than this on the screen stands still. Higher: "
            "trees stop swaying nearer to the camera. 0: all of them sway.");
    }
    if (const se::gi::VoxelLighting* voxels = renderer.GetVoxelLighting()) {
        ImGui::SetNextItemWidth(ui::Em(12));
        ImGui::SliderFloat("Finest GI voxel, m", &voxel_, 0.05f, 2.0f, "%.3f", kSlider);
        if (ImGui::IsItemDeactivatedAfterEdit())  // (all the voxels are made again)
            renderer.SetGiVoxels(voxel_, renderer.GiVoxelRes());
        else if (!ImGui::IsItemActive())
            voxel_ = renderer.GiVoxelSize() > 0.0f ? renderer.GiVoxelSize() : voxels->VoxelSize(0);
        ui::Tip(
            "Each further level has voxels twice as large. Larger: the finest level reaches "
            "further.");
    }
    if (ImGui::Button("Reset")) {
        se::ClusterRenderer::Pixels() = 1.0f;
        se::LeafVoxels::Pixels()      = se::LeafVoxels::kPixels;
        se::Wind::Speed()             = se::Wind::kBreeze;
        se::Wind::StillUnder()        = se::Wind::kStillUnder;
        renderer.SetGiVoxels(0.0f, renderer.GiVoxelRes());
    }
}

void DebugViews::AddCommand() {
    se::ConsoleSystem::Get().RegisterCommand(
        "debug_view", "Shows one of the renderer's debug views in the viewport",
        "debug_view [id|off]", [this](const std::vector<std::string>& args) {
            auto& console = se::ConsoleSystem::Get();
            if (args.empty()) {
                for (const DebugCategory& category : DebugCategories())
                    for (const DebugView& view : category.views)
                        console.AddOutput(std::string(view.id) + ": " + category.name + ", " +
                                          view.name);
                return;
            }
            const DebugView* found = Find(args[0]);
            if (!found && args[0] != "off") {
                console.AddOutput("No such view: debug_view lists them");
                return;
            }
            Choose(found);
        });
    se::ConsoleSystem::Get().RegisterCommand(
        "debug_meter", "Opens the picture meter, with or without false colour, or closes it",
        "debug_meter <on|false_colour|off>", [this](const std::vector<std::string>& args) {
            meter_ = !args.empty() && args[0] != "off";
            if (auto* meter = Meter(se::ServiceLocator::Get().GetSceneRenderer()))
                meter->Shows().falseColour = meter_ && args[0] == "false_colour";
        });
    se::ConsoleSystem::Get().RegisterCommand(
        "debug_freeze", "Keeps the levels of detail, or the GI's voxels, as they are",
        "debug_freeze <levels|gi|off>", [](const std::vector<std::string>& args) {
            const std::string what = args.empty() ? "" : args[0];
            if (what != "levels" && what != "gi" && what != "off") {
                se::ConsoleSystem::Get().AddOutput("debug_freeze <levels|gi|off>");
                return;
            }
            se::ClusterRenderer::Frozen() = what == "levels";
            if (auto* gi = se::ServiceLocator::Get().GetSceneRenderer().GetVoxelLighting())
                gi->SetFrozen(what == "gi");
        });
    se::ConsoleSystem::Get().RegisterCommand(
        "debug_leaf_pixels", "How many pixels a voxel of a tree's leaves may cover",
        "debug_leaf_pixels <pixels>", [](const std::vector<std::string>& args) {
            const float pixels = args.empty() ? 0.0f : std::strtof(args[0].c_str(), nullptr);
            if (pixels > 0.0f) se::LeafVoxels::Pixels() = pixels;
            se::ConsoleSystem::Get().AddOutput(std::to_string(se::LeafVoxels::Pixels()));
        });
    se::ConsoleSystem::Get().RegisterCommand(
        "debug_triangle_test", "A test: no cluster triangle left out for being hidden (1), none looked at (2)",
        "debug_triangle_test <0 to 2>", [](const std::vector<std::string>& args) {
            if (!args.empty()) se::ClusterRenderer::TriangleTest() = std::clamp(std::atoi(args[0].c_str()), 0, 2);
            se::ConsoleSystem::Get().AddOutput(std::to_string(se::ClusterRenderer::TriangleTest()));
        });
    se::ConsoleSystem::Get().RegisterCommand(
        "debug_leaf_plain", "A test: leaf voxels without their maps (1), of one colour (2), and without bones (3)",
        "debug_leaf_plain <0 to 3>", [](const std::vector<std::string>& args) {
            if (!args.empty()) se::LeafVoxels::Plain() = std::clamp(std::atoi(args[0].c_str()), 0, 3);
            se::ConsoleSystem::Get().AddOutput(std::to_string(se::LeafVoxels::Plain()));
        });
    se::ConsoleSystem::Get().RegisterCommand(
        "debug_fly", "Takes the viewport's camera forward, to time frames while it moves",
        "debug_fly <m/s> <seconds>", [this](const std::vector<std::string>& args) {
            flySpeed_ = args.size() > 1 ? std::strtof(args[0].c_str(), nullptr) : 0.0f;
            flyFor_   = args.size() > 1 ? std::strtof(args[1].c_str(), nullptr) : 0.0f;
        });
    se::ConsoleSystem::Get().RegisterCommand(
        "wind", "How fast the wind blows, and where to", "wind <m/s> [degrees]",
        [](const std::vector<std::string>& args) {
            if (!args.empty())
                se::Wind::Speed() = std::max(std::strtof(args[0].c_str(), nullptr), 0.0f);
            if (args.size() > 1) se::Wind::Way() = std::strtof(args[1].c_str(), nullptr);
            se::ConsoleSystem::Get().AddOutput(std::to_string(se::Wind::Speed()) + " m/s to " +
                                               std::to_string(se::Wind::Way()) + " degrees");
        });
}

}  // namespace mst
