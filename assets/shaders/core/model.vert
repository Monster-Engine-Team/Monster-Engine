#version 330 core

// Vertex layout for loaded models (Position, Normal, TexCoord, Tangent, Bitangent)
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec2 a_TexCoord;
layout(location = 3) in vec3 a_Tangent;
layout(location = 4) in vec3 a_Bitangent;
layout(location = 5) in vec2 a_LightUV;   // where the mesh has baked light: its place in the lightmap (negative: none)

uniform mat4 uModel;
uniform mat4 uView;
uniform mat4 uProj;
uniform mat4 uLightSpaceMatrix;
uniform int   uShading;      // 3: foliage (open_world.glsl), moved by the wind
uniform float uShadingTime;  // s

out vec3 v_FragPos;
out vec3 v_Normal;
out vec2 v_TexCoord;
out vec3 v_ViewPos;
out vec4 v_LightSpacePos;
out mat3 v_TBN;
out vec2 v_LightUV;

void main() {
    vec4 worldPosition = uModel * vec4(a_Position, 1.0);
    if (uShading == 3) {
        // Foliage sways, the more the further out from its root (uv.x), each plant in its own time
        // (the fractional part of uv.y is its own shade, here its own phase).
        float w  = a_TexCoord.x * a_TexCoord.x;
        float ph = dot(worldPosition.xz, vec2(0.11, 0.07)) + fract(a_TexCoord.y) * 6.2831;
        float s  = 0.65 + 0.35 * sin(uShadingTime * 1.3 + ph) + 0.15 * sin(uShadingTime * 3.1 + ph * 2.3);
        worldPosition.xz += vec2(0.85, 0.35) * (0.22 * w * s);
        worldPosition.y  -= 0.05 * w * s;
    }
    v_FragPos = worldPosition.xyz;
    
    // Normal matrix for proper normal transformation
    mat3 normalMatrix = mat3(transpose(inverse(uModel)));
    v_Normal = normalize(normalMatrix * a_Normal);
    
    v_TexCoord = a_TexCoord;
    v_LightUV  = a_LightUV;
    v_ViewPos = inverse(uView)[3].xyz;
    v_LightSpacePos = uLightSpaceMatrix * worldPosition;
    
    // TBN matrix for normal mapping
    vec3 T = normalize(normalMatrix * a_Tangent);
    vec3 B = normalize(normalMatrix * a_Bitangent);
    vec3 N = v_Normal;
    v_TBN = mat3(T, B, N);
    
    gl_Position = uProj * uView * worldPosition;
}
