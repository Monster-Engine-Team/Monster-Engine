# Graphics backends

The renderer is written against OpenGL 4.3. It runs on two backends:

| Backend | When |
|---------|------|
| **Vulkan** (vkgl, default) | GPU has Vulkan 1.4 with shader objects, dynamic rendering, synchronization2 and depth clip control. |
| **OpenGL 4.3** | `SE_GFX=gl`, or no GPU passes the Vulkan check, or no Vulkan driver at all. |

```powershell
$env:SE_GFX = "gl"     # force OpenGL
Remove-Item env:SE_GFX # back to Vulkan
```

## How vkgl works

vkgl implements the GL functions the engine, ImGui and your game call, on top of Vulkan. At start it loads glad with its own function table, so every `gl*` call in the code runs on Vulkan. No call site changes.

So: write GL code (a post pass, a debug draw) and it works on both backends.

Mapping, short:

- GL state (`glEnable`, blend, cull, depth) maps to Vulkan dynamic state through shader objects: no pipeline objects.
- GLSL compiles to SPIR-V at load (glslang). Uniforms work as in GL.
- Render targets hold the same bytes as on GL: no Y flip in your shaders, no matrix change.
- Buffers updated every frame use a per-frame ring. Buffers nobody writes for 3 frames move to GPU memory.
- 2 frames in flight.
- An ImGui panel dragged out of the window is drawn in a texture and shown with `vkgl::PresentTexture`: each such window has a swapchain of its own.

A GL function vkgl does not implement logs its name once. Add it in `engine/src/gfx/vkgl/VkGlEntry.cpp`.

## Textures on OpenGL

OpenGL promises a shader 32 textures here, and the scene's shaders read up to 42. Some drivers link them anyway. Where one refuses, the shader is built again with `SE_FEW_TEXTURES`: no local GI, no screen reflections and no light through glass. The log has a warning. A new texture in `model.frag` or its includes goes inside `#ifndef SE_FEW_TEXTURES` if the picture can do without it.

## Build needs

- Vulkan SDK, with `VULKAN_SDK` set.
- MSVC toolset 14.44 (the SDK's glslang libraries need its STL): `cmake ... -T v143,version=14.44`.
- `vulkan-1.dll` is delay-loaded, so the exe still starts on a PC without Vulkan (on GL).

## Debug switches

| Variable | Effect |
|----------|--------|
| `SE_VK_VALIDATION=1` | Vulkan validation layers. |
| `SE_VK_PROFILE=1` | GPU time per draw section. |
| `SE_VK_TRACE=<frame>` | Print every command of that frame. `read`: the frame after the first screen read-back. |
| `SE_VK_SKIP=<program id>` | Skip draws with that shader program. |

At exit, vkgl logs average GPU and wait time per frame.

Source: `engine/src/gfx/vkgl/`.
