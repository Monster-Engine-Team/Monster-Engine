# Vulkan port

Branch `feature/vulkan` (engine worktree `C:\dev\jogos\Monster-Engine-vulkan`; the game builds
against it from its own worktree `C:\dev\gta-vulkan`, build dir `C:\dev\_build\gta-vulkan`).

## Starting point (2026-12-07)

- 2266 direct `gl*` calls in 54 files of `engine/src`, 106 distinct GL functions. 496 of them in
  `Renderer/SceneRenderer.cpp`. `IRenderBackend` exists but no pass uses it.
- 55 top-level GLSL programs in `assets/shaders` (+ 23 includes) and about 40 more embedded in C++.
  All 55 compile to Vulkan SPIR-V unchanged with glslang's relaxed Vulkan rules (`-R`), which put
  loose uniforms in a default uniform block.
- Machine: RTX 3070, NVIDIA driver 621.1, Vulkan 1.4, SDK 1.4.357 in `C:\VulkanSDK`.
  Available: shader objects, extended dynamic state 1-3, vertex input dynamic state, push
  descriptors (32 max), descriptor buffer, depth clip control, unified image layouts, memory
  budget, mesh shaders, ray query, cooperative vector (for neural texture compression).
- VMA 3.0.1 is already in the tree (`third_party/RmlUi/Backends/RmlUi_Vulkan/vk_mem_alloc.h`).

## Approach: the GL subset on Vulkan (vkgl)

Porting 2266 call sites to a new API first would have left the renderer half GL, half new for a
long time. Instead `engine/src/gfx/vkgl/` implements the GL functions the engine, the game and
ImGui call, on Vulkan 1.4. With `SE_GFX=vulkan`, `GraphicsContext::Init` creates the Vulkan device
and loads glad with vkgl's function table (`gladLoadGLLoader(vkgl::GetProc)`), so every `gl*` call
in the tree runs on Vulkan with no change at the call site. Without `SE_GFX` the engine opens a
GL 4.3 context as before.

- `VkGlDevice.cpp`: instance, device, swapchain, frames in flight, present, diagnostics switches.
- `VkGlResources.cpp`: textures, samplers, buffers, uploads, read-backs, copies, mipmaps.
- `VkGlProgram.cpp`: GLSL to SPIR-V (glslang), reflection, uniform locations.
- `VkGlDraw.cpp`: render scopes, state, descriptors, draws, dispatches, clears, queries.
- `VkGlEntry.cpp`: the `gl*` entry points and the name table. A GL function vkgl does not have
  resolves to a trap that logs its name once.

Next, with parity reached: explicit Vulkan for the hot paths (SPIR-V cache, bindless textures,
indirect draws, recording on several threads, async compute), measured one by one.

## How GL semantics map to Vulkan

- **Coordinates.** No viewport flip. Vulkan's NDC y = -1 lands on memory row 0, the same row GL
  puts it on, so every render target holds the same bytes in both APIs: sampling, `gl_FragCoord`,
  `glViewport`/scissor numbers and read-backs need no change. The default framebuffer is an
  offscreen texture blitted upside down into the swapchain image at present. Winding flips sign
  (Vulkan's area formula has a minus), so GL `CCW` is set as Vulkan `CLOCKWISE`. Depth uses
  `VK_EXT_depth_clip_control` with negative-one-to-one, so projection matrices stay as they are.
- **Double buffering.** The default framebuffer has a back and a front texture, swapped at present;
  `glReadBuffer(GL_FRONT)` reads the front one (the engine copies last frame's picture that way).
- **State.** Shader objects (`VK_EXT_shader_object`) and every piece of state dynamic (depth,
  blend, cull, front face, polygon mode, colour mask, vertex input, topology, viewport, scissor):
  no pipeline objects, so `glEnable`-style state maps one to one.
- **Shaders.** glslang with relaxed Vulkan rules, auto-mapped bindings and locations. Reflection
  keeps only globals a function body references: glslang leaves unused uniforms in the module with
  an auto binding that can equal a used one's (SSAO's unused `uNoiseTexture` shared binding 0 with
  `uDepthTexture` and took its unit). GL drops them; so does vkgl.
- **Uniforms.** A uniform location is `(leaf index << 12) | array element`. Each stage's default
  uniform block keeps a CPU copy; before a draw a changed block is copied into a per-frame ring
  buffer and bound with a dynamic offset.
- **Textures and units.** Bindings are shifted per kind so GL's separate namespaces survive
  (samplers 0-31 = texture units, images 32-47, UBOs 48-63, SSBOs 64+). A sampler uniform's unit
  comes from `glUniform1i`, as in GL. Sampler state stays per texture (GL style); `VkSampler`s are
  cached by their settings. A unit with nothing bound gets a dummy texture of the right type.
- **Descriptors.** One set layout per program; sets are cached by what is bound (per-frame pools),
  uniform and storage buffers ride on dynamic offsets.
- **Layouts and barriers.** Every image lives in `GENERAL`. A full memory barrier goes between
  render scopes, dispatches and transfers; none between draws of one scope.
- **Render scopes.** Dynamic rendering, begun lazily at the first draw or clear after a
  framebuffer bind, ended by a bind change, a dispatch or a transfer; the next scope loads.
- **Buffers.** A buffer updated after creation is renamed: each update takes a fresh slice of a
  per-frame ring (draws already recorded keep the old slice), so `glBufferData` per frame works.
  Static buffers are device-local, filled through staging.
- **Read-backs and `glFinish`.** Submit what is recorded, wait, read, go on with a new command
  buffer.
- **Frames in flight:** 2.
- **ImGui** draws through its GL backend, built with `IMGUI_IMPL_OPENGL_LOADER_CUSTOM` and glad
  force-included (1.92 ignores the GLAD loader define and loads GL itself). Its extra OS windows
  (viewports) are off in Vulkan mode.

## Build

The SDK's glslang and SPIRV-Tools libraries need MSVC 14.44's STL (`__std_search_1` and other
`__std_*` symbols). Visual Studio's v143 default may be pinned to an older toolset, so configure
the Vulkan build folder with `-T v143,version=14.44` (game: `scripts\build.ps1 -Toolset 14.44`).

## Switches

- `SE_GFX=vulkan`: run on Vulkan.
- `SE_VK_VALIDATION=1`: validation layer; its messages are logged as `[vk] ...` warnings.
- `SE_VK_TRACE=<frame>` or `SE_VK_TRACE=read`: print every scope, draw, dispatch, clear and copy
  of one frame as `## vk ...` lines (`read`: the frame after the first `GL_FRONT` read, i.e. the
  first gameplay frame). Program ids are stable across runs.
- `SE_VK_SKIP=<program id>`: skip that program's draws and dispatches, to bisect a wrong picture.
- `SE_VK_PROFILE=1`: every GL call timed by name, and each draw part by part; printed at exit as
  `## vk call ...` and `## vk draw ...` (the timers add about 6 ms to a frame). Every run prints
  `## vk frame` (GPU time of a frame, CPU wait for the GPU) and `## vk shaders` at exit.

## Checks

- `scripts/gfx_parity.ps1` (game): gallery capture, per-stage pixel differences against a
  reference capture. Two GL captures of the same build give the noise floor (worst stage mean
  5.37, all in moving stages).
- 2026-12-07, Vulkan against GL: still stages 0.3 to 0.7 mean, moving stages inside the GL noise
  floor except where the animation phase differs (the crate walk, a step apart). No validation
  errors; two warnings left (a fragment input at location 5 no vertex stage writes, a `gNormal`
  write with no attachment 1).
- Frame time (test level, 22-25 s, no vsync, no validation): GL 21.2 ms; Vulkan 19.4 ms at first,
  14.2 ms (70 fps) once a draw sets only the dynamic state that changed, samplers and views are
  kept on the texture and identical descriptor and vertex binds are skipped. The GPU part of a
  Vulkan frame is about 3.5 ms and the CPU never waits for it: the frame is CPU-bound. (GL's pass
  timers read higher because a GL pass includes the GPU waiting for the driver to feed it.)
- Per draw after that work (`SE_VK_PROFILE=1`): descriptors 0.47 us, vertex input 0.68 us, state
  0.08 us; about 2300 draws and 66 000 `glUniform*` calls a frame.
- SPIR-V cache: glslang's output is kept in the engine's DiskCache (kinds `vkspirv`, `vkglsl`). Cold,
  glslang takes about 460 ms for the 49 programs of a run; warm, 0. The driver's
  `vkCreateShadersEXT` stays at about 150 ms. A run prints `## vk shaders: ...` at exit. (The 5 s first
  frame seen before was `MeshLod::Build` with a cold cache, not shaders.)
- `scripts\gfx_parity.ps1 -Check` (game): GL and Vulkan on the still stages, exit 1 past mean 2.
