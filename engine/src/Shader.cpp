#include <engine/Shader.h>

#include <engine/Log.h>
#include <engine/ShaderPreprocessor.h>
#include <engine/core/LoadProfile.h>

#include <cstring>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

// GLAD must be included before any GL headers usage
#include <glad/glad.h>

#include <gtc/type_ptr.hpp>

namespace se {
// helper to produce a short textual stage name
static const char* stageName(unsigned int type) {
    switch (type) {
        case GL_VERTEX_SHADER:
            return "VERTEX";
        case GL_FRAGMENT_SHADER:
            return "FRAGMENT";
        case GL_GEOMETRY_SHADER:
            return "GEOMETRY";
        default:
            return "UNKNOWN";
    }
}

static std::string numberedSource(const char* src) {
    if (!src) return "<null>";
    std::istringstream iss(src);
    std::string        line;
    int                ln = 1;
    std::ostringstream out;
    while (std::getline(iss, line)) {
        out << ln << ": " << line << '\n';
        ++ln;
    }
    return out.str();
}

static std::string WithDefine(const std::string& src, const std::string& define) {
    const std::string line = "#define " + define + " 1\n";
    const size_t      v    = src.find("#version");
    if (v == std::string::npos) return line + src;
    const size_t eol = src.find('\n', v);
    return eol == std::string::npos ? src + "\n" + line : src.substr(0, eol + 1) + line + src.substr(eol + 1);
}

// The scene's shaders read more textures than the 32 a stage that OpenGL drivers promise. Where one
// refuses them, they are built again without what they can do without.
static const char* const kFewTextures = "SE_FEW_TEXTURES";

Shader::Shader(const std::string& vertSrc, const std::string& fragSrc) {
    if (vertSrc.empty()) throw std::invalid_argument("Vertex shader source is null");
    if (fragSrc.empty()) throw std::invalid_argument("Fragment shader source is null");
    vertSrc_ = vertSrc, fragSrc_ = fragSrc;
    SE_LOAD_SCOPE("shader: compile and link");

    unsigned int vs = 0;
    unsigned int fs = 0;
    program_        = 0;

    // compile stages first
    vs = compileStage(GL_VERTEX_SHADER, vertSrc.c_str());
    fs = compileStage(GL_FRAGMENT_SHADER, fragSrc.c_str());

    // create program and attach
    program_ = glCreateProgram();
    if (program_ == 0) {
        // cleanup compiled shaders
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        throw std::runtime_error("glCreateProgram returned 0");
    }

    glAttachShader(program_, vs);
    glAttachShader(program_, fs);

    glLinkProgram(program_);
    try {
        checkCompile(program_, /*isProgram=*/true);
    } catch (...) {
        // ensure shaders are deleted even on error
        glDetachShader(program_, vs);
        glDetachShader(program_, fs);
        glDeleteShader(vs);
        glDeleteShader(fs);
        // delete program also
        glDeleteProgram(program_);
        program_ = 0;
        if (fragSrc.find(std::string("#ifdef ") + kFewTextures) == std::string::npos || fragSrc.find(std::string("#define ") + kFewTextures) != std::string::npos)
            throw;  // rethrow original exception
        SE_LOG_WARN("A shader did not link, trying it with fewer textures (no local GI, screen reflections or shadows of glass)");
        Shader fewer(WithDefine(vertSrc, kFewTextures), WithDefine(fragSrc, kFewTextures));
        std::swap(program_, fewer.program_);
        vertSrc_ = fewer.vertSrc_, fragSrc_ = fewer.fragSrc_;  // (its variants too)
        return;
    }

    // On success, delete shader objects (they are no longer needed after linking)
    glDetachShader(program_, vs);
    glDetachShader(program_, fs);
    glDeleteShader(vs);
    glDeleteShader(fs);
}

Shader::~Shader() {
    if (program_) glDeleteProgram(program_);
}

void Shader::bind() const {
    if (program_) glUseProgram(program_);
}

void Shader::unbind() const {
    glUseProgram(0);
}

void Shader::setFloat(const char* name, float value) const {
    int loc = getUniformLocation(name);
    if (loc >= 0) glUniform1f(loc, value);
}

void Shader::setInt(const char* name, int value) const {
    int loc = getUniformLocation(name);
    if (loc >= 0) glUniform1i(loc, value);
}

void Shader::setVec2(const char* name, const glm::vec2& value) const {
    int loc = getUniformLocation(name);
    if (loc >= 0) glUniform2fv(loc, 1, glm::value_ptr(value));
}

void Shader::setVec3(const char* name, const Vector3& value) const {
    int loc = getUniformLocation(name);
    if (loc >= 0) glUniform3fv(loc, 1, glm::value_ptr(value));
}

void Shader::setVec3Array(const char* name, const Vector3* values, int count) const {
    int loc = getUniformLocation(name);
    if (loc >= 0) glUniform3fv(loc, count, glm::value_ptr(values[0]));
}

void Shader::setVec4(const char* name, const Vector4& value) const {
    int loc = getUniformLocation(name);
    if (loc >= 0) glUniform4fv(loc, 1, glm::value_ptr(value));
}

void Shader::setVec4Array(const char* name, const Vector4* values, int count) const {
    int loc = getUniformLocation(name);
    if (loc >= 0 && count > 0) glUniform4fv(loc, count, glm::value_ptr(values[0]));
}

void Shader::setMat4(const char* name, const Matrix4& value) const {
    int loc = getUniformLocation(name);
    if (loc >= 0) glUniformMatrix4fv(loc, 1, GL_FALSE, glm::value_ptr(value));
}

void Shader::setMat4Array(const char* name, const Matrix4* values, int count) const {
    int loc = getUniformLocation(name);
    if (loc >= 0 && count > 0) glUniformMatrix4fv(loc, count, GL_FALSE, glm::value_ptr(values[0]));
}

void Shader::setMat4ByLocation(int location, const Matrix4& value) const {
    if (location >= 0) glUniformMatrix4fv(location, 1, GL_FALSE, glm::value_ptr(value));
}

// Whether a name lies in the program image's read-only data: a string literal, whose text cannot
// change at its address (no check against the cached text needed). The PE headers read in place.
#if defined(_MSC_VER)
extern "C" const char __ImageBase;
static bool InReadOnlyImage(const char* name) {
    static const auto range = [] {
        const auto*    base = reinterpret_cast<const unsigned char*>(&__ImageBase);
        uint32_t       nt   = 0;
        std::memcpy(&nt, base + 0x3C, 4);  // e_lfanew
        uint16_t sections = 0, optional = 0;
        std::memcpy(&sections, base + nt + 6, 2);
        std::memcpy(&optional, base + nt + 20, 2);
        const unsigned char* at = base + nt + 24 + optional;  // the section headers, 40 bytes each
        for (uint16_t i = 0; i < sections; ++i, at += 40) {
            if (std::memcmp(at, ".rdata\0", 7) != 0) continue;
            uint32_t size = 0, offset = 0;
            std::memcpy(&size, at + 8, 4);
            std::memcpy(&offset, at + 12, 4);
            return std::pair<const char*, const char*>(reinterpret_cast<const char*>(base + offset), reinterpret_cast<const char*>(base + offset + size));
        }
        return std::pair<const char*, const char*>(nullptr, nullptr);
    }();
    return name >= range.first && name < range.second;
}
#else
static bool InReadOnlyImage(const char*) { return false; }
#endif

// Where an address starts its search in a table of `size` slots (a power of two).
static size_t AddressSlot(const char* name, size_t size) {
    return static_cast<size_t>((reinterpret_cast<uint64_t>(name) * 0x9E3779B97F4A7C15ull) >> 32) & (size - 1);
}

int Shader::getUniformLocation(const char* name) const {
    if (!program_ || !name) return -1;
    // By address first, checked against the text: a name built in a buffer can come back at the
    // same address holding another.
    std::vector<LocationAt>& table = uniformLocationByAddress_;
    if (table.empty()) table.resize(256);
    size_t i = AddressSlot(name, table.size());
    while (table[i].address && table[i].address != name) i = (i + 1) & (table.size() - 1);
    if (table[i].address == name && (InReadOnlyImage(name) || std::strcmp(table[i].name, name) == 0)) return table[i].location;

    auto it = uniformLocationCache_.find(std::string_view(name));
    if (it == uniformLocationCache_.end()) it = uniformLocationCache_.emplace(name, glGetUniformLocation(program_, name)).first;
    if (!table[i].address && ++uniformAddressesUsed_ * 2 > table.size()) {
        // Half full: twice the slots, the entries moved over; past 8192 none kept (names built at
        // run time, each at its own address).
        std::vector<LocationAt> old(table.size() < 8192 ? table.size() * 2 : 256);
        old.swap(table);
        uniformAddressesUsed_ = 0;
        if (old.size() < 8192)
            for (const LocationAt& o : old) {
                if (!o.address) continue;
                size_t k = AddressSlot(o.address, table.size());
                while (table[k].address) k = (k + 1) & (table.size() - 1);
                table[k] = o, ++uniformAddressesUsed_;
            }
        i = AddressSlot(name, table.size());
        while (table[i].address) i = (i + 1) & (table.size() - 1);
        ++uniformAddressesUsed_;
    }
    table[i] = {name, it->first.c_str(), it->second};
    return it->second;
}

unsigned int Shader::compileStage(unsigned int type, const char* src) {
    if (!src) throw std::invalid_argument("Shader source is null");

    unsigned int id = glCreateShader(type);
    if (!id) throw std::runtime_error(std::string("glCreateShader failed for ") + stageName(type));

    glShaderSource(id, 1, &src, nullptr);
    glCompileShader(id);

    try {
        checkCompile(id, /*isProgram=*/false);
    } catch (const std::exception& e) {
        // include source with line numbers to help debugging
        std::string msg = std::string(e.what()) + "\n---- Shader Source (" + stageName(type) +
                          ") ----\n" + numberedSource(src);
        // cleanup shader before rethrowing
        glDeleteShader(id);
        throw std::runtime_error(msg);
    }

    return id;
}

std::shared_ptr<Shader> Shader::Variant(const std::string& define) const {
    auto it = variants_.find(define);
    if (it != variants_.end()) return it->second;
    std::shared_ptr<Shader> made;
    try {
        made = std::make_shared<Shader>(WithDefine(vertSrc_, define), WithDefine(fragSrc_, define));
        if (made->getID() == 0) made.reset();
    } catch (const std::exception& e) {
        std::cerr << "Shader variant " << define << ": " << e.what() << '\n';
        made.reset();
    }
    if (made && !label_.empty()) made->SetLabel(label_ + " " + define);
    variants_[define] = made;  // (a failure too: not tried again every draw)
    return made;
}

std::shared_ptr<Shader> Shader::CreateFromFiles(const std::filesystem::path& vertPath,
                                                const std::filesystem::path& fragPath) {
    // Use ShaderPreprocessor to handle #include directives
    std::string vertexSource, fragmentSource;
    {
        SE_LOAD_SCOPE("shader: read and preprocess");
        vertexSource   = ShaderPreprocessor::ProcessFile(vertPath);
        fragmentSource = ShaderPreprocessor::ProcessFile(fragPath);
    }

    if (vertexSource.empty()) {
        throw std::runtime_error("Failed to load/process vertex shader: " + vertPath.string());
    }
    if (fragmentSource.empty()) {
        throw std::runtime_error("Failed to load/process fragment shader: " + fragPath.string());
    }

    auto made = std::make_shared<Shader>(vertexSource, fragmentSource);
    made->SetLabel(fragPath.filename().string());
    return made;
}

void Shader::SetLabel(const std::string& label) {
    label_ = label;
    if (program_) glObjectLabel(GL_PROGRAM, program_, -1, label.c_str());
}

void Shader::checkCompile(unsigned int id, bool isProgram) {
    GLint success = 0;
    if (isProgram) {
        glGetProgramiv(id, GL_LINK_STATUS, &success);
        if (!success) {
            GLint len = 0;
            glGetProgramiv(id, GL_INFO_LOG_LENGTH, &len);
            std::vector<char> log((len > 0) ? (len + 1) : 1);
            glGetProgramInfoLog(id, (GLsizei)log.size(), nullptr, log.data());
            throw std::runtime_error(std::string("Program link error:\n") + log.data());
        }
    } else {
        glGetShaderiv(id, GL_COMPILE_STATUS, &success);
        if (!success) {
            GLint len = 0;
            glGetShaderiv(id, GL_INFO_LOG_LENGTH, &len);
            std::vector<char> log((len > 0) ? (len + 1) : 1);
            glGetShaderInfoLog(id, (GLsizei)log.size(), nullptr, log.data());
            throw std::runtime_error(std::string("Shader compile error:\n") + log.data());
        }
    }
}

int Shader::uniformLocation(const char* name) const {
    if (!program_) return -1;
    return glGetUniformLocation(program_, name);
}
}  // namespace se
