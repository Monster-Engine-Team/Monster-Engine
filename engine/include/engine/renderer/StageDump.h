#pragma once

#include <cstdint>
#include <string>

namespace se::StageDump {

// One frame's layers of the pipeline written to files, to tell two builds apart layer by layer
// (the depth, the normals, the sun's cascades, the AO, the indirect light, the lit scene before
// the post passes): a difference is seen in the layer it starts in, not only in the finished
// picture, where the tone mapping and the post passes can hide it.
//
// Arm(dir): the next frame (SceneRenderer::BeginScene) writes its layers into dir; the caller
// ends it (EndFrame) once the frame is shown, after adding what it keeps itself (the picture).
// Each layer is <name>.bin: a line "SE_LAYER w h layers channels bits", then the texels as the
// texture holds them (rows from the bottom, layer after layer), each channel a 16-bit float, or a
// 32-bit one for depth and 32-bit formats.
void               Arm(const std::string& dir);
void               BeginFrame();
bool               Active();
const std::string& Dir();
void               EndFrame();
// Channels [first, first + count) of `texture` (a 2D texture or array: `target`), or its depth.
void               Write(const char* name, uint32_t texture, uint32_t target, int first, int count, bool depth = false);

}  // namespace se::StageDump
