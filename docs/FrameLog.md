# Frame log

What each frame's time was spent on, frame by frame: the CPU parts of every thread that has some, the waits between them, and the GPU's
passes. Off, a part costs one read of a flag.

```
SE_FRAME_LOG=run.sefl  <game>
python tools/frame_log.py show run.sefl
python tools/frame_log.py slow run.sefl
```

In a running game or editor the console starts and stops one: `perf.log run.sefl`, `perf.log run.sefl detail` (as `SE_FRAME_DETAIL=1`), `perf.log off`.

`python tools/frame_log.py --help` lists the commands. `add` puts a run into a history (SQLite, the file `SE_PERF_HISTORY` names) with the
commits its build folder was made from, and drops the oldest raw logs past 300 MB (their numbers stay); `compare` says what changed between two runs and exits with 1 when the second is slower. `--json`
gives any answer as data.

`TIMES DO NOT COUNT` (`show`, `compare`, `check`): the game held more of the card's memory than the system gave it, as other programs had the rest.
What does not fit lies in the RAM and a few passes take many times as long: close those programs and run it again.

| Question | Command |
|----------|---------|
| Where does the time go? | `show` |
| Why was a frame long? | `slow`: what took more than usual, what was asked for more often, what happened in it, and the same of the GPU frame it waited for |
| What does a GPU pass do? | `passes`: its time, the time to record it, draws, dispatches, triangles, target, uploads |
| Who holds the memory? | `memory` |
| Did this change make it slower? | `compare`, `check` |
| What does it look like in time? | `timeline`, opened in ui.perfetto.dev |
| Anything else about the runs | `sql` |

What costs time is behind a switch, so that the plain log can stay on:

- `SE_FRAME_DETAIL=1`: every small part, what each part allocates, and what the GPU ran in each pass (primitives, pixels shaded, compute
  invocations). The render passes are broken at each mark for it: about 5 % slower. Compare such runs with each other alone.
- `SE_MEMORY_LOG=1`: which function holds the memory that went through `operator new`. Loading is several times slower.

In code:

- `SE_FRAME_SCOPE("Name")` or `SE_PROFILE_SCOPE("Name")`: a part, to the end of the block. The name is a literal.
- `SE_FRAME_PART("Name")`: one inside it, logged when it takes 0.1 ms or more. `SE_FRAME_PART_OF("Name", 7)`: the seventh of many.
- `SE_FRAME_JOB("Name")`: first in a job of `std::async` or a thread made for it. A `ThreadPool` takes its threads' name. `SE_LOAD_SCOPE` is
  logged too.
- `SceneRenderer::GiMarks().Mark("name")`: what the GPU did since the mark before.
- `FrameLog::Get().Count("name", value)`: a number of this frame. `"timing starts"`: the frames before it are not measured.
- `FrameLog::Get().Note("what happened")`: shown by `slow` in the frame it was in. Shaders made and video memory taken (1 MB or more) are.
- `FrameLog::Get().Start({.file = ..., .slowOnly = true})`: only the slow frames and those around them,
  16 MB at most.

A GPU pass comes four frames late and a slow GPU frame is felt by a later CPU one. `slow` follows that: from the frame that was long, to the
GPU frame it waited for, to that frame's passes.
