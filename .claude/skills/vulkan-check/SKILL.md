---
name: vulkan-check
description: How to check that a change draws right on Vulkan, the engine's main backend, and how to find a fault in it - validation layers, run to run noise, no 24-bit depth, capture. Use it after changes in engine/src/gfx/vkgl, to shaders, buffers, textures, bindings or barriers, when the picture is wrong on one GPU or vendor only, when the device is lost, and when the log has [vkgl] errors or validation messages, in any language. Not for speed (frame-cost).
---

# Vulkan check

Vulkan is the backend that counts. The engine's code calls OpenGL functions, and vkgl carries them out on Vulkan
(`docs/renderer/Backends.md`). OpenGL itself (`SE_GFX=gl`) is a fallback: do not spend time on faults that only it has, unless asked.

```powershell
python tools/vulkan_check.py --out check -- MyGame.exe --frames 120 --shot {shot}
```

It runs the program twice as it is, once without 24-bit depth (as on AMD cards) and once with the validation layers. Exit code 1: a
difference past the limit, a mean of 2 of 255, or an error in a log; 2: a run failed. `--before <folder>` compares with an earlier check, its
picture and its errors: make one before the change, and only what is new counts.

## Which scene

A still, simple view is not enough: one passed while every storage buffer in a graphics shader read slot 0. Cover what binds the most,
a view for each:

- cluster geometry, skinned models, instances;
- lamps with shadows, sun shadows, GI, fog;
- water, decals, particles, glass;
- user interface over the scene; a window that is resized; a camera that jumps far.

Whatever changed gets a view that fails without it. Turn it off and see that the check notices.

## Finding the fault

1. Read the log for `[vkgl]`. A function or a binding that is missing is named once.
2. `SE_VK_VALIDATION=1`. Fix the first message; the rest often follow from it.
3. Differs from run to run: a race, or memory that was never written. Fix that before comparing anything.
4. `SE_VK_OVERLAP=0`. Right with it: two compute passes that depend on each other run at the same time.
5. Wrong only without 24-bit depth: a depth format taken for granted.
6. `SE_VK_TRACE=<frame>` prints that frame's commands; `SE_VK_SKIP=<program id>` leaves one shader's draws out.
7. A capture shows what is really bound: `python tools/gpu_capture/gpu_capture.py --help`.

Bindings, layouts, barriers and buffers written while in use are the usual causes. When all of that is right, the fault is the shader's
or the renderer's: the `render-fault` skill. `--gl` helps to tell the two apart: wrong the same on OpenGL is not vkgl's.

Device lost: find the last pass that ran, with the validation layers and by skipping programs. Look for a loop without an end, a dispatch or
draw count read from a buffer, and an index past the end.

A fix must not need the shader cache deleted by hand: a stale cache means that its version was not raised. `SE_CACHE=refresh` tells whether
that is it.

A small difference that stays is written down with its number and reason. The limit is not raised to hide it.
