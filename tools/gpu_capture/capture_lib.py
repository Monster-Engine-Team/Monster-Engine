# What the scripts that run inside RenderDoc share.
import os
import traceback

import renderdoc as rd


def logged(work):
    """Runs work(say) and ends RenderDoc. "## done" is the last line only when nothing went wrong."""
    with open(os.environ["RD_LOG"], "w", encoding="utf-8") as log:
        def say(*words):
            log.write(" ".join(str(w) for w in words) + "\n")
            log.flush()
        try:
            work(say)
            say("## done")
        except Exception:
            say(traceback.format_exc())
    os._exit(0)


def read(work):
    """Opens the capture RD_FILE and runs work(controller, say)."""
    def opened(say):
        rd.InitialiseReplay(rd.GlobalEnvironment(), [])
        file = rd.OpenCaptureFile()
        file.OpenFile(os.environ["RD_FILE"], "", None)
        result, controller = file.OpenCapture(rd.ReplayOptions(), None)
        if result != rd.ResultCode.Succeeded:
            raise RuntimeError(f"cannot open the capture: {result}")
        work(controller, say)
        controller.Shutdown()
    logged(opened)


def events(controller):
    """(action, the names of the passes it is in, its own name) for each draw, dispatch, copy and clear, in order."""
    found = []

    def walk(actions, path):
        for action in actions:
            name = action.GetName(controller.GetStructuredFile())
            if action.children:
                walk(action.children, path + [name])
            else:
                found.append((action, path, name))
    walk(controller.GetRootActions(), [])
    return found
