# Post-process

After the scene is lit, a chain of full-screen passes runs on the HDR picture:

```
Atmosphere > Volumetric > Cloud > Underwater > DepthOfField > MotionBlur > Bloom > ColorGrading > Tonemapping > FXAA > ScreenBlur
```

Passes before Tonemapping see HDR light. FXAA and anything after it see the final LDR picture.

## Turn effects on

```cpp
renderer.SetExposure(1.2f);
renderer.SetDepthOfField(4.0f, 1.5f, 0.012f);   // focus at 4 m, sharp 1.5 m either side, blur up to 1.2% of height
renderer.SetMotionBlur(0.5f, 1.0f);             // shutter open half the frame, only at the edges
```

Bloom, color grading, vignette and AA are in the render settings. From the [Console](../core/Console.md):

```
r_bloom 0
r_aa 1
r_vignette 1
r_postprocess 0      // whole chain off
```

Atmosphere, volumetric and clouds: see [Sky and air](Sky.md).

## Blur the picture under a menu

```cpp
auto* blur = renderer.GetPostProcessPipeline()->GetPass<ScreenBlurPass>();
blur->SetSigma(1.0f / 120.0f);   // deviation as a fraction of the width: 16 px at 1920
blur->SetEnabled(menuOpen);      // off by default, and free while off
```

It works at a quarter of the size (down, a Gaussian each way, up). UI drawn after the scene stays sharp.

## Measure the picture

`PictureMeter` draws a histogram, a waveform, a vectorscope and a map of false colour, and says what the exposure is.
It is off by default. It reads the scene's light before the colour
grading and the tone curve, in stops about middle grey, or the final picture, in display codes.

```cpp
auto* meter = renderer.GetPostProcessPipeline()->GetPass<se::PictureMeter>();
meter->SetEnabled(true);
meter->SetSource(se::PictureMeter::Source::Light);
meter->Shows().waveform = true;     // only what is shown is counted
meter->RenderUI();                  // the scopes, inside an ImGui window of yours
float ev = std::log2(meter->Last().exposure);
meter->Patches().Set(quads);        // the mean colour of some quads on the screen, at both points
```

## Write your own pass

1. Fragment shader, read `uSceneTexture`, write `FragColor`:

```glsl
// assets/shaders/postprocess/grey.frag
#version 430 core
in vec2 vTexCoord;
out vec4 FragColor;
uniform sampler2D uSceneTexture;
uniform float uAmount;

void main() {
    vec3 c = texture(uSceneTexture, vTexCoord).rgb;
    float grey = dot(c, vec3(0.2126, 0.7152, 0.0722));
    FragColor = vec4(mix(c, vec3(grey), uAmount), 1.0);
}
```

2. Pass class:

```cpp
#include "engine/renderer/PostProcessPass.h"
#include "engine/Shader.h"

class GreyPass : public se::PostProcessPass {
public:
    void Init(uint32_t, uint32_t) override {
        shader_ = se::Shader::CreateFromFiles("assets/shaders/postprocess/fullscreen_quad.vert",
                                              "assets/shaders/postprocess/grey.frag");
        const float quad[] = {-1, 1, 0, 1,  -1, -1, 0, 0,  1, -1, 1, 0,
                              -1, 1, 0, 1,   1, -1, 1, 0,  1,  1, 1, 1};
        glGenVertexArrays(1, &vao_);
        glGenBuffers(1, &vbo_);
        glBindVertexArray(vao_);
        glBindBuffer(GL_ARRAY_BUFFER, vbo_);
        glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, (void*)0);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, (void*)8);
        glBindVertexArray(0);
    }
    void Shutdown() override { glDeleteBuffers(1, &vbo_); glDeleteVertexArrays(1, &vao_); }
    void Resize(uint32_t, uint32_t) override {}
    const char* GetName() const override { return "Grey"; }

    void Execute(GLuint input, GLuint outputFBO) override {
        glBindFramebuffer(GL_FRAMEBUFFER, outputFBO);
        glDisable(GL_DEPTH_TEST);
        shader_->bind();
        shader_->setInt("uSceneTexture", 0);
        shader_->setFloat("uAmount", amount);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, input);
        glBindVertexArray(vao_);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        glBindVertexArray(0);
        glEnable(GL_DEPTH_TEST);
    }

    float amount = 1.0f;

private:
    std::shared_ptr<se::Shader> shader_;
    GLuint vao_ = 0, vbo_ = 0;
};
```

3. Add it once, after the renderer is up (in `OnAttach`):

```cpp
auto* grey = renderer.GetPostProcessPipeline()->AddPass<GreyPass>();
grey->amount = 0.5f;
grey->SetEnabled(false);   // toggle any time
```

`AddPass` appends after ScreenBlur, so the pass works on the LDR picture. Get it later with `GetPass<GreyPass>()`.

The pipeline sets the viewport. A pass that draws at another size in `Execute` puts it back before its last draw. GL calls also work on the Vulkan backend: it translates them (see [Backends](Backends.md)).

Headers: `engine/renderer/PostProcessPass.h`, `engine/renderer/PostProcessPipeline.h`.
