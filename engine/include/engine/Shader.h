#pragma once
#include <engine/utils/FilesHandler.h>

#include <glm.hpp>
#include <string_view>
#include <unordered_map>
#include <vector>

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
    void setMat4Array(const char* name, const Matrix4* values, int count) const;  // (name: the array's, without [0])
    
    // Location-based uniform setting (avoids repeated glGetUniformLocation calls)
    void setMat4ByLocation(int location, const Matrix4& value) const;
    
    // Get cached uniform location (caches result for subsequent calls)
    int getUniformLocation(const char* name) const;

    unsigned int getID() const {
        return program_;
    }
    // A name for the program in tools and logs (glObjectLabel); its variants take it with their define.
    void               SetLabel(const std::string& label);
    const std::string& Label() const { return label_; }

    // The pass (SceneRenderer's stamp) whose uniforms common to every draw this program holds: they
    // are set at its first draw of a pass, not again at every draw.
    uint64_t PassStamp() const { return passStamp_; }
    void     SetPassStamp(uint64_t stamp) const { passStamp_ = stamp; }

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
    mutable uint64_t passStamp_ = 0;
    std::string  vertSrc_, fragSrc_;  // (kept for its variants)
    std::string  label_;
    mutable std::unordered_map<std::string, std::shared_ptr<Shader>> variants_;
    
    // Cached uniform locations to avoid repeated glGetUniformLocation calls (looked up by the
    // caller's text: no string built for it).
    struct NameHash {
        using is_transparent = void;
        size_t operator()(std::string_view s) const noexcept { return std::hash<std::string_view>{}(s); }
    };
    mutable std::unordered_map<std::string, int, NameHash, std::equal_to<>> uniformLocationCache_;
    // The same names by address, in an open table (most are string literals: only the address is
    // hashed). Each entry points at the cache's own copy of the text, to check it against.
    struct LocationAt {
        const char* address  = nullptr;
        const char* name     = nullptr;
        int         location = -1;
    };
    mutable std::vector<LocationAt> uniformLocationByAddress_;
    mutable size_t                  uniformAddressesUsed_ = 0;

    static unsigned int compileStage(unsigned int type, const char* src);
    static void         checkCompile(unsigned int id, bool isProgram);
    int                 uniformLocation(const char* name) const;
};

}  // namespace se
