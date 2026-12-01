#pragma once

namespace se {

class SceneRenderer;

// One on/off switch per renderer feature the developer console exposes.
struct RenderFeatureToggle {
    bool enabled = true;
};

struct RenderSettingsState {
    bool shadowingEnabled         = true;
    bool postProcessingEnabled    = true;
    bool frontFaceWindingInverted = false;
    bool frustumCullingEnabled    = true;

    int antiAliasing = 1;  // 0 none, 1 FXAA
    int hdrQuality   = 2;  // kept for the console; the OpenGL renderer has one HDR path

    RenderFeatureToggle aoOptions;
    RenderFeatureToggle ssrOptions;
    RenderFeatureToggle bloomOptions;
    RenderFeatureToggle fogOptions{false};
    RenderFeatureToggle vignetteOptions{false};
};

/**
 * Runtime render switches for the developer console, applied to the OpenGL SceneRenderer.
 *
 * Apply() only touches what changed since the last Sync/Apply, so a console toggle never
 * overwrites the settings a game gave the renderer for everything else.
 */
class RenderSettingsSystem {
   public:
    RenderSettingsSystem() = default;

    void Init(SceneRenderer* renderer);
    void Shutdown();

    bool IsInitialized() const {
        return initialized_;
    }

    RenderSettingsState& GetMutableSettings() {
        return settings_;
    }

    const RenderSettingsState& GetSettings() const {
        return settings_;
    }

    // Reads the renderer's current state into the settings.
    void SyncFromRenderer();

    void MarkDirty() {
        dirty_ = true;
    }

    bool IsDirty() const {
        return dirty_;
    }

    void Apply();

   private:
    SceneRenderer*      renderer_    = nullptr;
    RenderSettingsState settings_{};
    RenderSettingsState applied_{};
    float               fogDensity_        = 0.0f;  // restored when fog is switched back on
    float               vignetteIntensity_ = 0.0f;  // restored when the vignette is switched back on
    bool                initialized_       = false;
    bool                dirty_             = false;
};

}  // namespace se
