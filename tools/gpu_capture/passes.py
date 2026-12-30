# Each event of a captured frame: its GPU time, the pass it is in and, for a dispatch, what its shader reads and writes. The dearest first.
import os
import sys

sys.path.insert(0, os.environ["RD_HERE"])
from capture_lib import events, rd, read

LEAST = 0.02  # ms


def passes(controller, say):
    times = {r.eventId: r.value.d * 1000.0 for r in controller.FetchCounters([rd.GPUCounter.EventGPUDuration])}
    rows = []
    for action, path, name in events(controller):
        ms = times.get(action.eventId, 0.0)
        if ms < LEAST:
            continue
        what = " / ".join(path + [name])
        if action.flags & rd.ActionFlags.Dispatch:
            controller.SetFrameEvent(action.eventId, False)
            shader = controller.GetPipelineState().GetShaderReflection(rd.ShaderStage.Compute)
            if shader:
                what += f" | reads {', '.join(b.name for b in shader.readOnlyResources)} | writes {', '.join(b.name for b in shader.readWriteResources)}"
        rows.append((ms, action.eventId, what))
    say(f"GPU {sum(times.values()):.2f} ms, {len(rows)} events of {LEAST} ms or more")
    for ms, event, what in sorted(rows, reverse=True):
        say(f"{ms:8.3f} ms  event {event:5d}  {what[:300]}")


read(passes)
