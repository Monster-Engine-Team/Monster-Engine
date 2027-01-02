// The engine's own components, by name (ComponentRegistry.h).
#include "engine/ecs/AnimatorComponent.h"
#include "engine/ecs/BoneAttachmentComponent.h"
#include "engine/ecs/ComponentRegistry.h"
#include "engine/ecs/FoliageComponent.h"
#include "engine/ecs/ModelComponent.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/ecs/SkinnedModelComponent.h"
#include "engine/gameplay/Character.h"
#include "engine/gameplay/PlayerController.h"
#include "engine/navigation/NavigationObstacleComponent.h"
#include "engine/navigation/PathfindingAgentComponent.h"
#include "engine/physics/Collider.h"
#include "engine/physics/RigidbodyComponent.h"
#include "engine/resources/MaterialManager.h"
#include "engine/resources/MeshManager.h"
#include "engine/resources/ModelManager.h"
#include "engine/resources/TextureMaterialLoader.h"
#include "engine/ui/scene/UIComponents.h"

namespace se {
namespace {

constexpr const char* kModels = ".fbx .gltf .glb .obj";

void LoadMesh(Entity, MeshRenderComponent& mesh) {
    if (mesh.Mesh.empty()) return;  // (made in code)
    mesh.vertex_array = MeshManager::GetPrimitive(mesh.Mesh);
    if (!mesh.material) mesh.material = MaterialManager::GetDefaultMaterial();
    mesh.customTextureMaterial = LoadTextureMaterial(mesh.MaterialFile);
    mesh.UseCustomPBR          = mesh.customTextureMaterial != nullptr;
}

void StartClip(Entity entity, AnimatorComponent& anim) {
    anim.graph = nullptr;
    if (!entity.HasComponent<SkinnedModelComponent>()) return;
    const auto data = entity.GetComponent<SkinnedModelComponent>().GetModelData();
    if (!data) return;
    if (!anim.GraphFile.empty()) {
        anim.Init(data);
        anim.playing = anim.PlayGraph(anim.GraphFile) && anim.autoPlay;
        return;
    }
    if (anim.ClipFile.empty()) return;
    const bool loop = anim.loop;
    anim.Init(data);
    anim.PlayClip(anim.ClipFile, loop);
    anim.playing = anim.autoPlay && anim.currentClip;
}

constexpr const char* kPictures = ".png .jpg .jpeg .tga .bmp";
constexpr const char* kFonts    = ".ttf .otf";

// What the controls of an interface share.
template <typename T>
void Control(ComponentBuilder<T> control) {
    control.Field("interactable", &T::Interactable).Field("action", &T::Action).Field("target", &T::Target);
    control.Field("selected", &T::Selected);
}

void RegisterUI(ComponentRegistry& r) {
    r.Register<UICanvasComponent>("Canvas")
        .Category("UI")
        .Field("referenceSize", &UICanvasComponent::ReferenceSize).Step(1.0f)
        .Field("match", &UICanvasComponent::Match).Range(0, 1).Step(0.01f)
        .Field("order", &UICanvasComponent::Order)
        .Field("visible", &UICanvasComponent::Visible)
        .Field("navigation", &UICanvasComponent::Navigation)
        .Field("hoverFocuses", &UICanvasComponent::HoverFocuses)
        .Field("focusColor", &UICanvasComponent::FocusColor).Color();

    r.Register<UIRectComponent>("RectTransform")
        .Category("UI")
        .Field("anchorMin", &UIRectComponent::AnchorMin).Step(0.005f)
        .Field("anchorMax", &UIRectComponent::AnchorMax).Step(0.005f)
        .Field("pivot", &UIRectComponent::Pivot).Step(0.005f)
        .Field("position", &UIRectComponent::Position).Step(1.0f)
        .Field("size", &UIRectComponent::Size).Step(1.0f)
        .Field("rotation", &UIRectComponent::Rotation).Step(0.5f)
        .Field("scale", &UIRectComponent::Scale).Step(0.01f)
        .Field("opacity", &UIRectComponent::Opacity).Range(0, 1).Step(0.01f)
        .Field("visible", &UIRectComponent::Visible)
        .Field("stretchTurned", &UIRectComponent::StretchTurned);

    r.Register<UITiltComponent>("Tilt")
        .Category("UI")
        .Field("x", &UITiltComponent::X).Step(0.5f)
        .Field("y", &UITiltComponent::Y).Step(0.5f)
        .Field("distance", &UITiltComponent::Distance).Range(1, 100000).Step(5.0f)
        .Field("twoSided", &UITiltComponent::TwoSided);

    r.Register<UIImageComponent>("Image")
        .Category("UI")
        .Field("file", &UIImageComponent::File).File(kPictures)
        .Field("color", &UIImageComponent::Color).Color()
        .Field("radius", &UIImageComponent::Radius).Range(0, 10000).Step(0.5f)
        .Field("borderWidth", &UIImageComponent::BorderWidth).Range(0, 1000).Step(0.25f)
        .Field("borderColor", &UIImageComponent::BorderColor).Color()
        .Field("fit", &UIImageComponent::Fit).Options({"Stretch", "Contain", "Cover", "Slice"})
        .Field("slice", &UIImageComponent::Slice).Step(1.0f)
        .Field("fill", &UIImageComponent::Fill).Range(0, 1).Step(0.01f)
        .Field("fillFrom", &UIImageComponent::FillFrom).Options({"Left", "Right", "Top", "Bottom"})
        .Field("blocksMouse", &UIImageComponent::BlocksMouse)
        .Field("cutsChildren", &UIImageComponent::CutsChildren)
        .Field("part", &UIImageComponent::Part).Step(0.005f)
        .Field("sliceScale", &UIImageComponent::SliceScale).Range(0, 100).Step(0.01f);

    r.Register<UIEffectsComponent>("Effects")
        .Category("UI")
        .Field("gradient", &UIEffectsComponent::Gradient).Options({"None", "Linear", "Radial"})
        .Field("gradientColor", &UIEffectsComponent::GradientColor).Color()
        .Field("gradientFrom", &UIEffectsComponent::GradientFrom).Step(0.005f)
        .Field("gradientTo", &UIEffectsComponent::GradientTo).Step(0.005f)
        .Field("arcFrom", &UIEffectsComponent::ArcFrom).Step(1.0f)
        .Field("arcSweep", &UIEffectsComponent::ArcSweep).Range(0, 360).Step(1.0f)
        .Field("roundEnds", &UIEffectsComponent::RoundEnds)
        .Field("backgroundBlur", &UIEffectsComponent::BackgroundBlur).Range(0, 200).Step(0.5f)
        .Field("backgroundBlurEnd", &UIEffectsComponent::BackgroundBlurEnd).Range(0, 1).Step(0.01f)
        .Field("borderSides", &UIEffectsComponent::BorderSides).Step(0.05f)
        .Field("mask", &UIEffectsComponent::Mask).File(kPictures)
        .Field("shadowColor", &UIEffectsComponent::ShadowColor).Color()
        .Field("shadowOffset", &UIEffectsComponent::ShadowOffset).Step(0.5f)
        .Field("shadowBlur", &UIEffectsComponent::ShadowBlur).Range(0, 1000).Step(0.5f)
        .Field("shadowSpread", &UIEffectsComponent::ShadowSpread).Step(0.5f);

    r.Register<UITextComponent>("Text")
        .Category("UI")
        .Field("text", &UITextComponent::Text).Multiline()
        .Field("font", &UITextComponent::Font).File(kFonts)
        .Field("fontSize", &UITextComponent::FontSize).Range(1, 1000).Step(0.5f)
        .Field("color", &UITextComponent::Color).Color()
        .Field("align", &UITextComponent::Align).Options({"Left", "Center", "Right"})
        .Field("verticalAlign", &UITextComponent::VerticalAlign).Options({"Top", "Middle", "Bottom"})
        .Field("wrap", &UITextComponent::Wrap)
        .Field("lineSpacing", &UITextComponent::LineSpacing).Range(0, 10).Step(0.01f)
        .Field("shadowColor", &UITextComponent::ShadowColor).Color()
        .Field("shadowOffset", &UITextComponent::ShadowOffset).Step(0.25f)
        .Field("shadowBlur", &UITextComponent::ShadowBlur).Range(0, 64).Step(0.25f)
        .Field("letterSpacing", &UITextComponent::LetterSpacing).Step(0.005f)
        .Field("outlineWidth", &UITextComponent::OutlineWidth).Range(0, 32).Step(0.25f)
        .Field("outlineColor", &UITextComponent::OutlineColor).Color()
        .Field("colors", &UITextComponent::Colors)
        .Field("rich", &UITextComponent::Rich)
        .Field("fitContent", &UITextComponent::FitContent);

    auto button = r.Register<UIButtonComponent>("Button").Category("UI");
    Control(button);
    button.Field("normal", &UIButtonComponent::Normal).Color()
        .Field("hovered", &UIButtonComponent::Hovered).Color()
        .Field("pressed", &UIButtonComponent::Pressed).Color()
        .Field("disabled", &UIButtonComponent::Disabled).Color()
        .Field("fadeTime", &UIButtonComponent::FadeTime).Range(0, 10).Step(0.005f)
        .Field("show", &UIButtonComponent::Show)
        .Field("hide", &UIButtonComponent::Hide);

    r.Register<UIStyleComponent>("Style")
        .Category("UI")
        .Field("normal", &UIStyleComponent::Normal).Color()
        .Field("selected", &UIStyleComponent::Selected).Color()
        .Field("hovered", &UIStyleComponent::Hovered).Color()
        .Field("focused", &UIStyleComponent::Focused).Color()
        .Field("pressed", &UIStyleComponent::Pressed).Color()
        .Field("disabled", &UIStyleComponent::Disabled).Color()
        .Field("fadeTime", &UIStyleComponent::FadeTime).Range(0, 10).Step(0.005f);

    r.Register<UINavigationComponent>("Navigation")
        .Category("UI")
        .Field("up", &UINavigationComponent::Up)
        .Field("down", &UINavigationComponent::Down)
        .Field("left", &UINavigationComponent::Left)
        .Field("right", &UINavigationComponent::Right);

    r.Register<UIFocusGroupComponent>("FocusGroup")
        .Category("UI")
        .Field("first", &UIFocusGroupComponent::First)
        .Field("remember", &UIFocusGroupComponent::Remember)
        .Field("wrap", &UIFocusGroupComponent::Wrap)
        .Field("closed", &UIFocusGroupComponent::Closed);

    auto slider = r.Register<UISliderComponent>("Slider").Category("UI");
    Control(slider);
    slider.Field("value", &UISliderComponent::Value).Step(0.01f)
        .Field("min", &UISliderComponent::Min)
        .Field("max", &UISliderComponent::Max)
        .Field("whole", &UISliderComponent::Whole)
        .Field("thickness", &UISliderComponent::Thickness).Range(0, 1000).Step(0.5f)
        .Field("handleSize", &UISliderComponent::HandleSize).Range(0, 1000).Step(0.5f)
        .Field("background", &UISliderComponent::Background).Color()
        .Field("fill", &UISliderComponent::Fill).Color()
        .Field("handle", &UISliderComponent::Handle).Color();

    auto toggle = r.Register<UIToggleComponent>("Toggle").Category("UI");
    Control(toggle);
    toggle.Field("on", &UIToggleComponent::On)
        .Field("look", &UIToggleComponent::Look).Options({"Box", "Switch"})
        .Field("background", &UIToggleComponent::Background).Color()
        .Field("mark", &UIToggleComponent::Mark).Color();

    auto input = r.Register<UIInputFieldComponent>("InputField").Category("UI");
    Control(input);
    input.Field("text", &UIInputFieldComponent::Text)
        .Field("placeholder", &UIInputFieldComponent::Placeholder)
        .Field("limit", &UIInputFieldComponent::Limit).Range(0, 100000)
        .Field("password", &UIInputFieldComponent::Password)
        .Field("font", &UIInputFieldComponent::Font).File(kFonts)
        .Field("fontSize", &UIInputFieldComponent::FontSize).Range(1, 1000).Step(0.5f)
        .Field("color", &UIInputFieldComponent::Color).Color()
        .Field("placeholderColor", &UIInputFieldComponent::PlaceholderColor).Color()
        .Field("padding", &UIInputFieldComponent::Padding).Range(0, 1000).Step(0.5f);

    r.Register<UILayoutComponent>("Layout")
        .Category("UI")
        .Field("direction", &UILayoutComponent::Direction).Options({"Vertical", "Horizontal", "Grid"})
        .Field("padding", &UILayoutComponent::Padding).Step(1.0f)
        .Field("spacing", &UILayoutComponent::Spacing).Step(0.5f)
        .Field("align", &UILayoutComponent::Align).Options({"Start", "Center", "End"})
        .Field("crossAlign", &UILayoutComponent::CrossAlign).Options({"Start", "Center", "End", "Stretch"})
        .Field("cellSize", &UILayoutComponent::CellSize).Step(1.0f)
        .Field("fitContent", &UILayoutComponent::FitContent);

    r.Register<UIScrollComponent>("ScrollView")
        .Category("UI")
        .Field("vertical", &UIScrollComponent::Vertical)
        .Field("horizontal", &UIScrollComponent::Horizontal)
        .Field("speed", &UIScrollComponent::Speed).Range(0, 10000).Step(1.0f)
        .Field("bar", &UIScrollComponent::Bar).Color()
        .Field("track", &UIScrollComponent::Track).Color()
        .Field("trackWidth", &UIScrollComponent::TrackWidth).Range(0, 1000).Step(0.5f)
        .Field("barWidth", &UIScrollComponent::BarWidth).Range(0, 1000).Step(0.5f)
        .Field("barRadius", &UIScrollComponent::BarRadius).Range(0, 1000).Step(0.5f)
        .Field("barMargin", &UIScrollComponent::BarMargin).Step(0.5f)
        .Field("barEnds", &UIScrollComponent::BarEnds).Range(0, 10000).Step(1.0f)
        .Field("barLeast", &UIScrollComponent::BarLeast).Range(1, 10000).Step(1.0f)
        .Field("barMost", &UIScrollComponent::BarMost).Range(0, 10000).Step(1.0f)
        .Field("fade", &UIScrollComponent::Fade).Range(0, 10000).Step(1.0f);
}

template <typename T>
ComponentBuilder<T> Collider(ComponentRegistry& r, const char* name) {
    return r.Register<T>(name).Category("Physics");
}

template <typename T>
void ColliderRest(ComponentBuilder<T> collider) {
    collider.Field("offset", &T::Offset)
        .Field("trigger", &T::IsTrigger)
        .Field("group", &T::CollisionGroup)
        .Field("mask", &T::CollisionMask);
}

}  // namespace

void RegisterEngineComponents(ComponentRegistry& r) {
    r.Register<TransformComponent>("Transform")
        .Category("Basics")
        .Required()
        .Field("position", &TransformComponent::Position)
        .Field("rotation", &TransformComponent::Rotation).Step(0.5f)
        .Field("scale", &TransformComponent::Scale).Step(0.01f)
        .OnChanged([](Entity, TransformComponent& t) { t.MarkDirty(); });

    r.Register<MeshRenderComponent>("MeshRenderer")
        .Category("Rendering")
        .Field("mesh", &MeshRenderComponent::Mesh).Options({"Cube", "Sphere", "Capsule", "Cylinder", "Plane"})
        .Field("material", &MeshRenderComponent::MaterialFile).File(".mstmat")
        .Field("color", &MeshRenderComponent::Color).Color()
        .Field("emissiveColor", &MeshRenderComponent::EmissiveColor).Color()
        .Field("emission", &MeshRenderComponent::EmissiveFactor).Range(0, 100)
        .Field("visible", &MeshRenderComponent::IsVisible)
        .Field("castShadows", &MeshRenderComponent::CastShadows)
        .Field("receiveShadows", &MeshRenderComponent::ReceiveShadows)
        .OnChanged(LoadMesh);

    r.Register<FoliageComponent>("Foliage")
        .Category("Rendering")
        .Field("enabled", &FoliageComponent::Enabled)
        .Field("file", &FoliageComponent::File).File(kModels)
        .Field("placements", &FoliageComponent::Placements).File(".fol")
        .Field("reach", &FoliageComponent::Reach).Range(0, 500)
        .Field("fullDensity", &FoliageComponent::FullDensity).Range(0, 500)
        .Field("growth", &FoliageComponent::Growth).Range(1, 2)
        .Field("wind", &FoliageComponent::Wind)
        .Field("fade", &FoliageComponent::Fade).Range(.1f, 100)
        .Field("spread", &FoliageComponent::Spread).Range(0, 500)
        .Field("shadowReach", &FoliageComponent::ShadowReach).Range(0, 500)
        .Field("residentCopies", &FoliageComponent::ResidentCopies).Range(0, 4000000)
        .Field("shadowCopies", &FoliageComponent::ShadowCopies).Range(0, 4000000)
        .OnChanged([](Entity, FoliageComponent& c) { c.Reload(); });

    r.Register<ModelComponent>("Model")
        .Category("Rendering")
        .Field("file", &ModelComponent::File).File(kModels)
        .Field("visible", &ModelComponent::IsVisible)
        .Field("castShadows", &ModelComponent::CastShadows)
        .Field("receiveShadows", &ModelComponent::ReceiveShadows)
        .OnChanged([](Entity, ModelComponent& m) {
            m.model = m.File.empty() ? nullptr : ModelManager::Load(m.File);
        });

    r.Register<SkinnedModelComponent>("SkinnedModel")
        .Category("Rendering")
        .Field("file", &SkinnedModelComponent::File).File(kModels)
        .Field("visible", &SkinnedModelComponent::IsVisible)
        .Field("castShadows", &SkinnedModelComponent::CastShadows)
        .Field("receiveShadows", &SkinnedModelComponent::ReceiveShadows)
        .OnChanged([](Entity e, SkinnedModelComponent& m) {
            const auto before = m.model;
            if (m.File.empty()) {
                m.model = nullptr;
            } else {
                m.LoadModel(m.File);
            }
            if (m.model != before && e.HasComponent<AnimatorComponent>())
                StartClip(e, e.GetComponent<AnimatorComponent>());
        });

    r.Register<AnimatorComponent>("Animator")
        .Category("Rendering")
        .Field("clip", &AnimatorComponent::ClipFile).File(".fbx .gltf .glb")
        .Field("graph", &AnimatorComponent::GraphFile).File(".animgraph")
        .Field("autoPlay", &AnimatorComponent::autoPlay)
        .Field("speed", &AnimatorComponent::speed).Range(0, 10).Step(0.01f)
        .Field("loop", &AnimatorComponent::loop)
        .OnChanged(StartClip);

    r.Register<DirectionalLightComponent>("DirectionalLight")
        .Category("Rendering")
        .Field("color", &DirectionalLightComponent::Color).Color()
        .Field("intensity", &DirectionalLightComponent::Intensity).Range(0, 100).Step(0.05f)
        .Field("enabled", &DirectionalLightComponent::Enabled)
        .Field("castShadows", &DirectionalLightComponent::CastShadows);

    r.Register<SkyShelterComponent>("SkyShelter")
        .Category("Rendering")
        .Field("halfSize", &SkyShelterComponent::HalfSize).Step(0.05f)
        .Field("skyShare", &SkyShelterComponent::SkyShare).Range(0, 1);

    r.Register<SkyComponent>("Sky")
        .Category("Rendering")
        .Field("enabled", &SkyComponent::Enabled)
        .Field("haze", &SkyComponent::Haze).Range(0, 1).Step(0.005f)
        .Field("ground", &SkyComponent::Ground).Color()
        .Field("neutralGrade", &SkyComponent::NeutralGrade)
        .Field("film", &SkyComponent::Film)
        .Field("exposureKey", &SkyComponent::ExposureKey).Range(0.01f, 1.f).Step(0.01f)
        .Field("maxExposure", &SkyComponent::MaxExposure).Range(0.45f, 128.f).Step(0.5f)
        .Field("lightReach", &SkyComponent::LightReach).Range(0, 512).Step(8.0f)
        .Field("sceneWeather", &SkyComponent::SceneWeather)
        .Field("cloudLayer", &SkyComponent::CloudLayer)
        .Field("cloudCoverage", &SkyComponent::CloudCoverage).Range(0, 1).Step(0.01f)
        .Field("cloudBase", &SkyComponent::CloudBase).Range(0, 30000)
        .Field("cloudTop", &SkyComponent::CloudTop).Range(1, 30001)
        .Field("fogDensity", &SkyComponent::FogDensity).Range(0, 1).Step(0.0001f)
        .Field("fogFalloff", &SkyComponent::FogFalloff).Range(0, 10).Step(0.01f)
        .Field("fogBase", &SkyComponent::FogBase).Step(0.1f)
        .Field("fogFar", &SkyComponent::FogFar).Range(1, 100000)
        .Field("shadowStrength", &SkyComponent::ShadowStrength).Range(0, 1).Step(0.01f)
        .Field("giVoxel", &SkyComponent::GiVoxel).Range(0, 10).Step(0.01f)
        .Field("cameraLod", &SkyComponent::CameraLod)
        .Field("shadowLod", &SkyComponent::ShadowLod);

    r.Register<PointLightComponent>("PointLight")
        .Category("Rendering")
        .Field("enabled", &PointLightComponent::Enabled)
        .Field("color", &PointLightComponent::Color).Color()
        .Field("range", &PointLightComponent::Range).Range(0.01f, 1000).Step(0.1f)
        .Field("intensity", &PointLightComponent::Intensity).Range(0, 10000).Step(0.01f);

    r.Register<CameraComponent>("Camera")
        .Category("Rendering")
        .Field("fieldOfView", &CameraComponent::FieldOfView).Range(1, 90).Step(0.25f)
        .Field("near", &CameraComponent::Near).Range(0.01, 10).Step(0.01f)
        .Field("far", &CameraComponent::Far).Range(1, 100000).Step(1.0f)
        .Field("active", &CameraComponent::Active);

    ColliderRest(Collider<BoxCollider>(r, "BoxCollider").Field("size", &BoxCollider::Size).Step(0.01f));
    ColliderRest(Collider<SphereCollider>(r, "SphereCollider").Field("radius", &SphereCollider::Radius).Range(0.001, 1000).Step(0.01f));
    ColliderRest(Collider<CapsuleCollider>(r, "CapsuleCollider")
                     .Field("radius", &CapsuleCollider::Radius).Range(0.001, 1000).Step(0.01f)
                     .Field("height", &CapsuleCollider::Height).Range(0, 1000).Step(0.01f));

    using Body = RigidbodyComponent;
    r.Register<Body>("Rigidbody")
        .Category("Physics")
        .Field("type", [](Body& b) -> RigidbodyType& { return b.EditData().type; }).Options({"Dynamic", "Static", "Kinematic"})
        .Field("mass", [](Body& b) -> float& { return b.EditData().mass; }).Range(0, 1000000)
        .Field("gravityScale", [](Body& b) -> float& { return b.EditData().gravityScale; }).Step(0.01f)
        .Field("friction", [](Body& b) -> float& { return b.EditData().material.Friction; }).Range(0, 10).Step(0.01f)
        .Field("restitution", [](Body& b) -> float& { return b.EditData().material.Restitution; }).Range(0, 1).Step(0.01f)
        .Field("linearDamping", [](Body& b) -> float& { return b.EditData().material.LinearDamping; }).Range(0, 1).Step(0.01f)
        .Field("angularDamping", [](Body& b) -> float& { return b.EditData().material.AngularDamping; }).Range(0, 1).Step(0.01f)
        .Field("freezeRotationX", [](Body& b) -> bool& { return b.EditData().freezeRotationX; })
        .Field("freezeRotationY", [](Body& b) -> bool& { return b.EditData().freezeRotationY; })
        .Field("freezeRotationZ", [](Body& b) -> bool& { return b.EditData().freezeRotationZ; });

    using Attach = BoneAttachmentComponent;
    r.Register<Attach>("BoneAttachment")
        .Category("Rendering")
        .Field("target", &Attach::TargetEntity)
        .Field("bone", &Attach::BoneName)
        .Field("position", &Attach::PositionOffset).Step(0.01f)
        .Field("rotation", &Attach::RotationOffset).Step(0.5f)
        .Field("scale", &Attach::ScaleMultiplier).Step(0.01f)
        .Field("active", &Attach::Active);

    r.Register<Character>("Character")
        .Category("Gameplay")
        .Field("walkSpeed", [](Character& c) -> float& { return c.GetMovementConfig().maxWalkSpeed; }).Range(0, 100)
        .Field("runSpeed", [](Character& c) -> float& { return c.GetMovementConfig().maxRunSpeed; }).Range(0, 100)
        .Field("acceleration", [](Character& c) -> float& { return c.GetMovementConfig().acceleration; }).Range(0, 1000)
        .Field("jumpForce", [](Character& c) -> float& { return c.GetMovementConfig().jumpForce; }).Range(0, 100)
        .Field("gravityScale", [](Character& c) -> float& { return c.GetMovementConfig().gravityScale; }).Step(0.01f)
        .Field("height", [](Character& c) -> float& { return c.GetPhysicsConfig().height; }).Range(0, 100).Step(0.01f)
        .Field("radius", [](Character& c) -> float& { return c.GetPhysicsConfig().radius; }).Range(0.01, 100).Step(0.01f)
        .Field("mass", [](Character& c) -> float& { return c.GetPhysicsConfig().mass; }).Range(0.01, 100000);

    using Player = PlayerController;
    r.Register<Player>("PlayerController")
        .Category("Gameplay")
        .Field("cameraDistance", [](Player& p) -> float& { return p.GetCameraConfig().targetArmLength; }).Range(0, 100).Step(0.01f)
        .Field("cameraOffset", [](Player& p) -> Vector3& { return p.GetCameraConfig().socketOffset; }).Step(0.01f)
        .Field("cameraPitch", [](Player& p) -> float& { return p.GetCameraConfig().initialPitch; }).Range(-89, 89)
        .Field("sensitivityX", [](Player& p) -> float& { return p.GetCameraConfig().sensitivityX; }).Range(0, 10).Step(0.005f)
        .Field("sensitivityY", [](Player& p) -> float& { return p.GetCameraConfig().sensitivityY; }).Range(0, 10).Step(0.005f)
        .Field("invertY", [](Player& p) -> bool& { return p.GetCameraConfig().invertY; });

    using Agent = nav::PathfindingAgentComponent;
    r.Register<Agent>("PathfindingAgent")
        .Category("Navigation")
        .Field("moveSpeed", &Agent::moveSpeed).Range(0, 100)
        .Field("turnSpeed", &Agent::turnSpeed).Range(0, 3600).Step(1.0f)
        .Field("acceleration", &Agent::acceleration).Range(0, 1000)
        .Field("stoppingDistance", &Agent::stoppingDistance).Range(0, 100).Step(0.01f)
        .Field("autoRepath", &Agent::autoRepath);

    using Obstacle = nav::NavigationObstacleComponent;
    r.Register<Obstacle>("NavigationObstacle")
        .Category("Navigation")
        .Field("size", &Obstacle::size).Step(0.01f)
        .Field("shape", &Obstacle::shape).Options({"Box", "Cylinder"})
        .Field("carve", &Obstacle::carve)
        .Field("enabled", &Obstacle::enabled);

    RegisterUI(r);
}

}  // namespace se
