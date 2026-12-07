#include <engine/Shader.h>

#include <engine/ShaderPreprocessor.h>
#include <engine/core/LoadProfile.h>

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
        throw;  // rethrow original exception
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

void Shader::setMat4ByLocation(int location, const Matrix4& value) const {
    if (location >= 0) glUniformMatrix4fv(location, 1, GL_FALSE, glm::value_ptr(value));
}

int Shader::getUniformLocation(const char* name) const {
    if (!program_ || !name) return -1;
    // By address first, checked against the text: a temporary string can come back at the same
    // address holding another name.
    auto at = uniformLocationByAddress_.find(name);
    if (at != uniformLocationByAddress_.end() && at->second.name == name) return at->second.location;

    int  loc = -1;
    auto it  = uniformLocationCache_.find(name);
    if (it != uniformLocationCache_.end()) {
        loc = it->second;
    } else {
        loc = glGetUniformLocation(program_, name);
        uniformLocationCache_[name] = loc;
    }
    if (uniformLocationByAddress_.size() > 4096) uniformLocationByAddress_.clear();  // names built at run time
    uniformLocationByAddress_.insert_or_assign(name, LocationAt{name, loc});
    return loc;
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
    auto withDefine = [&](const std::string& src) -> std::string {
        const std::string line = "#define " + define + " 1\n";
        const size_t      v    = src.find("#version");
        if (v == std::string::npos) return line + src;
        const size_t eol = src.find('\n', v);
        return eol == std::string::npos ? src + "\n" + line : src.substr(0, eol + 1) + line + src.substr(eol + 1);
    };
    std::shared_ptr<Shader> made;
    try {
        made = std::make_shared<Shader>(withDefine(vertSrc_), withDefine(fragSrc_));
        if (made->getID() == 0) made.reset();
    } catch (const std::exception& e) {
        std::cerr << "Shader variant " << define << ": " << e.what() << '\n';
        made.reset();
    }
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

    // Create and return shared_ptr
    return std::make_shared<Shader>(vertexSource, fragmentSource);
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
