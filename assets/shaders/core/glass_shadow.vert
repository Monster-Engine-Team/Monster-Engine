#version 430 core
// The glass seen from the sun, into one cascade (SceneRenderer::RenderGlassShadows).
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 10) in mat4 a_Instance;  // SubmitBatch's copy (model.vert)

uniform mat4 uLightSpaceMatrix;
uniform mat4 uModel;
uniform int  uInstanced;

out vec3 vWorld;
out vec3 vNormal;

void main() {
    mat4 model = uModel;
    if (uInstanced == 1) {
        model       = a_Instance;
        model[0][3] = 0.0, model[1][3] = 0.0, model[2][3] = 0.0;
    }
    vec4 world  = model * vec4(a_Position, 1.0);
    vWorld      = world.xyz;
    vNormal     = transpose(inverse(mat3(model))) * a_Normal;
    gl_Position = uLightSpaceMatrix * world;
}
