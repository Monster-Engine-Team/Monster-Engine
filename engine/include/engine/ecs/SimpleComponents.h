#pragma once

#include <glm.hpp>
#include <gtc/matrix_transform.hpp>
#include <gtx/quaternion.hpp>
#include <memory>
#include <string>
#include <vector>

namespace se {
// Forward declarations
class Material;
class VertexArray;

// ==================== Transform Component ====================
// Similar to Unity's Transform component with cached matrix optimization
struct TransformComponent {
    TransformComponent() = default;

    TransformComponent(const TransformComponent& other)
        : Position(other.Position),
          Rotation(other.Rotation),
          Scale(other.Scale),
          cachedTransform_(other.cachedTransform_),
          dirty_(other.dirty_) {}

    TransformComponent(const Vector3& position) : Position(position), dirty_(true) {}

    // Get the transformation matrix (uses cache when possible)
    Matrix4 GetTransform() const {
        if (dirty_) { UpdateCache(); }
        return cachedTransform_;
    }

    // Set position (marks dirty)
    void SetPosition(const Vector3& position) {
        if (Position != position) {
            Position = position;
            dirty_   = true;
        }
    }

    // Set rotation in degrees (marks dirty)
    void SetRotation(const Vector3& rotation) {
        if (Rotation != rotation) {
            Rotation               = rotation;
            dirty_                 = true;
            cachedQuaternionValid_ = false;
        }
    }

    // Set scale (marks dirty)
    void SetScale(const Vector3& scale) {
        if (Scale != scale) {
            Scale  = scale;
            dirty_ = true;
        }
    }

    // Translate by offset (marks dirty)
    void Translate(const Vector3& offset) {
        Position += offset;
        dirty_ = true;
    }

    // Rotate by offset in degrees (marks dirty)
    void Rotate(const Vector3& offset) {
        Rotation += offset;
        dirty_                 = true;
        cachedQuaternionValid_ = false;
    }

    // Get forward vector (uses cached quaternion when possible)
    Vector3 GetForward() const {
        return glm::rotate(GetQuaternion(), Vector3(0.0f, 0.0f, -1.0f));
    }

    // Get right vector
    Vector3 GetRight() const {
        return glm::rotate(GetQuaternion(), Vector3(1.0f, 0.0f, 0.0f));
    }

    // Get up vector
    Vector3 GetUp() const {
        return glm::rotate(GetQuaternion(), Vector3(0.0f, 1.0f, 0.0f));
    }

    // Get quaternion representation
    Quaternion GetQuaternion() const {
        if (!cachedQuaternionValid_) {
            cachedQuaternion_      = Quaternion(glm::radians(Rotation));
            cachedQuaternionValid_ = true;
        }
        return cachedQuaternion_;
    }

    // Force cache invalidation (for external modifications to Position/Rotation/Scale)
    void MarkDirty() {
        dirty_                 = true;
        cachedQuaternionValid_ = false;
    }

    // Public transform data
    Vector3 Position = {0.0f, 0.0f, 0.0f};
    Vector3 Rotation = {0.0f, 0.0f, 0.0f};  // Euler angles in degrees
    Vector3 Scale    = {1.0f, 1.0f, 1.0f};

   private:
    void UpdateCache() const {
        Matrix4 rotation = glm::toMat4(GetQuaternion());
        cachedTransform_ =
            glm::translate(Matrix4(1.0f), Position) * rotation * glm::scale(Matrix4(1.0f), Scale);
        dirty_ = false;
    }

    mutable Matrix4    cachedTransform_{1.0f};
    mutable Quaternion cachedQuaternion_;
    mutable bool       dirty_                 = true;
    mutable bool       cachedQuaternionValid_ = false;

   public:
    // World transformation matrix (calculated by hierarchy system)
    Matrix4 WorldMatrix{1.0f};
};

// ==================== Name Component ====================
struct NameComponent {
    std::string Name;

    NameComponent()                     = default;
    NameComponent(const NameComponent&) = default;
    NameComponent(const std::string& name) : Name(name) {}

    operator const std::string&() const {
        return Name;
    }
    operator std::string&() {
        return Name;
    }
};

// ==================== Mesh Render Component ====================
struct TextureMaterial;  // Forward declaration
class MaterialInstance;  // Forward declaration (new material system)

struct MeshRenderComponent {
    std::shared_ptr<VertexArray> vertex_array;
    std::shared_ptr<Material>    material;
    Vector4                      Color{1.0f, 1.0f, 1.0f, 1.0f};  // Per-instance color
    bool                         IsVisible      = true;
    bool                         CastShadows    = true;
    bool                         ReceiveShadows = true;
    int                          LodLevel       = -1;  // the level drawn last (AutoLod), -1 before the first
    
    // Emissive properties for GI
    Vector3                      EmissiveColor{0.0f, 0.0f, 0.0f};  // RGB emissive color
    float                        EmissiveFactor = 0.0f;             // Emission intensity multiplier
    
    // What the mesh and the material came from, for scene files (ComponentRegistry). Empty: made in code.
    std::string                  Mesh;          // a primitive, "Cube" (MeshManager::GetPrimitive)
    std::string                  MaterialFile;  // a .mstmat

    // New unified material system
    MaterialInstance*            materialInstance = nullptr;  // Non-owning, from MaterialLibrary
    
    // Legacy PBR Material parameters (kept for backward compat)
    float                        Metallic = 0.0f;       // 0 = dielectric, 1 = metal
    float                        Roughness = 0.5f;      // Perceptual roughness [0-1]
    float                        Reflectance = 0.5f;    // Dielectric reflectance (0.5 = 4% F0)
    float                        AO = 1.0f;             // Ambient occlusion multiplier
    bool                         UseCustomPBR = false;  // Use custom PBR instead of defaults
    
    // Legacy PBR Texture material (kept for backward compat)
    std::shared_ptr<TextureMaterial> customTextureMaterial;

    MeshRenderComponent()                           = default;
    MeshRenderComponent(const MeshRenderComponent&) = default;
    MeshRenderComponent(std::shared_ptr<se::VertexArray> va, std::shared_ptr<se::Material> mat)
        : vertex_array(va), material(mat) {}
    MeshRenderComponent(std::shared_ptr<se::VertexArray> va, std::shared_ptr<se::Material> mat,
                        const Vector4& color)
        : vertex_array(va), material(mat), Color(color) {}
};

// ==================== Directional Light Component ====================
struct DirectionalLightComponent {
    Vector3 Color{1.0f, 1.0f, 1.0f};
    float   Intensity   = 1.0f;
    bool    Enabled     = true;
    bool    CastShadows = true;

    DirectionalLightComponent()                                 = default;
    DirectionalLightComponent(const DirectionalLightComponent&) = default;
};

// ==================== Sky Component ====================
/** Bounds indoor air in local space so the outdoor sky does not illuminate it through a roof. */
struct SkyShelterComponent {
    Vector3 HalfSize{1.f};
    float   SkyShare = 0.05f;
};

// A clear day's sky over the scene, and its light on everything. The sun is the scene's
// directional light: turn it and the hour changes.
struct SkyComponent {
    bool    Enabled = true;
    float   Haze    = 0.05f;               // 0.02 very clear, 0.05 clear, 0.2 hazy
    Vector3 Ground{0.2f, 0.2f, 0.2f};      // the colour of the land under the horizon
    float   LightReach = 0.0f;             // m from the eye that bounced light and far shade reach at least; 0: the default
    float   MaxExposure = 8.0f;            // upper limit of the eye adaptation multiplier
    bool    NeutralGrade = false;          // keep black at zero before eye adaptation
    bool    Film = false;
    float   ExposureKey = 0.22f;         // middle grey for eye adaptation
    bool    SceneWeather = false;        // otherwise the game owns these settings
    bool    CloudLayer = false;
    float   CloudCoverage = 0.5f;
    float   CloudBase = 900.f, CloudTop = 1900.f;
    float   FogDensity = 0.f, FogFalloff = 0.1f, FogBase = 0.f, FogFar = 600.f;
    float   ShadowStrength = 1.f, GiVoxel = 0.f;
    // Distance range, minimum object radius (metres) and maximum error multiplier.
    Vector4 CameraLod{0, 1, 0, 1}, ShadowLod{0, 1, 0, 1};
};

/** A local lamp at the entity's world position. Intensity is measured at one metre. */
struct PointLightComponent {
    Vector3 Color{1.f};
    float Intensity = 1.f, Range = 6.f;
    bool Enabled = true;
};

// ==================== Camera Component ====================
// Looks along the entity's forward. The scene draws through the first active one, unless code set
// a camera with Scene::SetActiveCamera.
struct CameraComponent {
    float FieldOfView = 60.0f;  // degrees, vertical
    float Near        = 0.1f;
    float Far         = 500.0f;
    bool  Active      = true;
};

// ==================== Spring Arm Component ====================
struct SpringArmComponent {
    float   TargetArmLength = 5.0f;
    Vector3 SocketOffset    = {0.0f, 0.0f, 0.0f};

    float Pitch = -20.0f;
    float Yaw   = 0.0f;

    float MinPitch = -80.0f;
    float MaxPitch = 80.0f;

    bool  DoCollisionTest = true;
    float ProbeSize       = 0.12f;
    float CollisionLag    = 0.0f;

    mutable float CurrentArmLength = 5.0f;

    SpringArmComponent()                          = default;
    SpringArmComponent(const SpringArmComponent&) = default;
};

// ==================== Relationship Component ====================
// Given to the entities without a parent once one of them was moved (Entity::SetSiblingIndex).
struct RootPlaceComponent {
    uint32_t Index = 0;
};

struct RelationshipComponent {
    entt::entity              Parent = entt::null;
    std::vector<entt::entity> Children;

    size_t ChildrenCount() const {
        return Children.size();
    }
};

}  // namespace se

