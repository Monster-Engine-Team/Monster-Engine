"""Whether a frame is right on Vulkan: the same each time, the same without 24-bit depth, and nothing said by the validation layers.

  python tools/vulkan_check.py --out check -- MyGame.exe --frames 120 --shot {shot}
  python tools/vulkan_check.py --out check --before old -- MyGame.exe --frames 120 --shot {shot}    also against the pictures of an earlier check
  python tools/vulkan_check.py --out check --gl -- MyGame.exe --frames 120 --shot {shot}            also against OpenGL (it starts slowly)

The program is run one time after another: twice as it is (the noise from run to run), without 24-bit depth, as on AMD cards, and with the
validation layers. {shot} is where it has to write its picture. A built game does so with --frames and --shot (docs/Editor.md).
The pictures, their differences and what each run printed go to --out. With --before, what its logs said already is not held against this
one. Exit code: 0 right, 1 not, 2 a run failed.
"""
import argparse
import os
import re
import subprocess
import sys
import time
from pathlib import Path

from picture_diff import compare, describe

ON_VULKAN = "GL calls run on Vulkan"  # what vkgl says at start (VkGlDevice.cpp)
VALIDATED = "validation on"           # the same line, when the layers were found
LOG_HAS_ERRORS = 2                    # exit code of a built game that played to its end
SWITCHES = ("SE_GFX", "SE_VK_NO_D24", "SE_VK_VALIDATION")
RUNS = [("vulkan", {}), ("again", {}), ("no_d24", {"SE_VK_NO_D24": "1"}), ("validation", {"SE_VK_VALIDATION": "1"})]


def run(name, extra, args):
    """Runs the program once. Returns why it does not count, or None, and what it printed."""
    shot, log = args.out / f"{name}.png", args.out / f"{name}.log"
    shot.unlink(missing_ok=True)
    env = {k: v for k, v in os.environ.items() if k not in SWITCHES}
    env.update(pair.split("=", 1) for pair in args.env)
    env.update(extra)
    command = [part.replace("{shot}", str(shot)) for part in args.command]
    with open(log, "w", encoding="utf-8", errors="replace") as out:
        try:
            code = subprocess.run(command, env=env, stdout=out, stderr=subprocess.STDOUT, timeout=args.seconds).returncode
        except subprocess.TimeoutExpired:
            return f"over {args.seconds} s", ""
        except OSError as error:
            return str(error), ""
    said = log.read_text(encoding="utf-8", errors="replace")
    if not shot.exists():
        return f"exit code {code}, no picture", said
    if code not in (0, LOG_HAS_ERRORS):
        return f"exit code {code}", said
    if (ON_VULKAN in said) == (name == "gl"):
        return "ran on the other backend", said
    if name == "validation" and VALIDATED not in said:
        return "the validation layers are not there: install the Vulkan SDK", said
    return None, said


def complaints(said):
    """The different errors of a log, and what the validation layers said ([vk]), without their times and addresses."""
    lines = [re.sub(r"^(\[[^\]]*\]\s*)+", "", line) for line in said.splitlines() if re.search(r"\[(error|critical)\]|\[vk\] ", line)]
    return list(dict.fromkeys(re.sub(r"0x[0-9a-fA-F]+", "0x..", line).strip()[:200] for line in lines))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--before", type=Path, help="the --out of an earlier check")
    parser.add_argument("--gl", action="store_true", help="compare with OpenGL too")
    parser.add_argument("--limit", type=float, default=2.0, help="the largest mean difference that passes, 0 to 255")
    parser.add_argument("--seconds", type=int, default=240, help="the longest a run may take")
    parser.add_argument("--env", action="append", default=[], metavar="NAME=VALUE", help="for all the runs")
    parser.add_argument("command", nargs="+")
    args = parser.parse_args()
    if not any("{shot}" in part for part in args.command):
        parser.error("the command has to have {shot}, where the picture goes")
    if any("=" not in pair for pair in args.env):
        parser.error("--env takes NAME=VALUE")
    if args.before and not (args.before / "vulkan.png").exists():
        parser.error(f"no vulkan.png in {args.before}")
    args.out = args.out.resolve()
    if args.before and args.before.resolve() == args.out:
        parser.error("--before and --out are the same folder")
    args.out.mkdir(parents=True, exist_ok=True)
    errors = {}
    for name, extra in RUNS + ([("gl", {"SE_GFX": "gl"})] if args.gl else []):
        began = time.monotonic()
        why, said = run(name, extra, args)
        if name != "gl":
            errors.update(dict.fromkeys(complaints(said), name))
        print(f"  {name:<12} {'failed' if why else 'ok':<7} {time.monotonic() - began:5.1f} s  {why or ''}".rstrip(), flush=True)
        if why:
            print(f"\n  log: {args.out / (name + '.log')}")
            return 2
    print()
    known = set()
    if args.before:
        for name, _ in RUNS:
            log = args.before / f"{name}.log"
            known.update(complaints(log.read_text(encoding="utf-8", errors="replace")) if log.exists() else [])
    new = {line: name for line, name in errors.items() if line not in known}
    now, failed = args.out / "vulkan.png", bool(new)
    against = [("run to run", args.out / "again.png"), ("no 24-bit depth", args.out / "no_d24.png")]
    if args.before:
        against.append(("before", args.before / "vulkan.png"))
    if args.gl:
        against.append(("OpenGL", args.out / "gl.png"))
    for title, other in against:
        row = compare(other, now, limit=args.limit, out=args.out / f"diff_{title.replace(' ', '_')}.png")[0]
        failed |= row["failed"]
        print("  " + describe({**row, "name": title}))
    if len(errors) > len(new):
        print(f"\n  {len(errors) - len(new)} errors that were there before")
    if new:
        print(f"\n  {len(new)} different errors in the logs:")
        for line, name in list(new.items())[:20]:
            print(f"    {name:<12} {line}")
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
