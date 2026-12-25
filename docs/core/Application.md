# Application and layers

`se::Application` owns window, renderer, event bus, layer stack. One per process: `Application::Get()`.

## Spec

```cpp
se::ApplicationSpecification spec;
spec.Name           = "My Game";   // window title, also names the ImGui layout file
spec.WindowWidth    = 1600;
spec.WindowHeight   = 900;
spec.VSync          = true;
spec.StartMaximized = false;
spec.Fullscreen     = false;
spec.EnableImGui    = true;        // default: Debug builds only
spec.CloseOnEscape  = false;       // default: true
spec.DeveloperConsole = false;     // default: true, the ` key opens it
se::Application app(spec);
```

## Layers

A layer is one slice of the app: game, HUD, debug tools. Override what you need.

```cpp
class GameLayer : public se::Layer {
public:
    GameLayer() : Layer("Game") {}
    void OnAttach() override {}            // pushed: load things
    void OnDetach() override {}            // removed: free things
    void OnUpdate(float dt) override {}    // every frame, dt in seconds
    void OnRender() override {}            // every frame, after all updates
    void OnImGuiRender() override {}       // ImGui windows, with EnableImGui
};

app.PushLayer<GameLayer>();     // below overlays
app.PushOverlay<HudLayer>();    // always on top
app.Run();
```

Order: all `OnUpdate` bottom to top, then all `OnRender` bottom to top.

## Getting things

```cpp
auto& app      = se::Application::Get();
auto& window   = app.GetWindow();                          // GetWidth(), GetHeight()
auto& renderer = app.GetRenderer().GetSceneRenderer();     // see Renderer page
auto& bus      = app.GetEventBus();                        // see Events page
app.Close();                                               // quit after this frame
```

To ask before the window closes, in a tool with unsaved work:

```cpp
app.SetCloseGuard([this] {
    if (!unsaved_) return true;
    ask_ = true;           // show the question; its answer calls app.Close()
    return false;
});
```

## Time

```cpp
#include "engine/core/Time.h"

float dt   = se::Time::DeltaTime();        // scaled
float now  = se::Time::GetTime();          // seconds since start, scaled
se::Time::SetTimeScale(0.5f);              // slow motion; 0 = paused
uint64_t f = se::Time::FrameCount();
float real = se::Time::UnscaledDeltaTime();   // as the clock
```

`Time::FixedDeltaTime()` is 1/60 s (physics step). The time scale is that of the scene: physics, animation and `Component::Update` follow it, the game interface does not, so a pause menu still moves.

For a test, `spec.FixedTimestep = 1.0f / 60.0f` makes every frame that long, whatever the clock says, and `spec.Visible = false` hides the window.

## Threads

```cpp
#include "engine/core/ThreadPool.h"
#include "engine/core/Jobs.h"

se::ThreadPool pool;                                   // one thread per core
auto sum = pool.Submit([] { return 2 + 2; });          // std::future<int>
int four = sum.get();

pool.ParallelFor(0, items.size(), [&](size_t i) { Process(items[i]); });

se::LoadJobs().Submit([] { /* decode, build */ });    // engine's shared loading pool
```

A job on `LoadJobs()` must not wait for another job on it: the pool fills with waiters and stops.

## Disk cache

Work done once from a source file (decoded textures, mesh LODs, shader programs) goes to `cache/derived`, or `saved/cache` in an open [project](Project.md).
Key = hash of everything the result depends on. Change the source, get a new key.

```cpp
#include "engine/core/DiskCache.h"

uint64_t key = se::Hasher().Str(path).Pod(options).Value();
std::vector<uint8_t> bytes;
if (!se::DiskCache::Read("mydata", 1, key, bytes)) {
    bytes = Build(path, options);
    se::DiskCache::Write("mydata", 1, key, bytes.data(), bytes.size());
}
```

`SE_CACHE=0` off, `SE_CACHE=refresh` rebuild all, `SE_CACHE_DIR=<folder>` move it.

## Log

```cpp
#include "engine/Log.h"
SE_LOG_INFO("loaded {} meshes", count);   // Debug builds only
SE_LOG_WARN("missing {}", path);          // always
SE_LOG_ERROR("failed: {}", why);          // always
```

fmt-style `{}` placeholders (spdlog).

Headers: `engine/Application.h`, `engine/Layer.h`, `engine/core/*.h`.
