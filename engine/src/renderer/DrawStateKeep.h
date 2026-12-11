#pragma once
// The GL state a helper drawing off-screen in the middle of a frame must hand back as it found it
// (the frame's framebuffer, viewport, program, textures on units 0..3, depth, cull, blend,
// scissor). Left behind, the next frame was drawn into a corner of the screen at a mip's size.
// The constructor also sets what full-screen and cube-face draws want; the destructor restores.

#include <glad/glad.h>

namespace se {

struct DrawStateKeep {
    static constexpr int kUnits = 4;
    GLint     viewport[4]{}, scissorBox[4]{}, drawFb = 0, readFb = 0, rbo = 0, program = 0, vao = 0, active = 0;
    GLint     tex2D[kUnits]{}, texCube[kUnits]{}, tex3D[kUnits]{};
    GLint     depthFunc = GL_LESS, depthMask = 1, colorMask[4]{1, 1, 1, 1};
    GLboolean depthTest = GL_FALSE, cull = GL_FALSE, blend = GL_FALSE, scissor = GL_FALSE;
    DrawStateKeep() {
        glGetIntegerv(GL_VIEWPORT, viewport);
        glGetIntegerv(GL_SCISSOR_BOX, scissorBox);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFb);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFb);
        glGetIntegerv(GL_RENDERBUFFER_BINDING, &rbo);
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        for (int u = 0; u < kUnits; ++u) {
            glActiveTexture(GL_TEXTURE0 + u);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex2D[u]);
            glGetIntegerv(GL_TEXTURE_BINDING_CUBE_MAP, &texCube[u]);
            glGetIntegerv(GL_TEXTURE_BINDING_3D, &tex3D[u]);
        }
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
        glGetIntegerv(GL_DEPTH_WRITEMASK, &depthMask);
        glGetIntegerv(GL_COLOR_WRITEMASK, colorMask);
        depthTest = glIsEnabled(GL_DEPTH_TEST);
        cull      = glIsEnabled(GL_CULL_FACE);
        blend     = glIsEnabled(GL_BLEND);
        scissor   = glIsEnabled(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_CULL_FACE);
        glDisable(GL_SCISSOR_TEST);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LESS);
        glDepthMask(GL_TRUE);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }
    ~DrawStateKeep() {
        auto set = [](GLenum cap, GLboolean on) { on ? glEnable(cap) : glDisable(cap); };
        set(GL_DEPTH_TEST, depthTest), set(GL_CULL_FACE, cull), set(GL_BLEND, blend), set(GL_SCISSOR_TEST, scissor);
        glDepthFunc(static_cast<GLenum>(depthFunc));
        glDepthMask(depthMask ? GL_TRUE : GL_FALSE);
        glColorMask(colorMask[0] != 0, colorMask[1] != 0, colorMask[2] != 0, colorMask[3] != 0);
        for (int u = 0; u < kUnits; ++u) {
            glActiveTexture(GL_TEXTURE0 + u);
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(tex2D[u]));
            glBindTexture(GL_TEXTURE_CUBE_MAP, static_cast<GLuint>(texCube[u]));
            glBindTexture(GL_TEXTURE_3D, static_cast<GLuint>(tex3D[u]));
        }
        glActiveTexture(static_cast<GLenum>(active));
        glBindVertexArray(static_cast<GLuint>(vao));
        glUseProgram(static_cast<GLuint>(program));
        glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(rbo));
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(drawFb));
        glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(readFb));
        glScissor(scissorBox[0], scissorBox[1], scissorBox[2], scissorBox[3]);
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    }
};

}  // namespace se
