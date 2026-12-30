// SceneRenderer's part of the voxels' light: what of the frame's plain submissions they are filled from.
#include <algorithm>

#include "engine/debug/FrameProfiler.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/renderer/Texture.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/VertexArray.h"
#include "engine/renderer/gi/StillMeshes.h"

namespace se {

namespace {

// False: its vertices are not a layout the voxels are filled from.
bool ShapeOf(const VertexArray& va, gi::StillMeshes::Shape& out) {
    if (va.GetVertexBuffers().empty() || !va.GetIndexBuffer()) return false;
    const auto& vb       = va.GetVertexBuffers()[0];
    const auto& elements = vb->GetLayout().GetElements();
    if (vb->IsDynamic() || elements.size() < 2 || elements[0].Type != ShaderDataType::Float3 || vb->GetLayout().GetStride() % 4 != 0) return false;
    const auto named = std::find_if(elements.begin(), elements.end(), [](const BufferElement& e) { return e.Type == ShaderDataType::Float3 && e.Name.find("ormal") != std::string::npos; });
    out.Of                 = &va;
    out.Buffers.Vertices   = vb->GetId();
    out.Buffers.Indices    = va.GetIndexBuffer()->GetId();
    out.Buffers.IndexCount = va.GetIndexBuffer()->GetCount();
    out.Buffers.Stride     = vb->GetLayout().GetStride() / 4;
    out.Buffers.NormalAt   = (named != elements.end() ? *named : elements[1]).Offset / 4;
    out.Bounded            = va.HasLocalBounds();
    if (out.Bounded) out.Lo = va.LocalBoundsMin(), out.Hi = va.LocalBoundsMax();
    return true;
}

bool FillsVoxels(const TextureMaterial* look) {
    return !look || (look->AlphaCutoff <= 0.0f && look->Shading != TextureMaterial::kShadingFoliage && look->Shading != TextureMaterial::kShadingImpostor);
}

}  // namespace

// What is not cluster geometry goes into the voxels from its own buffers: the submissions, each copy of a batch, each copy
// of the instanced ones. Not glass, water, what is cut out by a map's alpha, foliage or impostors.
void SceneRenderer::GatherStill() {
    SE_PROFILE_SCOPE("voxels: what stands still");
    for (const auto& [lo, hi] : moverRefresh_) voxelLighting_->Refresh(lo, hi);
    moverRefresh_.clear();
    still_.Begin(glm::vec3(glm::inverse(sceneData_.ViewMatrix)[3]), moversNow_);
    const glm::vec4        unknown(0.0f, 0.0f, 0.0f, -1.0f);
    gi::StillMeshes::Shape shape;
    for (const Submission& s : sceneData_.Submissions) {
        const TextureMaterial* tm = s.textureMaterial.get();
        if (!s.vertex_array || s.Cluster >= 0 || IsGlass(s) || !FillsVoxels(tm) || !ShapeOf(*s.vertex_array, shape)) continue;
        // (The colour as the G-buffer pass takes it, times the map's mean where there is one.)
        gi::StillMeshes::Look look{s.UseCustomPBR ? glm::vec3(s.BaseColor) : tm ? (tm->HasAlbedo() ? glm::vec3(1.0f) : glm::vec3(tm->BaseColor)) : glm::vec3(0.5f), s.EmissiveColor * s.EmissiveFactor};
        if (tm && tm->HasAlbedo()) look.Albedo *= voxelLighting_->MeanColour(tm->Albedo->GetId()) * tm->Tint;
        if (s.Batch < 0 || s.Batch >= static_cast<int>(batches_.size())) {
            still_.Add(shape, look, s.Transform, s.BoundsKnown ? glm::vec4(s.Center, s.BoundingRadius) : unknown);
            continue;
        }
        const BatchRun& run = batches_[s.Batch];
        for (uint32_t i = run.first; i < run.first + run.count; ++i) {
            glm::mat4 world = batchTransforms_[i];
            world[0][3] = world[1][3] = world[2][3] = 0.0f;  // (a copy's fade is kept there)
            still_.Add(shape, look, world, batchSpheres_[i]);
        }
    }
    for (const InstancedSubmission& batch : instancedSubmissions_) {
        if (!batch.instancedMesh || !batch.instancedMesh->GetVertexArray() || !ShapeOf(*batch.instancedMesh->GetVertexArray(), shape)) continue;
        for (const InstanceData& copy : batch.instancedMesh->Instances())
            still_.Add(shape, {glm::vec3(copy.Color), batch.EmissiveColor * batch.EmissiveFactor}, copy.Transform, unknown);
    }
    still_.End();
    voxelLighting_->SetGlows(occluderGlows_);
    voxelLighting_->SetMovers(still_.Movers());
    panelsMoved_.clear();
    for (const auto& m : still_.Movers())
        if (m.Moved && m.Panel && panelsMoved_.size() < 2) panelsMoved_.push_back(glm::vec3(m.Box[3]));
}

}  // namespace se
