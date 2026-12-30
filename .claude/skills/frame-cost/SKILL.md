---
name: frame-cost
description: How to find what a frame costs and make it cheaper with proof - ask whether the work is needed, record with the frame log, change one thing, compare. Use it for anything about FPS, frame time, stutter, hitches, GPU or CPU cost, loading time or video memory in the engine or in a game made with it, before any optimization is written, and when someone says in any language that something is slow, heavy or stutters. Not for a wrong picture (render-fault).
---

# Frame cost

Measure, then change. `docs/FrameLog.md` has the tool; this page has the order of the work.

## 1. Is the work needed?

Before making a pass cheaper, find out how much of its result is used: the share of pixels, blocks, tiles or lamps that are read. Little
used: skip it or keep it to where it counts, with a check for what brings it back (a door opens, the sun moves). Sun shadows in a
level that is mostly indoors are the usual example. Say that share when you propose the change.

Name the limit too: processor, GPU, memory, disk, or a wait. A cheaper shader does nothing for a frame that waits for the CPU.

## 2. Record

```powershell
$env:SE_FRAME_LOG = "before.sefl"; MyGame.exe --frames 600 | Out-Host; Remove-Item env:SE_FRAME_LOG
python tools/frame_log.py show before.sefl      # where the time goes
python tools/frame_log.py slow before.sefl      # why the long frames were long
python tools/frame_log.py passes before.sefl    # each GPU pass: time, draws, triangles, uploads
python tools/frame_log.py memory before.sefl    # who holds the memory
```

A built game takes `--frames` (`docs/Editor.md`): the same frames each time. A program without it has to stand at the same place, with
the same size of window, for the same time.

For one pass in detail, `SE_FRAME_DETAIL=1`, or a capture: `python tools/gpu_capture/gpu_capture.py --help`.

What makes a number wrong:

- Another program on the GPU: another game, an editor, a build. Run timings alone, one at a time.
- The first run after a build or in a new scene, which writes caches. Throw it away.
- `SE_FRAME_DETAIL`, `SE_OVERDRAW`, `SE_VK_VALIDATION`, a debug view or a picture being saved. Compare such runs with their like only.
- VSync, or a frame limit.
- One view. Measure the place that is slow and one that is not, and stand still and move: caches hide what moving costs.
- Memory pressure. When a run is several times slower with the same work, look at `memory` before the passes.

## 3. Change one thing

- Put it behind an `SE_*` switch while it is being judged, so that one program gives both numbers.
- Work out the most it could save before writing it. Under the noise: do not write it.
- The picture stays the same. Prove it: `python tools/picture_diff.py before.png after.png --noise before_again.png`.
- Lower quality is not an optimization. If it is the only way, say so and let the owner choose.

## 4. Compare

```powershell
python tools/frame_log.py add before.sefl --view <place> --tag before      # prints the run's number
python tools/frame_log.py add after.sefl  --view <place> --tag after
python tools/frame_log.py compare <before> <after>                         # exit code 1: slower
```

- Two runs of the same build first: their difference is the noise. A gain smaller than that is no gain.
- Report the whole frame in ms before and after, then the pass. A pass that got faster in a frame that did not is not a result.
- What gained nothing comes out again, switch and all. Write down that it was tried, with the number.

At each step ask whether the last number moved what the owner asked for. If not, stop what is running and change course.

## Runs that hang

Every run and every wait has a time limit and ends with a message. Do not queue a build behind a GPU run.
