#version 430 core

// G-Buffer vertex shader for skinned models
// Uses bone matrices to transform vertices

layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec2 a_TexCoord;
// As the mesh lays them out (SkinnedMesh.cpp; 3 and 4 are its tangent and bitangent): read from
// there, the weights came out as nothing and the body was drawn here as it was modelled, arms out,
// a second body in the depth that everything reading it took for real (a ghost against the sky).
layout(location = 5) in ivec4 a_BoneIDs;
layout(location = 6) in vec4 a_BoneWeights;

out vec3 v_WorldPos;
out vec3 v_Normal;
out vec2 v_TexCoord;

uniform mat4 uView;
uniform mat4 uProj;
uniform mat4 uModel;

const int MAX_BONES = 128;
uniform mat4 uBoneMatrices[MAX_BONES];
uniform bool uHasBones;

// Where the mesh was last frame: its transform then, and its bones' then, from uWasBones in the
// buffer (a second array of uniforms this long is more than a vertex shader may have). uMoved 0:
// not known (new, or put somewhere else): taken to have stood still.
layout(std430, binding = 10) readonly buffer SeWasBones { mat4 seWasBones[]; };
uniform mat4 uWasModel;
uniform int  uMoved, uWasBones;
out vec3 v_Moved;

void main() {
    vec4 localPos, localWas;
    vec3 localNormal;
    
    if (uHasBones) {
        mat4 boneTransform = mat4(0.0);
        mat4 was = mat4(0.0);
        float totalWeight = 0.0;
        
        for (int i = 0; i < 4; i++) {
            int boneId = a_BoneIDs[i];
            float weight = a_BoneWeights[i];
            
            if (boneId >= 0 && boneId < MAX_BONES && weight > 0.0) {
                boneTransform += uBoneMatrices[boneId] * weight;
                if (uMoved == 1) was += seWasBones[uWasBones + boneId] * weight;
                totalWeight += weight;
            }
        }
        
        if (totalWeight > 0.0) {
            boneTransform /= totalWeight;
            was /= totalWeight;
        } else {
            boneTransform = mat4(1.0);
            was = mat4(1.0);
        }
        
        localPos = boneTransform * vec4(a_Position, 1.0);
        localWas = was * vec4(a_Position, 1.0);
        localNormal = mat3(boneTransform) * a_Normal;
    } else {
        localPos = vec4(a_Position, 1.0);
        localWas = localPos;
        localNormal = a_Normal;
    }
    
    vec4 worldPos = uModel * localPos;
    v_WorldPos = worldPos.xyz;
    v_Moved = uMoved == 1 ? worldPos.xyz - (uWasModel * localWas).xyz : vec3(0.0);
    
    mat3 normalMatrix = transpose(inverse(mat3(uModel)));
    v_Normal = normalize(normalMatrix * localNormal);
    
    v_TexCoord = a_TexCoord;
    
    gl_Position = uProj * uView * worldPos;
}
