# Runs a program inside RenderDoc and captures its frame RD_FRAME into RD_OUT. The program has this process's environment.
import os
import sys
import time

sys.path.insert(0, os.environ["RD_HERE"])
from capture_lib import logged, rd


def take(say):
    options = rd.CaptureOptions()
    options.allowVSync = options.allowFullscreen = True
    started = rd.ExecuteAndInject(os.environ["RD_EXE"], os.environ["RD_DIR"], os.environ["RD_ARGS"], [], os.environ["RD_OUT"], options, False)
    control = rd.CreateTargetControl("", started.ident, "gpu_capture", True)
    if control is None:
        raise RuntimeError(f"the program did not start: {started.result}")
    control.QueueCapture(int(os.environ["RD_FRAME"]), 1)
    end = time.time() + float(os.environ["RD_WAIT"])
    path = None
    while time.time() < end and control.Connected():
        message = control.ReceiveMessage(None)
        if message.type == rd.TargetControlMessageType.NewCapture:
            path = message.newCapture.path
            say(f"{path}  frame {message.newCapture.frameNumber}  {message.newCapture.byteSize / 1e6:.0f} MB")
            break
        if message.type == rd.TargetControlMessageType.Disconnected:
            break
    control.Shutdown()
    if path is None:
        raise RuntimeError("no capture: the program ended before that frame, showed none, or took too long")


logged(take)
