#include "engine/resources/MeshManager.h"
#include <glm.hpp>

#include "engine/Log.h"
#include "engine/MeshFactory.h"
#include "engine/renderer/Buffer.h"

namespace se {
std::unordered_map<PrimitiveMeshType, std::shared_ptr<VertexArray>> MeshManager::primitiveCache_;
bool MeshManager::initialized_ = false;

void MeshManager::Init() {
    if (initialized_) {
        SE_LOG_WARN("MeshManager already initialized");
        return;
    }

    SE_LOG_INFO("Initializing MeshManager");
    primitiveCache_.clear();
    initialized_ = true;
}

void MeshManager::Shutdown() {
    if (!initialized_) return;

    SE_LOG_INFO("Shutting down MeshManager");
    ClearCache();
    initialized_ = false;
}

std::shared_ptr<VertexArray> MeshManager::CreateVertexArrayFromMesh(const Mesh& mesh) {
    // Copy the data so it outlives the mesh
    std::vector<float>        vertices = mesh.getVertices();
    std::vector<unsigned int> indices  = mesh.getIndices();

    SE_LOG_INFO("Creating VertexArray from mesh: {} vertices, {} indices", vertices.size() / 8,
                indices.size());

    // Create the vertex buffer from the local copies
    auto vertexBuffer = std::make_shared<VertexBuffer>(
        vertices.data(), static_cast<uint32_t>(vertices.size() * sizeof(float)));

    // Layout: position (3) + normal (3) + uv (2) = 8 floats per vertex
    // This matches model.vert: a_Position(0), a_Normal(1), a_TexCoord(2)
    vertexBuffer->SetLayout(BufferLayout({{ShaderDataType::Float3, "a_Position"},
                                          {ShaderDataType::Float3, "a_Normal"},
                                          {ShaderDataType::Float2, "a_TexCoord"}}));

    // Create index buffer
    auto indexBuffer =
        std::make_shared<IndexBuffer>(indices.data(), static_cast<uint32_t>(indices.size()));

    // Create and setup vertex array
    auto vertexArray = std::make_shared<VertexArray>();
    vertexArray->AddVertexBuffer(vertexBuffer);
    vertexArray->SetIndexBuffer(indexBuffer);
    // The box the positions lie in (8 floats a vertex, the position first): what it is culled by.
    if (vertices.size() >= 8) {
        glm::vec3 lo(vertices[0], vertices[1], vertices[2]), hi = lo;
        for (size_t i = 0; i + 2 < vertices.size(); i += 8) {
            const glm::vec3 p(vertices[i], vertices[i + 1], vertices[i + 2]);
            lo = glm::min(lo, p);
            hi = glm::max(hi, p);
        }
        vertexArray->SetLocalBounds(lo, hi);
    }

    SE_LOG_INFO("VertexArray created successfully");
    return vertexArray;
}

const char* MeshManager::PrimitiveName(PrimitiveMeshType type) {
    switch (type) {
        case PrimitiveMeshType::Triangle: return "Triangle";
        case PrimitiveMeshType::Quad: return "Plane";
        case PrimitiveMeshType::Cube: return "Cube";
        case PrimitiveMeshType::Sphere: return "Sphere";
        case PrimitiveMeshType::Capsule: return "Capsule";
        case PrimitiveMeshType::Cylinder: return "Cylinder";
    }
    return "";
}

std::shared_ptr<VertexArray> MeshManager::GetPrimitive(const std::string& name) {
    using enum PrimitiveMeshType;
    for (const auto type : {Triangle, Quad, Cube, Sphere, Capsule, Cylinder})
        if (name == PrimitiveName(type)) return GetPrimitive(type);
    SE_LOG_ERROR("MeshManager: no primitive is called '{}'", name);
    return nullptr;
}

std::shared_ptr<VertexArray> MeshManager::GetPrimitive(PrimitiveMeshType type) {
    if (!initialized_) {
        SE_LOG_ERROR("MeshManager not initialized!");
        return nullptr;
    }

    // Check cache
    auto it = primitiveCache_.find(type);
    if (it != primitiveCache_.end()) {
        SE_LOG_INFO("Primitive mesh found in cache");
        return it->second;
    }

    // Create and cache
    SE_LOG_INFO("Creating new primitive mesh");
    auto primitive = CreatePrimitive(type);

    if (!primitive) {
        SE_LOG_ERROR("Failed to create primitive mesh!");
        return nullptr;
    }

    primitiveCache_[type] = primitive;

    SE_LOG_INFO("Created and cached primitive mesh");
    return primitive;
}

std::shared_ptr<VertexArray> MeshManager::CreatePrimitive(PrimitiveMeshType type) {
    Mesh mesh;

    switch (type) {
        case PrimitiveMeshType::Triangle:
            SE_LOG_INFO("Creating Triangle mesh");
            mesh = MeshFactory::CreateTriangle();
            break;
        case PrimitiveMeshType::Quad:
            SE_LOG_INFO("Creating Quad mesh");
            mesh = MeshFactory::CreateQuad();
            break;
        case PrimitiveMeshType::Cube:
            SE_LOG_INFO("Creating Cube mesh");
            mesh = MeshFactory::CreateCube();
            break;
        case PrimitiveMeshType::Sphere:
            SE_LOG_INFO("Creating Sphere mesh");
            mesh = MeshFactory::CreateSphere(32, 16);
            break;
        case PrimitiveMeshType::Capsule:
            SE_LOG_INFO("Creating Capsule mesh");
            mesh = MeshFactory::CreateCapsule(0.5f, 1.0f, 16);
            break;
        case PrimitiveMeshType::Cylinder:
            SE_LOG_INFO("Creating Cylinder mesh");
            mesh = MeshFactory::CreateCylinder(0.5f, 1.0f, 16);
            break;
        default:
            SE_LOG_ERROR("Unknown primitive mesh type");
            mesh = MeshFactory::CreateCube();
            break;
    }

    return CreateVertexArrayFromMesh(mesh);
}

void MeshManager::ClearCache() {
    primitiveCache_.clear();
    SE_LOG_INFO("MeshManager cache cleared");
}
}  // namespace se
