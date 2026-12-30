---
name: render-fault
description: How to find the cause of a wrong picture - reproduce it at a fixed frame, find the first pass that is wrong with debug views and a GPU capture, prove the cause in a small scene, leave a check behind. Use it for flicker, ghosting, noise, blotches, light leaks, missing shadows or objects, black or blown out pixels, seams, popping levels of detail, or any "it looks wrong" in the engine or in a game made with it, in any language. Not for frame time (frame-cost); for light that is plausible but may be too dark, bright or tinted, use light-truth.
---

# Render fault

Do not guess with switches. Find the first pass whose output is wrong; the cause is there or in what it reads.

## 1. Hold it still

- Get the fault at a frame that repeats: `MyGame.exe --frames 200 --shot 180:fault.png | Out-Host` (`docs/Editor.md`). `--key` and
  `--click` walk there.
- A fault that needs motion (ghosting, popping, flicker) needs pictures of several frames of the moving camera or object. A still picture
  hides it. Several `--shot` options fit in one run.
- Say what should be there instead, and what must not change when it is fixed.
- Is it new? Build the last good commit in a worktree of its own and take the same frame. `git bisect` when it is.

## 2. Narrow it down

Cheapest first; stop as soon as one answers.

1. **Debug views.** The editor's *Debug* menu, or `debug_view <id>` in its console, shows the inner pictures: normals, sun alone, voxels, GI
   before and after its history, clusters, levels of detail. Each has a legend. Work from the final picture backwards.
2. **The backend.** The `vulkan-check` skill, when it is one GPU alone or the log has errors.
3. **One capture.** It gives each pass's time, what it read and what it wrote, all of the same faulty frame:

```powershell
python tools/gpu_capture/gpu_capture.py take --frame 180 --out fault -- MyGame.exe --frames 200
python tools/gpu_capture/gpu_capture.py passes fault_frame180.rdc
python tools/gpu_capture/gpu_capture.py images fault_frame180.rdc --events 630,638 --into fault
```

`images` prints the lowest and highest value of each image: a value that is not a number or far out of range is seen there first.
Delete captures once read; one can take 1 GB.

An `SE_*` switch (`docs/EnvironmentVariables.md`) is for testing a prediction: write down what the picture will do if the cause is what you
think, then run. If it does something else, the cause is another one.

## 3. Prove the cause

Build the smallest scene that has the fault: one light, one wall, an answer that can be worked out by hand. A game's level is not
where a fault is proved: its textures, bake and lamps hide the cause. When the small scene does not show it, what was left out is
part of the cause.

State the cause as a mechanism ("the level of detail is chosen by the distance to the near plane, which is 0 behind the camera"), not as a
place ("something in the shadows").

## 4. Fix and keep it fixed

- Fix the cause. No clamp, blur or bias over the symptom, and no value tuned for one level.
- Leave a check that fails without the fix. Run it with the fix taken out: a check that still passes tests nothing.
- `apps/*_check` are the pattern: a scene with a known answer and exit code 1 when it is off.
- Anything that keeps a history gets a check with a moving camera.
- Compare the rest: `python tools/picture_diff.py before after --noise before_again` on views that had no fault.
- Look at the frame cost once more; a fix can be dear.

## Known traps

- The run folder has a copy of the shaders from build time. After editing one, build or copy it, or the old one runs.
- The GI's and TAA's histories take time to settle. A picture taken too early shows a fault that is not one.
- The GI differs a little from run to run. Depth, normals and shadows do not.
- Settled and wrong is another fault than right and slow. Take the same view early and late before blaming a pass.
