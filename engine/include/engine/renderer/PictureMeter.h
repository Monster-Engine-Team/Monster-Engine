#pragma once
/**
 * PictureMeter - What a colourist's scopes say of the picture: a histogram, a waveform, a vectorscope, a map of false
 * colour, and the exposure as measured and applied.
 *
 * Off by default, and off it costs nothing. The last pass of the chain; it reads the picture at one of two points:
 *   Light    the scene's light before the colour grading and the tone curve, in stops about middle grey (0.18) as the
 *            exposure in force places it. What a chart's published values are compared with.
 *   Picture  what is shown, after everything, in the display's codes from 0 to 255.
 */
#include <glm.hpp>
#include <memory>

#include "engine/renderer/PatchReader.h"
#include "engine/renderer/PostProcessPass.h"
#include "engine/renderer/TonemappingPass.h"

namespace se {

class ComputeShader;
class Shader;

class PictureMeter : public PostProcessPass {
   public:
    enum class Source { Light, Picture };

    struct Reading {
        bool  valid = false;
        float under = 0.0f, over = 0.0f;               // shares of the pixels at the bottom and at the top of the scale
        float low = 0.0f, middle = 0.0f, high = 0.0f;  // 1 %, half and 99 % of the pixels are darker: stops, or codes
        float adapted  = 0.0f;                         // mean luminance the auto exposure is adapted to, after the grading; 0: it is off
        float gain     = 1.0f;                         // the auto exposure's part of `exposure`
        float exposure = 1.0f;                         // all that the light is multiplied by before the tone curve
        bool  atLeast = false, atMost = false;         // the gain is held at its lower or upper limit
    };

    // What is counted and drawn; the exposure is always read.
    struct Shown {
        bool histogram = true, waveform = false, vectorscope = false, falseColour = false;
    };
    // The waveform: each column of the picture against its scale. The vectorscope: Cb across and Cr up (Rec. 709) of the
    // display's codes, `zoom` times larger than the whole of what they can be.
    enum class Scope { Histogram, Waveform, Vectorscope, Count };

    static constexpr glm::vec2 kStops{-10.0f, 8.0f};  // the scale of the light: its first and last bin

    PictureMeter() { enabled_ = false; }

    void        Init(uint32_t width, uint32_t height) override;
    void        Shutdown() override;
    void        Resize(uint32_t width, uint32_t height) override;
    void        Execute(GLuint picture, GLuint outputFBO) override;
    void        RenderUI() override;  // the scopes, for a window of the caller's
    const char* GetName() const override { return "Picture meter"; }

    void   SetSource(Source source) { source_ = source; }
    Source GetSource() const { return source_; }
    Shown& Shows() { return shown_; }
    void   SetVectorscopeZoom(float zoom) { zoom_ = zoom; }

    // The quads whose mean colours are read at both points, whichever the scopes are of.
    PatchReader&       Patches() { return patches_; }
    const PatchReader& Patches() const { return patches_; }

    // The chain's own calls: the light as it enters the grading, and the exposure it will be given.
    void MeasureLight(GLuint light);
    void SetExposure(const TonemappingPass::Applied& tone, float grading);

    // A scope as last drawn (0: none yet), and the numbers, some frames late: nothing waits for the GPU.
    GLuint                      Drawing(Scope scope) const { return drawings_[static_cast<size_t>(scope)].texture; }
    static constexpr glm::ivec2 kSizes[] = {{512, 160}, {512, 256}, {256, 256}};
    const Reading&              Last() const { return reading_; }
    void                        ReadNow();  // waits for the GPU: for a check of one picture

   private:
    struct Summary;
    struct Target {
        GLuint texture = 0, fbo = 0;
    };

    bool Ready();
    bool BuildShaders();
    void Count(GLuint texture, bool light);
    void DrawScope(Scope scope);
    void DrawScopes();
    void DrawFalseColour(GLuint picture, GLuint target, bool light);
    void DrawQuad() const;
    void DrawReadings() const;
    void DrawExposure() const;
    void ReadLate();
    void Keep(const Summary& summary);

    std::shared_ptr<ComputeShader> count_;
    std::shared_ptr<Shader>        scope_, copy_, falseColour_;
    GLuint                         quad_ = 0, corners_ = 0;
    GLuint                         bins_ = 0, summary_ = 0, scopes_ = 0;
    Target                         drawings_[static_cast<size_t>(Scope::Count)];
    Target                         map_;  // the light's false colour, kept until the picture is shown
    glm::uvec2                     mapSize_{0};
    PatchReader                    patches_;
    Source                         source_ = Source::Light;
    Shown                          shown_;
    float                          zoom_ = 1.0f;
    TonemappingPass::Applied       tone_;
    float                          grading_  = 1.0f;
    double                         nextRead_ = 0.0;  // s
    Reading                        reading_;
    LateReadback                   late_;
    Source                         asked_ = Source::Light;  // what the numbers under way are of
    bool                           failed_ = false;
};

}  // namespace se
