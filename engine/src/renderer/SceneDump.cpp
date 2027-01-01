#include "engine/renderer/SceneDump.h"

#include <glad/glad.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>

#include "engine/renderer/Buffer.h"
#include "engine/renderer/ClusterRenderer.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/renderer/StageDump.h"
#include "engine/renderer/Texture.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/VertexArray.h"

namespace se {
namespace {

std::string Number(double v) {
    char text[40];
    std::snprintf(text, sizeof text, "%.9g", v);
    return text;
}

std::string Numbers(const float* v, int count) {
    std::string text = "[";
    for (int i = 0; i < count; ++i) text += (i ? ", " : "") + Number(v[i]);
    return text + "]";
}

std::string Quoted(const std::string& s) {
    std::string text = "\"";
    for (const char c : s) {
        if (c == '\\') text += '/';
        else if (c != '"') text += c;
    }
    return text + "\"";
}

std::string Joined(const std::vector<std::string>& each) {
    std::string text;
    for (const std::string& one : each) text += (text.empty() ? "\n  " : ",\n  ") + one;
    return text;
}

std::vector<uint8_t> ReadBuffer(uint32_t buffer, size_t bytes) {
    std::vector<uint8_t> read(bytes);
    GLint                was = 0;
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &was);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glGetBufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(bytes), read.data());
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(was));
    return read;
}

}  // namespace

bool SceneDump::Wanted() {
    static const bool asked = [] {
        const char* v = std::getenv("SE_STAGE_SCENE");
        return v && v[0] == '1';
    }();
    return asked && StageDump::Active();
}

const SceneDump::LightParts& SceneDump::Parts() {
    static const LightParts parts = [] {
        LightParts  asked;
        const char* v = std::getenv("SE_LIGHT_PARTS");
        if (v && std::sscanf(v, "%f,%f,%f", &asked.sun, &asked.sky, &asked.lamps) != 3) asked = {};
        return asked;
    }();
    return parts;
}

bool SceneDump::Matt() {
    static const bool matt = [] {
        const char* v = std::getenv("SE_GLOSS");
        return v && v[0] == '0';
    }();
    return matt;
}

SceneDump::SceneDump(const std::string& folder) : folder_(folder), bin_(std::fopen((folder + "/scene.bin").c_str(), "wb")) {}

SceneDump::~SceneDump() {
    if (!bin_) return;
    std::fclose(bin_);
    std::ofstream(folder_ / "scene.json", std::ios::binary) << Text();
}

uint64_t SceneDump::Write(const void* data, size_t bytes) {
    const uint64_t from = at_;
    if (bin_) std::fwrite(data, 1, bytes, bin_);
    at_ += bytes;
    return from;
}

int SceneDump::MeshOf(const VertexArray& mesh) {
    const auto known = meshes_.find(&mesh);
    if (known != meshes_.end()) return known->second;
    if (mesh.GetVertexBuffers().empty() || !mesh.GetIndexBuffer()) return meshes_[&mesh] = -1;
    const VertexBuffer&  vertices = *mesh.GetVertexBuffers()[0];
    const BufferLayout&  layout   = vertices.GetLayout();
    const IndexBuffer&   indices  = *mesh.GetIndexBuffer();
    if (layout.GetStride() == 0 || vertices.GetSize() == 0 || indices.GetCount() == 0) return meshes_[&mesh] = -1;
    const auto        points = ReadBuffer(vertices.GetId(), vertices.GetSize());
    const auto        order  = ReadBuffer(indices.GetId(), indices.GetCount() * sizeof(uint32_t));
    std::string       fields;
    for (const BufferElement& e : layout.GetElements())
        fields += (fields.empty() ? "" : ", ") + std::string("[") + Quoted(e.Name) + ", " + std::to_string(e.Offset) + ", " + std::to_string(e.GetComponentCount()) + "]";
    meshText_.push_back("{\"vertices\": " + std::to_string(Write(points.data(), points.size())) + ", \"bytes\": " + std::to_string(points.size()) +
                        ", \"stride\": " + std::to_string(layout.GetStride()) + ", \"indices\": " + std::to_string(Write(order.data(), order.size())) +
                        ", \"count\": " + std::to_string(indices.GetCount()) + ", \"fields\": [" + fields + "]}");
    return meshes_[&mesh] = static_cast<int>(meshText_.size()) - 1;
}

int SceneDump::LookOf(const Placed& placed) {
    const TextureMaterial* look = placed.look;
    const glm::vec4        base = look ? look->BaseColor : placed.colour;
    const glm::vec3        tint = look ? look->Tint : glm::vec3(1.0f);
    std::string            text = "{\"base\": " + Numbers(&base.x, 4) + ", \"tint\": " + Numbers(&tint.x, 3) + ", \"glow\": " + Numbers(&placed.glow.x, 3);
    if (look) {
        text += ", \"albedo\": " + Quoted(look->HasAlbedo() ? look->Albedo->GetPath() : "") + ", \"cutoff\": " + Number(look->AlphaCutoff) +
                ", \"two_sided\": " + (look->TwoSided ? "true" : "false") + ", \"translucency\": " + Number(look->Translucency) +
                ", \"shading\": " + std::to_string(look->Shading) + ", \"glass\": " + Number(look->Glass) + ", \"metallic\": " + Number(look->MetallicFactor) +
                ", \"roughness\": " + Number(look->RoughnessFactor);
    }
    text += "}";
    const auto same = std::find(lookText_.begin(), lookText_.end(), text);
    if (same != lookText_.end()) return static_cast<int>(same - lookText_.begin());
    lookText_.push_back(text);
    return static_cast<int>(lookText_.size()) - 1;
}

void SceneDump::Add(const Placed& placed, const glm::mat4* transforms, size_t count) {
    const int mesh = placed.mesh && count ? MeshOf(*placed.mesh) : -1;
    if (mesh < 0) return LeaveOut(std::string("no readable mesh: ") + placed.kind, count);
    placedText_.push_back("{\"mesh\": " + std::to_string(mesh) + ", \"look\": " + std::to_string(LookOf(placed)) + ", \"kind\": " + Quoted(placed.kind) +
                          ", \"seen\": " + (placed.seen ? "true" : "false") + ", \"casts\": " + (placed.casts ? "true" : "false") +
                          ", \"transforms\": " + std::to_string(Write(transforms, count * sizeof(glm::mat4))) + ", \"count\": " + std::to_string(count) + "}");
}

void SceneDump::LeaveOut(const std::string& what, size_t count) {
    if (count) leftOut_[what] += count;
}

void SceneDump::Camera(const glm::mat4& view, const glm::mat4& projection) {
    otherText_.push_back("\"view\": " + Numbers(&view[0][0], 16));
    otherText_.push_back("\"projection\": " + Numbers(&projection[0][0], 16));
}

void SceneDump::Sun(const glm::vec3& to, const glm::vec3& light) {
    otherText_.push_back("\"sun\": {\"to\": " + Numbers(&to.x, 3) + ", \"light\": " + Numbers(&light.x, 3) + "}");
}

void SceneDump::Sky(uint32_t cubemap, float scale) {
    if (!cubemap) return LeaveOut("the sky", 1);
    GLint was = 0, size = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_CUBE_MAP, &was);
    glBindTexture(GL_TEXTURE_CUBE_MAP, cubemap);
    glGetTexLevelParameteriv(GL_TEXTURE_CUBE_MAP_POSITIVE_X, 0, GL_TEXTURE_WIDTH, &size);
    std::vector<glm::vec4> face(static_cast<size_t>(size) * size);
    const uint64_t         from = at_;
    for (int i = 0; i < 6; ++i) {
        glGetTexImage(GL_TEXTURE_CUBE_MAP_POSITIVE_X + i, 0, GL_RGBA, GL_FLOAT, face.data());
        Write(face.data(), face.size() * sizeof(glm::vec4));
    }
    glBindTexture(GL_TEXTURE_CUBE_MAP, static_cast<GLuint>(was));
    otherText_.push_back("\"sky\": {\"faces\": " + std::to_string(from) + ", \"size\": " + std::to_string(size) + ", \"scale\": " + Number(scale) + "}");
}

std::string SceneDump::Text() const {
    std::vector<std::string> left;
    for (const auto& [what, count] : leftOut_) left.push_back(Quoted(what) + ": " + std::to_string(count));
    return "{" + Joined(otherText_) + (otherText_.empty() ? "" : ",") + "\n\"left_out\": {" + Joined(left) + "},\n\"meshes\": [" + Joined(meshText_) + "],\n\"looks\": [" +
           Joined(lookText_) + "],\n\"placed\": [" + Joined(placedText_) + "]\n}\n";
}

void SceneRenderer::DumpScene() const {
    SceneDump dump(StageDump::Dir());
    dump.Camera(sceneData_.ViewMatrix, sceneData_.ProjectionMatrix);
    const auto& sun = sceneData_.directional_light;
    dump.Sun(glm::normalize(-sun.Direction), sun.Active ? sun.Color * sun.Intensity : glm::vec3(0.0f));
    dump.Sky(iblData_.PrefilteredCubemap, iblData_.Intensity);
    for (const Submission& s : sceneData_.Submissions) {
        if (s.Cluster >= 0) {
            dump.LeaveOut("cluster geometry", 1);
            continue;
        }
        const glm::vec4  colour = s.UseCustomPBR ? s.BaseColor : glm::vec4(0.5f, 0.5f, 0.5f, 1.0f);
        SceneDump::Placed placed{s.vertex_array.get(), s.UseCustomPBR ? nullptr : s.textureMaterial.get(), colour, s.EmissiveColor * s.EmissiveFactor, "mesh", s.Seen, s.CastsShadows};
        if (s.Batch < 0) {
            glm::mat4 world = s.Transform;
            world[0][3]     = s.LodFade;
            dump.Add(placed, &world, 1);
            continue;
        }
        const BatchRun& run = batches_[static_cast<size_t>(s.Batch)];
        placed.kind         = "batch";
        dump.Add(placed, batchTransforms_.data() + run.first, run.count);
    }
    for (const InstancedSubmission& s : instancedSubmissions_) {
        if (!s.instancedMesh) continue;
        for (const InstanceData& copy : s.instancedMesh->Instances())
            dump.Add({s.instancedMesh->GetVertexArray().get(), nullptr, copy.Color, s.EmissiveColor * s.EmissiveFactor, "instanced", true, s.castsShadows}, &copy.Transform, 1);
    }
    dump.LeaveOut("skinned meshes", skinnedSubmissions_.size());
    dump.LeaveOut("cluster copies", clusters_ ? clusters_->Copies() : 0);
}

}  // namespace se
