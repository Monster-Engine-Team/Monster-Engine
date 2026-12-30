"""How far two pictures are from each other, or two folders of pictures, by name.

  python tools/picture_diff.py before.png after.png
  python tools/picture_diff.py before after --noise before_again      folders; the last is a second run of the first build
  python tools/picture_diff.py a.png b.png --limit 2 --out diff.png   exit code 1 past the limit; diff.png is the difference 8 times larger

mean: the mean difference of a channel, 0 to 255. off: the share of pixels with a channel more than 8 apart. max: the largest.
light: how much brighter the second is in all, of the display's codes made linear (sRGB).
With --noise a picture fails when it is further off than the noise allows (half as much again, and 0.1). Needs numpy and Pillow.
Exit code: 0 the same within the limit, 1 not, 2 nothing to compare.
"""
import argparse
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image

KINDS = {".png", ".bmp", ".jpg", ".jpeg", ".tga"}
OFF = 8  # codes of 255


def load(path):
    with Image.open(path) as picture:
        return np.asarray(picture.convert("RGB"), dtype=np.float32)


def linear(picture):
    c = picture / 255.0
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def measure(a, b):
    """The figures of two pictures of one size."""
    apart = np.abs(a - b)
    worst = apart.max(axis=-1)
    before = float(linear(a).mean())
    return {"mean": float(apart.mean()), "off": float((worst > OFF).mean()), "max": int(worst.max()),
            "light": (float(linear(b).mean()) - before) / max(before, 1e-6)}


def pairs(a, b):
    """(name, first, second) for each picture of either; one that is missing is None."""
    a, b = Path(a), Path(b)
    if a.is_file() and b.is_file():
        return [(b.stem, a, b)]
    if not (a.is_dir() and b.is_dir()):
        return []
    found = [{p.name: p for p in folder.iterdir() if p.suffix.lower() in KINDS} for folder in (a, b)]
    return [(name, found[0].get(name), found[1].get(name)) for name in sorted(found[0].keys() | found[1].keys())]


def compare(a, b, noise=None, limit=None, out=None):
    """A row for each picture: its figures, `limit` that held for it (None: none) and `failed`."""
    again = {name: second for name, _, second in pairs(a, noise)} if noise else {}
    if noise and Path(noise).is_file():
        again = {name: Path(noise) for name, _, _ in pairs(a, b)}
    rows = []
    for name, first, second in pairs(a, b):
        row = {"name": name, "failed": True}
        rows.append(row)
        if first is None or second is None:
            row["why"] = "only in the " + ("second" if first is None else "first")
            continue
        x, y = load(first), load(second)
        if x.shape != y.shape:
            row["why"] = f"{x.shape[1]}x{x.shape[0]} against {y.shape[1]}x{y.shape[0]}"
            continue
        row.update(measure(x, y))
        allowed = limit
        if noise:
            if again.get(name) is None:
                row["why"] = "no second run of it"
                continue
            row["noise"] = measure(x, load(again[name]))["mean"]
            allowed = max(limit or 0.0, row["noise"] * 1.5 + 0.1)
        row["limit"] = allowed
        row["failed"] = allowed is not None and row["mean"] > allowed
        if out:
            into = Path(out)
            if Path(a).is_dir():
                into.mkdir(parents=True, exist_ok=True)
                into = into / f"{Path(name).stem}.png"
            Image.fromarray(np.clip(np.abs(x - y) * 8.0, 0, 255).astype(np.uint8)).save(into)
    return rows


def describe(row):
    if "why" in row:
        return f"{row['name']:<28} {row['why']}"
    text = f"{row['name']:<28} mean {row['mean']:6.2f}  off {row['off']:6.1%}  max {row['max']:3d}  light {row['light']:+7.2%}"
    if "noise" in row:
        text += f"  noise {row['noise']:.2f}"
    return text + ("  past the limit" if row["failed"] else "")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("first")
    parser.add_argument("second")
    parser.add_argument("--noise", help="the first build's second run")
    parser.add_argument("--limit", type=float, help="the largest mean that passes")
    parser.add_argument("--out", help="where the differences go: a file, or a folder for folders")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    rows = compare(args.first, args.second, args.noise, args.limit, args.out)
    if args.json:
        print(json.dumps(rows, indent=1))
    else:
        print("\n".join(map(describe, rows)) or "no pictures to compare")
    return 2 if not rows else int(any(row["failed"] for row in rows))


if __name__ == "__main__":
    sys.exit(main())
