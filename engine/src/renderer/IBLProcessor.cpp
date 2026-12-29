#include "engine/renderer/IBLProcessor.h"
#include "DrawStateKeep.h"
#include <algorithm>
#include <map>
#include <string>
#include <utility>
#include <cmath>
#include <vector>

#include <glad/glad.h>
#include <stb_image.h>
#include <glm.hpp>
#include <gtc/matrix_transform.hpp>

#include "engine/Log.h"
#include "engine/core/Jobs.h"
#include "engine/core/LoadProfile.h"

namespace se {

uint32_t IBLProcessor::cubemapVAO_ = 0;
uint32_t IBLProcessor::cubemapVBO_ = 0;
bool IBLProcessor::initialized_ = false;

static const char* kCubemapVertexShader = R"(
#version 430 core
layout(location = 0) in vec3 aPos;
out vec3 localPos;
uniform mat4 uProjection;
uniform mat4 uView;
void main() {
    localPos = aPos;
    gl_Position = uProjection * uView * vec4(aPos, 1.0);
}
)";

static const char* kEquirectToCubemapFrag = R"(
#version 430 core
out vec4 FragColor;
in vec3 localPos;
uniform sampler2D uEquirectMap;
const vec2 invAtan = vec2(0.1591, 0.3183);
vec2 SampleSphericalMap(vec3 v) {
    vec2 uv = vec2(atan(v.z, v.x), asin(v.y));
    uv *= invAtan;
    uv += 0.5;
    return uv;
}
void main() {
    vec2 uv = SampleSphericalMap(normalize(localPos));
    vec3 color = texture(uEquirectMap, uv).rgb;
    FragColor = vec4(color, 1.0);
}
)";

static const char* kIrradianceConvolutionFrag = R"(
#version 430 core
out vec4 FragColor;
in vec3 localPos;
uniform samplerCube uEnvironmentMap;
const float PI = 3.14159265359;
void main() {
    vec3 N = normalize(localPos);
    vec3 irradiance = vec3(0.0);
    
    vec3 up = vec3(0.0, 1.0, 0.0);
    vec3 right = normalize(cross(up, N));
    up = normalize(cross(N, right));
    
    float sampleDelta = 0.025;
    float nrSamples = 0.0;
    for (float phi = 0.0; phi < 2.0 * PI; phi += sampleDelta) {
        for (float theta = 0.0; theta < 0.5 * PI; theta += sampleDelta) {
            vec3 tangentSample = vec3(sin(theta) * cos(phi), sin(theta) * sin(phi), cos(theta));
            vec3 sampleVec = tangentSample.x * right + tangentSample.y * up + tangentSample.z * N;
            irradiance += texture(uEnvironmentMap, sampleVec).rgb * cos(theta) * sin(theta);
            nrSamples++;
        }
    }
    irradiance = PI * irradiance * (1.0 / float(nrSamples));
    FragColor = vec4(irradiance, 1.0);
}
)";

static const char* kPrefilteredFrag = R"(
#version 430 core
out vec4 FragColor;
in vec3 localPos;
uniform samplerCube uEnvironmentMap;
uniform float uRoughness;
const float PI = 3.14159265359;

float RadicalInverse_VdC(uint bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}

vec2 Hammersley(uint i, uint N) {
    return vec2(float(i)/float(N), RadicalInverse_VdC(i));
}

vec3 ImportanceSampleGGX(vec2 Xi, vec3 N, float roughness) {
    float a = roughness * roughness;
    float phi = 2.0 * PI * Xi.x;
    float cosTheta = sqrt((1.0 - Xi.y) / (1.0 + (a*a - 1.0) * Xi.y));
    float sinTheta = sqrt(1.0 - cosTheta * cosTheta);
    
    vec3 H = vec3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
    
    vec3 up = abs(N.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
    vec3 tangent = normalize(cross(up, N));
    vec3 bitangent = cross(N, tangent);
    
    return normalize(tangent * H.x + bitangent * H.y + N * H.z);
}

void main() {
    vec3 N = normalize(localPos);
    vec3 R = N;
    vec3 V = R;
    
    const uint SAMPLE_COUNT = 1024u;
    float totalWeight = 0.0;
    vec3 prefilteredColor = vec3(0.0);
    
    for (uint i = 0u; i < SAMPLE_COUNT; ++i) {
        vec2 Xi = Hammersley(i, SAMPLE_COUNT);
        vec3 H = ImportanceSampleGGX(Xi, N, uRoughness);
        vec3 L = normalize(2.0 * dot(V, H) * H - V);
        
        float NdotL = max(dot(N, L), 0.0);
        if (NdotL > 0.0) {
            prefilteredColor += texture(uEnvironmentMap, L).rgb * NdotL;
            totalWeight += NdotL;
        }
    }
    prefilteredColor = prefilteredColor / totalWeight;
    FragColor = vec4(prefilteredColor, 1.0);
}
)";

static const char* kDfgLutFrag = R"(
#version 430 core
out vec4 FragColor;
in vec2 TexCoords;
const float PI = 3.14159265359;

float RadicalInverse_VdC(uint bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}

vec2 Hammersley(uint i, uint N) {
    return vec2(float(i)/float(N), RadicalInverse_VdC(i));
}

vec3 ImportanceSampleGGX(vec2 Xi, vec3 N, float roughness) {
    float a = roughness * roughness;
    float phi = 2.0 * PI * Xi.x;
    float cosTheta = sqrt((1.0 - Xi.y) / (1.0 + (a*a - 1.0) * Xi.y));
    float sinTheta = sqrt(1.0 - cosTheta * cosTheta);
    return vec3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
}

float GeometrySchlickGGX(float NdotV, float roughness) {
    float a = roughness;
    float k = (a * a) / 2.0;
    return NdotV / (NdotV * (1.0 - k) + k);
}

float GeometrySmith(vec3 N, vec3 V, vec3 L, float roughness) {
    float NdotV = max(dot(N, V), 0.0);
    float NdotL = max(dot(N, L), 0.0);
    float ggx2 = GeometrySchlickGGX(NdotV, roughness);
    float ggx1 = GeometrySchlickGGX(NdotL, roughness);
    return ggx1 * ggx2;
}

vec2 IntegrateBRDF(float NdotV, float roughness) {
    vec3 V;
    V.x = sqrt(1.0 - NdotV * NdotV);
    V.y = 0.0;
    V.z = NdotV;
    
    float A = 0.0;
    float B = 0.0;
    
    vec3 N = vec3(0.0, 0.0, 1.0);
    
    const uint SAMPLE_COUNT = 1024u;
    for (uint i = 0u; i < SAMPLE_COUNT; ++i) {
        vec2 Xi = Hammersley(i, SAMPLE_COUNT);
        vec3 H = ImportanceSampleGGX(Xi, N, roughness);
        vec3 L = normalize(2.0 * dot(V, H) * H - V);
        
        float NdotL = max(L.z, 0.0);
        float NdotH = max(H.z, 0.0);
        float VdotH = max(dot(V, H), 0.0);
        
        if (NdotL > 0.0) {
            float G = GeometrySmith(N, V, L, roughness);
            float G_Vis = (G * VdotH) / (NdotH * NdotV);
            float Fc = pow(1.0 - VdotH, 5.0);
            
            A += (1.0 - Fc) * G_Vis;
            B += Fc * G_Vis;
        }
    }
    A /= float(SAMPLE_COUNT);
    B /= float(SAMPLE_COUNT);
    return vec2(A, B);
}

void main() {
    // All four written: with only two, the alpha is whatever it happens to be, and a blend left
    // on by whoever drew last then keeps the table from being written at all.
    FragColor = vec4(IntegrateBRDF(max(TexCoords.x, 1e-3), TexCoords.y), 0.0, 1.0);
}
)";

static const char* kQuadVertexShader = R"(
#version 430 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec2 aTexCoords;
out vec2 TexCoords;
void main() {
    TexCoords = aTexCoords;
    gl_Position = vec4(aPos, 1.0);
}
)";

static float cubeVertices[] = {
    -1.0f,  1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  1.0f, -1.0f, -1.0f,
     1.0f, -1.0f, -1.0f,  1.0f,  1.0f, -1.0f, -1.0f,  1.0f, -1.0f,
    -1.0f, -1.0f,  1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  1.0f, -1.0f,
    -1.0f,  1.0f, -1.0f, -1.0f,  1.0f,  1.0f, -1.0f, -1.0f,  1.0f,
     1.0f, -1.0f, -1.0f,  1.0f, -1.0f,  1.0f,  1.0f,  1.0f,  1.0f,
     1.0f,  1.0f,  1.0f,  1.0f,  1.0f, -1.0f,  1.0f, -1.0f, -1.0f,
    -1.0f, -1.0f,  1.0f, -1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f,
     1.0f,  1.0f,  1.0f,  1.0f, -1.0f,  1.0f, -1.0f, -1.0f,  1.0f,
    -1.0f,  1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f,  1.0f,  1.0f,
     1.0f,  1.0f,  1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f, -1.0f,
    -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  1.0f,  1.0f, -1.0f, -1.0f,
     1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f
};

void IBLProcessor::InitCubeGeometry() {
    if (initialized_) return;
    
    glGenVertexArrays(1, &cubemapVAO_);
    glGenBuffers(1, &cubemapVBO_);
    glBindVertexArray(cubemapVAO_);
    glBindBuffer(GL_ARRAY_BUFFER, cubemapVBO_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(cubeVertices), cubeVertices, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);
    glBindVertexArray(0);
    
    initialized_ = true;
}

// Each program compiled once and kept, like the cube above: every sky and room cubemap of a load
// compiled and linked its three again (48 of them at the test level, half a second).
uint32_t IBLProcessor::CreateCubemapShader(const std::string& vertSrc, const std::string& fragSrc) {
    static std::map<std::pair<std::string, std::string>, uint32_t> kept;
    const auto source = std::make_pair(vertSrc, fragSrc);
    if (const auto it = kept.find(source); it != kept.end()) return it->second;
    SE_LOAD_SCOPE("sky: cubemap programs");
    uint32_t vertShader = glCreateShader(GL_VERTEX_SHADER);
    const char* vSrc = vertSrc.c_str();
    glShaderSource(vertShader, 1, &vSrc, nullptr);
    glCompileShader(vertShader);
    
    int success;
    glGetShaderiv(vertShader, GL_COMPILE_STATUS, &success);
    if (!success) {
        char log[512];
        glGetShaderInfoLog(vertShader, 512, nullptr, log);
        SE_LOG_ERROR("[IBL] Vertex shader error: {}", log);
    }
    
    uint32_t fragShader = glCreateShader(GL_FRAGMENT_SHADER);
    const char* fSrc = fragSrc.c_str();
    glShaderSource(fragShader, 1, &fSrc, nullptr);
    glCompileShader(fragShader);
    
    glGetShaderiv(fragShader, GL_COMPILE_STATUS, &success);
    if (!success) {
        char log[512];
        glGetShaderInfoLog(fragShader, 512, nullptr, log);
        SE_LOG_ERROR("[IBL] Fragment shader error: {}", log);
    }
    
    uint32_t program = glCreateProgram();
    glAttachShader(program, vertShader);
    glAttachShader(program, fragShader);
    glLinkProgram(program);
    
    glDeleteShader(vertShader);
    glDeleteShader(fragShader);
    kept[source] = program;
    return program;
}

uint32_t IBLProcessor::LoadHDRTexture(const std::filesystem::path& path) {
    SE_LOAD_SCOPE("sky: HDR read and upload");
    stbi_set_flip_vertically_on_load(true);
    int width, height, nrComponents;
    float* data = nullptr;
    {
        SE_LOAD_SCOPE("sky: HDR decode");
        data = stbi_loadf(path.string().c_str(), &width, &height, &nrComponents, 0);
    }
    
    if (!data) {
        SE_LOG_ERROR("[IBL] Failed to load HDR: {}", path.string());
        return 0;
    }
    
    uint32_t hdrTexture;
    glGenTextures(1, &hdrTexture);
    glBindTexture(GL_TEXTURE_2D, hdrTexture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB16F, width, height, 0, GL_RGB, GL_FLOAT, data);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    
    stbi_image_free(data);
    SE_LOG_INFO("[IBL] Loaded HDR: {} ({}x{})", path.filename().string(), width, height);
    
    return hdrTexture;
}

uint32_t IBLProcessor::EquirectToCubemap(uint32_t equirectTex, int size) {
    InitCubeGeometry();
    
    uint32_t cubemap;
    glGenTextures(1, &cubemap);
    glBindTexture(GL_TEXTURE_CUBE_MAP, cubemap);
    for (int i = 0; i < 6; ++i) {
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + i, 0, GL_RGB16F, size, size, 0, GL_RGB, GL_FLOAT, nullptr);
    }
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    
    uint32_t fbo, rbo;
    glGenFramebuffers(1, &fbo);
    glGenRenderbuffers(1, &rbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glBindRenderbuffer(GL_RENDERBUFFER, rbo);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, size, size);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rbo);
    
    uint32_t shader = CreateCubemapShader(kCubemapVertexShader, kEquirectToCubemapFrag);
    glUseProgram(shader);
    glUniform1i(glGetUniformLocation(shader, "uEquirectMap"), 0);
    
    glm::mat4 captureProjection = glm::perspective(glm::radians(90.0f), 1.0f, 0.1f, 10.0f);
    glm::mat4 captureViews[] = {
        glm::lookAt(glm::vec3(0.0f), glm::vec3( 1.0f,  0.0f,  0.0f), glm::vec3(0.0f, -1.0f,  0.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3(-1.0f,  0.0f,  0.0f), glm::vec3(0.0f, -1.0f,  0.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f,  1.0f,  0.0f), glm::vec3(0.0f,  0.0f,  1.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f, -1.0f,  0.0f), glm::vec3(0.0f,  0.0f, -1.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f,  0.0f,  1.0f), glm::vec3(0.0f, -1.0f,  0.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f,  0.0f, -1.0f), glm::vec3(0.0f, -1.0f,  0.0f))
    };
    
    glUniformMatrix4fv(glGetUniformLocation(shader, "uProjection"), 1, GL_FALSE, &captureProjection[0][0]);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, equirectTex);
    
    glViewport(0, 0, size, size);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    for (int i = 0; i < 6; ++i) {
        glUniformMatrix4fv(glGetUniformLocation(shader, "uView"), 1, GL_FALSE, &captureViews[i][0][0]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X + i, cubemap, 0);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        
        glBindVertexArray(cubemapVAO_);
        glDrawArrays(GL_TRIANGLES, 0, 36);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    
    glBindTexture(GL_TEXTURE_CUBE_MAP, cubemap);
    glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
    
    glDeleteFramebuffers(1, &fbo);
    glDeleteRenderbuffers(1, &rbo);
    
    SE_LOG_INFO("[IBL] Created environment cubemap: {}x{}", size, size);
    return cubemap;
}

uint32_t IBLProcessor::GenerateIrradianceCubemap(uint32_t envCubemap, int size) {
    InitCubeGeometry();
    
    uint32_t irradianceMap;
    glGenTextures(1, &irradianceMap);
    glBindTexture(GL_TEXTURE_CUBE_MAP, irradianceMap);
    for (int i = 0; i < 6; ++i) {
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + i, 0, GL_RGB16F, size, size, 0, GL_RGB, GL_FLOAT, nullptr);
    }
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    
    uint32_t fbo, rbo;
    glGenFramebuffers(1, &fbo);
    glGenRenderbuffers(1, &rbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glBindRenderbuffer(GL_RENDERBUFFER, rbo);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, size, size);
    
    uint32_t shader = CreateCubemapShader(kCubemapVertexShader, kIrradianceConvolutionFrag);
    glUseProgram(shader);
    glUniform1i(glGetUniformLocation(shader, "uEnvironmentMap"), 0);
    
    glm::mat4 captureProjection = glm::perspective(glm::radians(90.0f), 1.0f, 0.1f, 10.0f);
    glm::mat4 captureViews[] = {
        glm::lookAt(glm::vec3(0.0f), glm::vec3( 1.0f,  0.0f,  0.0f), glm::vec3(0.0f, -1.0f,  0.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3(-1.0f,  0.0f,  0.0f), glm::vec3(0.0f, -1.0f,  0.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f,  1.0f,  0.0f), glm::vec3(0.0f,  0.0f,  1.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f, -1.0f,  0.0f), glm::vec3(0.0f,  0.0f, -1.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f,  0.0f,  1.0f), glm::vec3(0.0f, -1.0f,  0.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f,  0.0f, -1.0f), glm::vec3(0.0f, -1.0f,  0.0f))
    };
    
    glUniformMatrix4fv(glGetUniformLocation(shader, "uProjection"), 1, GL_FALSE, &captureProjection[0][0]);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_CUBE_MAP, envCubemap);
    
    glViewport(0, 0, size, size);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    for (int i = 0; i < 6; ++i) {
        glUniformMatrix4fv(glGetUniformLocation(shader, "uView"), 1, GL_FALSE, &captureViews[i][0][0]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X + i, irradianceMap, 0);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        
        glBindVertexArray(cubemapVAO_);
        glDrawArrays(GL_TRIANGLES, 0, 36);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    
    glDeleteFramebuffers(1, &fbo);
    glDeleteRenderbuffers(1, &rbo);
    
    SE_LOG_INFO("[IBL] Created irradiance cubemap: {}x{}", size, size);
    return irradianceMap;
}

uint32_t IBLProcessor::GeneratePrefilteredCubemap(uint32_t envCubemap, int baseSize, int& outMipLevels) {
    InitCubeGeometry();
    
    uint32_t prefilteredMap;
    glGenTextures(1, &prefilteredMap);
    glBindTexture(GL_TEXTURE_CUBE_MAP, prefilteredMap);
    for (int i = 0; i < 6; ++i) {
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + i, 0, GL_RGB16F, baseSize, baseSize, 0, GL_RGB, GL_FLOAT, nullptr);
    }
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
    
    uint32_t shader = CreateCubemapShader(kCubemapVertexShader, kPrefilteredFrag);
    glUseProgram(shader);
    glUniform1i(glGetUniformLocation(shader, "uEnvironmentMap"), 0);
    
    glm::mat4 captureProjection = glm::perspective(glm::radians(90.0f), 1.0f, 0.1f, 10.0f);
    glm::mat4 captureViews[] = {
        glm::lookAt(glm::vec3(0.0f), glm::vec3( 1.0f,  0.0f,  0.0f), glm::vec3(0.0f, -1.0f,  0.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3(-1.0f,  0.0f,  0.0f), glm::vec3(0.0f, -1.0f,  0.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f,  1.0f,  0.0f), glm::vec3(0.0f,  0.0f,  1.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f, -1.0f,  0.0f), glm::vec3(0.0f,  0.0f, -1.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f,  0.0f,  1.0f), glm::vec3(0.0f, -1.0f,  0.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f,  0.0f, -1.0f), glm::vec3(0.0f, -1.0f,  0.0f))
    };
    glUniformMatrix4fv(glGetUniformLocation(shader, "uProjection"), 1, GL_FALSE, &captureProjection[0][0]);
    
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_CUBE_MAP, envCubemap);
    
    uint32_t fbo, rbo;
    glGenFramebuffers(1, &fbo);
    glGenRenderbuffers(1, &rbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    
    outMipLevels = 5;
    for (int mip = 0; mip < outMipLevels; ++mip) {
        int mipWidth = static_cast<int>(baseSize * std::pow(0.5f, mip));
        int mipHeight = mipWidth;
        
        glBindRenderbuffer(GL_RENDERBUFFER, rbo);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, mipWidth, mipHeight);
        glViewport(0, 0, mipWidth, mipHeight);
        
        float roughness = static_cast<float>(mip) / static_cast<float>(outMipLevels - 1);
        glUniform1f(glGetUniformLocation(shader, "uRoughness"), roughness);
        
        for (int i = 0; i < 6; ++i) {
            glUniformMatrix4fv(glGetUniformLocation(shader, "uView"), 1, GL_FALSE, &captureViews[i][0][0]);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X + i, prefilteredMap, mip);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            
            glBindVertexArray(cubemapVAO_);
            glDrawArrays(GL_TRIANGLES, 0, 36);
        }
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    
    glDeleteFramebuffers(1, &fbo);
    glDeleteRenderbuffers(1, &rbo);
    
    SE_LOG_INFO("[IBL] Created prefiltered cubemap: {}x{} ({} mips)", baseSize, baseSize, outMipLevels);
    return prefilteredMap;
}

// The table's two terms for a view angle and a roughness (Karis 2013, "split sum"): what a
// surface of specular colour f0 reflects of an even environment is f0 * scale + bias. Worked out
// here, on the CPU, with the visibility term the shaders light with (Smith, height correlated):
// the same numbers on every machine, and nothing of the GL state can get between them and the
// texture. `out`: size * size pairs, the view angle's cosine along x, the roughness along y.
void IBLProcessor::ComputeDfg(int size, std::vector<float>& out) {
    out.assign(static_cast<size_t>(size) * size * 2, 0.0f);
    const int   samples = 512;
    const float pi      = 3.14159265358979f;
    // Each row on a worker of its own (a row only writes its own numbers): a fifth of a second on
    // one thread.
    LoadJobs().ParallelFor(0, static_cast<size_t>(size), [&](size_t row) {
        const int   y          = static_cast<int>(row);
        const float perceptual = (static_cast<float>(y) + 0.5f) / static_cast<float>(size);
        const float a          = std::max(perceptual * perceptual, 1e-3f), a2 = a * a;
        for (int x = 0; x < size; ++x) {
            const float NoV = std::max((static_cast<float>(x) + 0.5f) / static_cast<float>(size), 1e-3f);
            const float Vx = std::sqrt(1.0f - NoV * NoV), Vz = NoV;
            double scale = 0.0, bias = 0.0;
            for (int i = 0; i < samples; ++i) {
                // Hammersley point, then a half vector drawn from the GGX distribution.
                uint32_t bits = static_cast<uint32_t>(i);
                bits = (bits << 16u) | (bits >> 16u);
                bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
                bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
                bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
                bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
                const float u1 = (static_cast<float>(i) + 0.5f) / static_cast<float>(samples), u2 = static_cast<float>(bits) * 2.3283064365386963e-10f;
                const float phi = 2.0f * pi * u1;
                const float cosT = std::sqrt(std::max(0.0f, (1.0f - u2) / (1.0f + (a2 - 1.0f) * u2))), sinT = std::sqrt(std::max(0.0f, 1.0f - cosT * cosT));
                const float Hx = std::cos(phi) * sinT, Hy = std::sin(phi) * sinT, Hz = cosT;
                const float VoH = Vx * Hx + Vz * Hz;
                const float Lz  = 2.0f * VoH * Hz - Vz;  // the light's direction: the view mirrored in the half vector
                if (Lz <= 0.0f || VoH <= 0.0f || Hz <= 0.0f) continue;
                const float NoL = Lz;
                const float vis = 0.5f / (NoL * std::sqrt(NoV * NoV * (1.0f - a2) + a2) + NoV * std::sqrt(NoL * NoL * (1.0f - a2) + a2));
                const float w   = 4.0f * vis * NoL * VoH / Hz;
                const float fc  = std::pow(1.0f - VoH, 5.0f);
                scale += (1.0 - fc) * w;
                bias  += fc * w;
            }
            out[(static_cast<size_t>(y) * size + x) * 2]     = static_cast<float>(scale / samples);
            out[(static_cast<size_t>(y) * size + x) * 2 + 1] = static_cast<float>(bias / samples);
        }
    });
}

uint32_t IBLProcessor::GenerateDfgLut(int size) {
    static std::vector<float> table;  // the same for every environment: worked out once
    static int                tableSize = 0;
    if (tableSize != size) {
        ComputeDfg(size, table);
        tableSize = size;
    }
    uint32_t lutTexture;
    glGenTextures(1, &lutTexture);
    glBindTexture(GL_TEXTURE_2D, lutTexture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RG16F, size, size, 0, GL_RG, GL_FLOAT, table.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, 0);
    SE_LOG_INFO("[IBL] Created DFG LUT: {}x{}", size, size);
    return lutTexture;
}
IBLResult IBLProcessor::ProcessHDR(const std::filesystem::path& hdrPath, int cubemapSize) {
    IBLResult result;
    
    SE_LOG_INFO("[IBL] Processing HDR: {}", hdrPath.filename().string());
    
    uint32_t hdrTexture = LoadHDRTexture(hdrPath);
    if (hdrTexture == 0) {
        SE_LOG_ERROR("[IBL] Failed to load HDR texture");
        return result;
    }
    
    {
        SE_LOAD_SCOPE("sky: cubemaps (gpu)");
        result.EnvironmentCubemap = EquirectToCubemap(hdrTexture, cubemapSize);
        result.IrradianceCubemap = GenerateIrradianceCubemap(result.EnvironmentCubemap, 32);
        result.PrefilteredCubemap = GeneratePrefilteredCubemap(result.EnvironmentCubemap, 128, result.PrefilteredMipLevels);
    }
    {
        SE_LOAD_SCOPE("sky: DFG table");
        result.DfgLut = GenerateDfgLut(128);
    }
    result.CubemapSize = cubemapSize;
    result.Valid = true;
    
    glDeleteTextures(1, &hdrTexture);
    
    SE_LOG_INFO("[IBL] HDR processing complete");
    return result;
}

// (The drawing state is kept and put back, DrawStateKeep.h: run in the middle of the game, a sky
// made again as the sun moves, it left the viewport at its last mip's size and the next picture
// was drawn into a corner of the screen, the rest black, one frame each time a sky came in.)

IBLResult IBLProcessor::ProcessEquirect(const float* rgb, int width, int height, int cubemapSize) {
    IBLResult result;
    if (!rgb || width <= 0 || height <= 0) return result;
    const DrawStateKeep keep;
    uint32_t texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB16F, width, height, 0, GL_RGB, GL_FLOAT, rgb);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    {
        SE_LOAD_SCOPE("sky: panorama cubemaps (gpu)");
        result.EnvironmentCubemap = EquirectToCubemap(texture, cubemapSize);
        result.IrradianceCubemap  = GenerateIrradianceCubemap(result.EnvironmentCubemap, 32);
        result.PrefilteredCubemap = GeneratePrefilteredCubemap(result.EnvironmentCubemap, 128, result.PrefilteredMipLevels);
    }
    {
        SE_LOAD_SCOPE("sky: DFG table");
        result.DfgLut = GenerateDfgLut(128);
    }
    result.CubemapSize        = cubemapSize;
    result.Valid              = true;
    glDeleteTextures(1, &texture);
    return result;
}

void IBLProcessor::Cleanup(IBLResult& result) {
    if (result.EnvironmentCubemap) glDeleteTextures(1, &result.EnvironmentCubemap);
    if (result.IrradianceCubemap) glDeleteTextures(1, &result.IrradianceCubemap);
    if (result.PrefilteredCubemap) glDeleteTextures(1, &result.PrefilteredCubemap);
    if (result.DfgLut) glDeleteTextures(1, &result.DfgLut);
    result = IBLResult{};
}
// -----------------------------------------------------------------------------
// IBLRefresher
// -----------------------------------------------------------------------------
namespace {
// Filtered importance sampling (Krivanek and Colbert, GPU Gems 3 ch. 20): each sample reads the
// environment at the mip whose texels cover as much of the sphere as the sample stands for, so a
// few dozen samples give what thousands do from the top level, without the noise.
const char* kFisCommon = R"(
const float PI = 3.14159265359;
uniform samplerCube uEnvironmentMap;
uniform float uTexelAngle;  // the solid angle of a texel at the top of uEnvironmentMap
float RadicalInverse_VdC(uint bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}
vec3 Around(vec3 n, vec3 local) {
    vec3 up = abs(n.y) < 0.999 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    vec3 t  = normalize(cross(up, n));
    vec3 b  = cross(n, t);
    return normalize(t * local.x + b * local.y + n * local.z);
}
// The mip a sample of probability density pdf (per steradian) reads, one of count.
float LodFor(float pdf, uint count) {
    return max(0.5 * log2(1.0 / (float(count) * max(pdf, 1e-6) * uTexelAngle)) + 1.0, 0.0);
}
)";

// What a surface facing each way receives from the sky, over pi (as GenerateIrradianceCubemap
// keeps it): the mean of cosine-weighted samples.
const char* kIrradianceFisFrag = R"(
#version 430 core
out vec4 FragColor;
in vec3 localPos;
#include_fis
void main() {
    vec3 n = normalize(localPos);
    const uint count = 128u;
    vec3 sum = vec3(0.0);
    for (uint i = 0u; i < count; ++i) {
        vec2  xi   = vec2((float(i) + 0.5) / float(count), RadicalInverse_VdC(i));
        float phi  = 2.0 * PI * xi.x;
        float cosT = sqrt(1.0 - xi.y);
        float sinT = sqrt(xi.y);
        vec3  l    = Around(n, vec3(cos(phi) * sinT, sin(phi) * sinT, cosT));
        sum += textureLod(uEnvironmentMap, l, LodFor(cosT / PI, count)).rgb;
    }
    FragColor = vec4(sum / float(count), 1.0);
}
)";

// The sky as a surface of roughness uRoughness mirrors it (GGX, the view along the normal), as
// GeneratePrefilteredCubemap makes it. Roughness 0 is the sky itself.
const char* kPrefilteredFisFrag = R"(
#version 430 core
out vec4 FragColor;
in vec3 localPos;
uniform float uRoughness;
uniform float uBaseLod;  // the environment's mip as fine as this map's top
#include_fis
void main() {
    vec3 n = normalize(localPos);
    if (uRoughness < 1e-3) {
        FragColor = vec4(textureLod(uEnvironmentMap, n, uBaseLod).rgb, 1.0);
        return;
    }
    const uint count = 96u;
    float a  = uRoughness * uRoughness;
    float a2 = a * a;
    vec3  sum    = vec3(0.0);
    float weight = 0.0;
    for (uint i = 0u; i < count; ++i) {
        vec2  xi    = vec2((float(i) + 0.5) / float(count), RadicalInverse_VdC(i));
        float phi   = 2.0 * PI * xi.x;
        float cosH  = sqrt((1.0 - xi.y) / (1.0 + (a2 - 1.0) * xi.y));
        float sinH  = sqrt(1.0 - cosH * cosH);
        vec3  h     = Around(n, vec3(cos(phi) * sinH, sin(phi) * sinH, cosH));
        vec3  l     = normalize(2.0 * dot(n, h) * h - n);
        float NoL   = dot(n, l);
        if (NoL <= 0.0) continue;
        float d     = cosH * cosH * (a2 - 1.0) + 1.0;
        float D     = a2 / (PI * d * d);
        // pdf of l: D(h) cos(h) / (4 (v.h)), with v = n: D / 4.
        sum    += textureLod(uEnvironmentMap, l, LodFor(D * 0.25, count)).rgb * NoL;
        weight += NoL;
    }
    FragColor = vec4(sum / max(weight, 1e-6), 1.0);
}
)";

std::string WithFis(const char* frag) {
    std::string s = frag;
    const std::string mark = "#include_fis";
    s.replace(s.find(mark), mark.size(), kFisCommon);
    return s;
}

constexpr int kDrawnOutside = 10;  // IBLRefresher's phase while the caller draws the environment

uint32_t NewCube(int size, bool mips) {
    uint32_t cube = 0;
    glGenTextures(1, &cube);
    glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
    for (int i = 0; i < 6; ++i) glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + i, 0, GL_RGB16F, size, size, 0, GL_RGB, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, mips ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    if (mips) glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
    return cube;
}

}  // namespace

const glm::mat4& IBLRefresher::FaceView(int face) {
    static const glm::mat4 views[] = {
        glm::lookAt(glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3(-1.0f, 0.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.0f, -1.0f, 0.0f)),
        glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, -1.0f, 0.0f)),
    };
    return views[face];
}

void IBLRefresher::Resize(int cubemapSize) {
    if (cubemapSize == cubemapSize_) return;
    for (IBLResult& set : sets_) {
        set.DfgLut = 0;
        IBLProcessor::Cleanup(set);
    }
    cubemapSize_ = cubemapSize;
}

IBLResult& IBLRefresher::Back() {
    IBLResult& set = sets_[1 - front_];
    if (!set.EnvironmentCubemap) {
        set.EnvironmentCubemap = NewCube(cubemapSize_, true);
        set.IrradianceCubemap  = NewCube(32, false);
        set.PrefilteredCubemap = NewCube(128, true);
    }
    return set;
}

uint32_t IBLRefresher::BeginCube(int cubemapSize) {
    if (phase_ != 0 || cubemapSize <= 0) return 0;
    const DrawStateKeep keep;
    Resize(cubemapSize);
    phase_ = kDrawnOutside;
    return Back().EnvironmentCubemap;
}

void IBLRefresher::CubeDrawn() {
    if (phase_ != kDrawnOutside) return;
    const DrawStateKeep keep;
    glBindTexture(GL_TEXTURE_CUBE_MAP, Back().EnvironmentCubemap);
    glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
    phase_ = 2;
}

bool IBLRefresher::Begin(const float* rgb, int width, int height, int cubemapSize) {
    if (phase_ != 0 || !rgb || width <= 0 || height <= 0 || cubemapSize <= 0) return false;
    const DrawStateKeep keep;
    Resize(cubemapSize);
    if (!equirect_ || width != equirectW_ || height != equirectH_) {
        if (equirect_) glDeleteTextures(1, &equirect_);
        glGenTextures(1, &equirect_);
        glBindTexture(GL_TEXTURE_2D, equirect_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB16F, width, height, 0, GL_RGB, GL_FLOAT, rgb);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        equirectW_ = width, equirectH_ = height;
    } else {
        glBindTexture(GL_TEXTURE_2D, equirect_);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGB, GL_FLOAT, rgb);
    }
    phase_ = 1;
    return true;
}

bool IBLRefresher::Step() {
    if (phase_ == 0 || phase_ == kDrawnOutside) return false;
    const DrawStateKeep keep;
    glDisable(GL_DEPTH_TEST);  // (no depth attached: the cube seen from inside covers each face once)
    glDepthMask(GL_FALSE);
    IBLProcessor::InitCubeGeometry();
    IBLResult& set = Back();
    if (!fbo_) glGenFramebuffers(1, &fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    const glm::mat4 projection = glm::perspective(glm::radians(90.0f), 1.0f, 0.1f, 10.0f);
    const float     texelAngle = 4.0f * 3.14159265f / (6.0f * static_cast<float>(cubemapSize_) * static_cast<float>(cubemapSize_));
    const auto      faces      = [&](uint32_t shader, uint32_t target, int size, int mip) {
        glViewport(0, 0, size, size);
        for (int face = 0; face < 6; ++face) {
            glUniformMatrix4fv(glGetUniformLocation(shader, "uView"), 1, GL_FALSE, &FaceView(face)[0][0]);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, target, mip);
            glBindVertexArray(IBLProcessor::cubemapVAO_);
            glDrawArrays(GL_TRIANGLES, 0, 36);
        }
    };
    const auto use = [&](uint32_t shader, GLenum kind, uint32_t source) {
        glUseProgram(shader);
        glUniformMatrix4fv(glGetUniformLocation(shader, "uProjection"), 1, GL_FALSE, &projection[0][0]);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(kind, source);
    };
    switch (phase_) {
        case 1: {  // the panorama onto the cube, and its mips
            const uint32_t shader = IBLProcessor::CreateCubemapShader(kCubemapVertexShader, kEquirectToCubemapFrag);
            use(shader, GL_TEXTURE_2D, equirect_);
            glUniform1i(glGetUniformLocation(shader, "uEquirectMap"), 0);
            faces(shader, set.EnvironmentCubemap, cubemapSize_, 0);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glBindTexture(GL_TEXTURE_CUBE_MAP, set.EnvironmentCubemap);
            glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
            phase_ = 2;
            return false;
        }
        case 2: {  // what a surface receives
            static const std::string frag   = WithFis(kIrradianceFisFrag);
            const uint32_t           shader = IBLProcessor::CreateCubemapShader(kCubemapVertexShader, frag);
            use(shader, GL_TEXTURE_CUBE_MAP, set.EnvironmentCubemap);
            glUniform1i(glGetUniformLocation(shader, "uEnvironmentMap"), 0);
            glUniform1f(glGetUniformLocation(shader, "uTexelAngle"), texelAngle);
            faces(shader, set.IrradianceCubemap, 32, 0);
            phase_ = 3;
            return false;
        }
        default: {  // what a surface mirrors, rougher at each mip
            static const std::string frag   = WithFis(kPrefilteredFisFrag);
            const uint32_t           shader = IBLProcessor::CreateCubemapShader(kCubemapVertexShader, frag);
            use(shader, GL_TEXTURE_CUBE_MAP, set.EnvironmentCubemap);
            glUniform1i(glGetUniformLocation(shader, "uEnvironmentMap"), 0);
            glUniform1f(glGetUniformLocation(shader, "uTexelAngle"), texelAngle);
            glUniform1f(glGetUniformLocation(shader, "uBaseLod"), std::max(std::log2(static_cast<float>(cubemapSize_) / 128.0f), 0.0f));
            const int levels = 5;
            for (int mip = 0; mip < levels; ++mip) {
                glUniform1f(glGetUniformLocation(shader, "uRoughness"), static_cast<float>(mip) / static_cast<float>(levels - 1));
                faces(shader, set.PrefilteredCubemap, 128 >> mip, mip);
            }
            set.CubemapSize          = cubemapSize_;
            set.PrefilteredMipLevels = levels;
            set.DfgLut               = 0;
            set.Valid                = true;
            front_                   = 1 - front_;
            phase_                   = 0;
            return true;
        }
    }
}

void IBLRefresher::Release() {
    for (IBLResult& set : sets_) {
        set.DfgLut = 0;
        IBLProcessor::Cleanup(set);
    }
    if (equirect_) glDeleteTextures(1, &equirect_);
    if (fbo_) glDeleteFramebuffers(1, &fbo_);
    equirect_ = fbo_ = 0;
    front_ = phase_ = cubemapSize_ = equirectW_ = equirectH_ = 0;
}

}  // namespace se
