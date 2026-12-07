#pragma once
#include <engine/utils/FilesHandler.h>

#include <glm.hpp>
#include <unordered_map>

#include "se_pch.h"

namespace se {

class Shader {
   public:
    Shader(const std::string& vertSrc, const std::string& fragSrc);

    static std::shared_ptr<Shader> CreateFromFiles(const std::filesystem::path& vertPath,
                                                   const std::filesystem::path& fragPath);

    static Shader fromFiles(const std::filesystem::path& vertPath,
                            const std::filesystem::path& fragPath) {
        return Shader(readFileToString(vertPath), readFileToString(fragPath));
    }

    ~Shader();

    Shader(const Shader&)            = delete;
    Shader& operator=(const Shader&) = delete;

    void bind() const;
    void unbind() const;

    // Minimal uniform helper (float)
    void setFloat(const char* name, float value) const;
    void setInt(const char* name, int value) const;
    void setVec2(const char* name, const glm::vec2& value) const;
    void setVec3(const char* name, const Vector3& value) const;
    void setVec3Array(const char* name, const Vector3* values, int count) const;
    void setVec4(const char* name, const Vector4& value) const;
    void setVec4Array(const char* name, const Vector4* values, int count) const;
    void setMat4(const char* name, const Matrix4& value) const;
    
    // Location-based uniform setting (avoids repeated glGetUniformLocation calls)
    void setMat4ByLocation(int location, const Matrix4& value) const;
    
    // Get cached uniform location (caches result for subsequent calls)
    int getUniformLocation(const char* name) const;

    unsigned int getID() const {
        return program_;
    }

    // The same program compiled again with `#define <name> 1` after its #version line, made the
    // first time it is asked for and kept. A feature too heavy to carry in every draw of a shader
    // (its registers slow every pixel, used or not) goes in a variant instead. Null when it does
    // not compile.
    std::shared_ptr<Shader> Variant(const std::string& define) const;
    unsigned int release() {
        unsigned int id = program_;
        program_        = 0;
        return id;
    }

   private:
    unsigned int program_ = 0;
    std::string  vertSrc_, fragSrc_;  // (kept for its variants)
    mutable std::unordered_map<std::string, std::shared_ptr<Shader>> variants_;
    
    // Cached uniform locations to avoid repeated glGetUniformLocation calls
    mutable std::unordered_map<std::string, int> uniformLocationCache_;
    // The same names by address (most are string literals: no string built, no text hashed).
    struct LocationAt {
        std::string name;
        int         location;
    };
    mutable std::unordered_map<const char*, LocationAt> uniformLocationByAddress_;

    static unsigned int compileStage(unsigned int type, const char* src);
    static void         checkCompile(unsigned int id, bool isProgram);
    int                 uniformLocation(const char* name) const;
};

}  // namespace se
