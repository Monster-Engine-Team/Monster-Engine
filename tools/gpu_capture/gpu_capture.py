"""One frame through RenderDoc, taken and read without its window's help.

  python tools/gpu_capture/gpu_capture.py take --frame 100 --out lamp -- MyGame.exe --frames 110
  python tools/gpu_capture/gpu_capture.py passes lamp_frame100.rdc            each event's GPU time, the dearest first
  python tools/gpu_capture/gpu_capture.py images lamp_frame100.rdc --events 630,638 --into folder    what they wrote, as PNG, with its range
  python tools/gpu_capture/gpu_capture.py run my_script.py lamp_frame100.rdc  a script of your own (see passes.py)

take: the settings are this process's environment, and --env NAME=VALUE. Give a program frames of a fixed length, or frame n is another
moment in each run. A capture can take 1 GB: delete it once it is read. Needs RenderDoc (--renderdoc: its folder).
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def inside(args, script, settings):
    """Runs a script in RenderDoc's own Python and returns what it said."""
    program = Path(args.renderdoc) / "qrenderdoc.exe"
    if not program.exists():
        sys.exit(f"RenderDoc is not in {args.renderdoc}: winget install BaldurKarlsson.RenderDoc")
    handle, log = tempfile.mkstemp(suffix=".log")
    os.close(handle)
    env = {**os.environ, "RD_HERE": str(HERE), "RD_LOG": log, **settings}
    quiet = subprocess.STARTUPINFO(dwFlags=subprocess.STARTF_USESHOWWINDOW, wShowWindow=7)  # (minimised, without the focus)
    process = subprocess.Popen([str(program), "--python", str(script)], env=env, startupinfo=quiet)
    try:
        process.wait(args.seconds)
        ended = True
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait()
        ended = False
    said = Path(log).read_text(encoding="utf-8", errors="replace")
    Path(log).unlink()
    print(said, end="")
    if not ended:
        print(f"stopped: over {args.seconds} s")
    return 0 if ended and said.rstrip().endswith("## done") else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--renderdoc", default=r"C:\Program Files\RenderDoc")
    parser.add_argument("--seconds", type=int, default=240, help="the longest it may take; a first run builds its shaders")
    commands = parser.add_subparsers(dest="what", required=True)
    take = commands.add_parser("take")
    take.add_argument("--frame", type=int, required=True)
    take.add_argument("--out", required=True, help="the capture's path without _frame<n>.rdc")
    take.add_argument("--folder", help="where the program runs; its own folder if left out")
    take.add_argument("--env", action="append", default=[], metavar="NAME=VALUE")
    take.add_argument("command", nargs="+")
    for name in ("passes", "images", "run"):
        reader = commands.add_parser(name)
        if name == "run":
            reader.add_argument("script")
        reader.add_argument("capture")
        if name == "images":
            reader.add_argument("--events", required=True, help="their numbers, as passes gives them: 630,638")
            reader.add_argument("--into", required=True)
    args = parser.parse_args()
    if args.what == "take":
        program = Path(args.command[0]).resolve()
        if not program.exists():
            sys.exit(f"{program} is not there")
        os.environ.update(pair.split("=", 1) for pair in args.env)
        return inside(args, HERE / "take.py", {
            "RD_EXE": str(program), "RD_ARGS": subprocess.list2cmdline(args.command[1:]), "RD_FRAME": str(args.frame),
            "RD_DIR": str(Path(args.folder).resolve() if args.folder else program.parent), "RD_OUT": str(Path(args.out).resolve()),
            "RD_WAIT": str(max(args.seconds - 10, 5))})
    capture = Path(args.capture).resolve()
    if not capture.exists():
        sys.exit(f"{capture} is not there")
    settings = {"RD_FILE": str(capture)}
    if args.what == "images":
        into = Path(args.into).resolve()
        into.mkdir(parents=True, exist_ok=True)
        settings.update(RD_EVENTS=args.events, RD_INTO=str(into))
    return inside(args, Path(args.script).resolve() if args.what == "run" else HERE / f"{args.what}.py", settings)


if __name__ == "__main__":
    sys.exit(main())
