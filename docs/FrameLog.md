# Frame log

What each frame's time was spent on, frame by frame: the CPU parts of every thread that has some, the waits between them, and the GPU's
passes. Off, a part costs one read of a flag.

```
SE_FRAME_LOG=run.sefl  <game>
python tools/frame_log.py show run.sefl
python tools/frame_log.py slow run.sefl
```

`python tools/frame_log.py --help` lists the commands. `add` puts a run into a history (SQLite, the file `SE_PERF_HISTORY` names) with the
commits its build folder was made from, and drops the oldest raw logs past 300 MB (their numbers stay); `compare` says what changed between two runs and exits with 1 when the second is slower. `--json`
gives any answer as data.

In code:

- `SE_FRAME_SCOPE("Name")` or `SE_PROFILE_SCOPE("Name")`: a part, to the end of the block. The name is a literal.
- `SceneRenderer::GiMarks().Mark("name")`: what the GPU did since the mark before.
- `FrameLog::Get().Count("name", value)`: a number of this frame. `"timing starts"`: the frames before it are not measured.
- `FrameLog::Get().Start({.file = ..., .slowOnly = true})`: only the slow frames and those around them,
  16 MB at most.

A GPU pass comes four frames late and a slow GPU frame is felt by a later CPU one. `slow` follows that: from the frame that was long, to the
GPU frame it waited for, to that frame's passes.
