#pragma once
/**
 * PictureMeter - What a colourist's scopes say of the picture: a histogram, and the exposure as measured and applied.
 *
 * Off by default, and off it costs nothing. The last pass of the chain; it reads the picture at one of two points:
 *   Light    the scene's light before the colour grading and the tone curve, in stops about middle grey (0.18) as the
 *            exposure in force places it. What a chart's published values are compared with.
 *   Picture  what is shown, after everything, in the display's codes from 0 to 255.
 */
#include <glm.hpp>
#include <memory>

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

    // The chain's own calls: the light as it enters the grading, and the exposure it will be given.
    void MeasureLight(GLuint light);
    void SetExposure(const TonemappingPass::Applied& tone, float grading);

    // The histogram as last counted (0: none yet), and its numbers, read back a few times a second.
    GLuint                      Histogram() const { return drawing_; }
    static constexpr glm::ivec2 kHistogramSize{512, 180};
    const Reading&              Last() const { return reading_; }
    void                        ReadNow();  // waits for the GPU

   private:
    bool Ready();
    void Count(GLuint texture, bool light);
    void Draw();
    void DrawQuad() const;

    std::shared_ptr<ComputeShader> count_;
    std::shared_ptr<Shader>        histogram_, copy_;
    GLuint                         quad_ = 0, corners_ = 0;
    GLuint                         bins_ = 0, summary_ = 0;
    GLuint                         drawing_ = 0, drawingFbo_ = 0;
    Source                         source_ = Source::Light;
    TonemappingPass::Applied       tone_;
    float                          grading_  = 1.0f;
    double                         nextRead_ = 0.0;  // s
    Reading                        reading_;
    bool                           failed_ = false;
};

}  // namespace se
