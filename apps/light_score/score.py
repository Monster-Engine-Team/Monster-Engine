"""How far a renderer's diffuse light is from a path traced reference of the same picture, in stops.

  python score.py measure <reference> <drawn under the sun alone> <under the sky alone> [--both <under both>] [--albedo <layer>] [--clouds <layer>] --out folder
  python score.py compare <reference> <drawn> <drawn another way> --out file
  python score.py proof <reference> <the same with another seed> [--out folder]

A <drawn> folder has the frames of one view, each a folder with the layer scene_hdr.bin (se::StageDump), and
lighting.json: "sun" (irradiance) and "sky" (radiance) as they were set, "pre_exposure", and whatever goes in the
report's "options". Colour by colour the light is brought to the reference's own: that needs a renderer with no ceiling.

Where the first frame has the layers position.bin and normal.bin, the pixels that show another surface than the reference's
are left out, and counted. --albedo: the renderer's own colour of each pixel, taken for the reference's; --clouds: the share
of the sun the clouds let through to each pixel, for the reference's sun (what the sun's bounce lost is taken to be the same).

compare: how much brighter each region of the second is than of the first, in stops, and the 95th percentile over blocks.

The proof takes the reference for the renderer's own picture and breaks one part of its light at a time: every fault
has to land on the number made for it. A <reference> is a folder light_reference wrote.
"""
import argparse
import json
import sys
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from PIL import Image

LUMA = np.array([0.2126, 0.7152, 0.0722])
LIMITS = {"open_shade_contrast": 0.2, "deep_shade_contrast": 0.2, "contact_error": 0.3, "shade_colour": 0.2, "local_p95": 0.43}
SUN_LIMIT = 0.2  # stops the sunlit surfaces may be off by, whatever the score
FLOOR = 1 / 1024  # of the sunlit mean: keeps the logarithm of what is black finite
BLOCK = 4  # pixels a side
FEWEST = 200  # pixels a region needs to be measured
FLAT = 0.9  # least cosine between a block's normals and their mean: under it there is an edge
MOST_NOISE = 0.02  # standard error of a region's mean, as a share of it
MOST_LEFT = 0.05  # stops between a picture under both lights and the sum of the two
APART, NEARLY = 0.05, 0.015  # metres, and share of the distance, two pictures of the same point may be apart by
ALIKE = 0.9  # least cosine between their normals
BUILT = ("engine_commit", "engine_uncommitted", "game_commit", "game_uncommitted", "tool_commit")
REGIONS = ("sunlit", "open_shade", "deep_shade", "contact")


def read_layer(path):
    """A layer of se::StageDump, its rows from the top: height x width x channels."""
    with open(path, "rb") as file:
        word, width, height, layers, channels, bits = file.readline().split()
        if word != b"SE_LAYER" or int(layers) != 1: raise ValueError(f"{path} is no picture layer")
        values = np.frombuffer(file.read(), np.float32 if int(bits) == 32 else np.float16)
    return values.reshape(int(height), int(width), int(channels))[::-1].astype(np.float64)


def luminance(colour):
    return colour @ LUMA


def eroded(mask):
    """`mask` without the pixels that touch what is not in it, or the picture's border."""
    wide = np.pad(mask, 1)
    return np.logical_and.reduce([np.roll(wide, (y, x), (0, 1)) for y in (-1, 0, 1) for x in (-1, 0, 1)])[1:-1, 1:-1]


def blocks(picture):
    """Whole blocks of BLOCK x BLOCK pixels: rows x columns x pixels of one block x channels."""
    rows, columns = picture.shape[0] // BLOCK, picture.shape[1] // BLOCK
    cut = picture[: rows * BLOCK, : columns * BLOCK].reshape(rows, BLOCK, columns, BLOCK, -1)
    return cut.swapaxes(1, 2).reshape(rows, columns, BLOCK * BLOCK, -1)


@dataclass
class Picture:
    """Radiance under the sun alone and under the sky alone. What a camera sees is their sum."""
    sun: np.ndarray
    sky: np.ndarray

    @property
    def both(self):
        return self.sun + self.sky


class Reference:
    PARTS = ("sun_straight", "sun_bounce", "sky_straight", "sky_bounce")

    def __init__(self, folder, shown=None, albedo=None, clouds=None):
        """`shown`: a renderer's own frame of the view, `albedo` and `clouds` layers of it (see above)."""
        folder = Path(folder)
        self.about = json.loads((folder / "reference.json").read_text(encoding="utf-8"))
        self.albedo, self.normal = read_layer(folder / "albedo.bin"), read_layer(folder / "normal.bin")
        self.mesh, self.open = read_layer(folder / "mesh.bin")[..., 0], read_layer(folder / "open.bin")[..., 0]
        self.facing, self.share, self.near = np.moveaxis(read_layer(folder / "sun.bin"), -1, 0)
        light = {name: read_layer(folder / f"{name}.bin") for name in self.PARTS}
        self.other = np.zeros(self.mesh.shape, bool)
        if shown and (Path(shown) / "position.bin").exists() and (folder / "place.bin").exists():
            self.other = self._other_surface(read_layer(folder / "place.bin"), read_layer(Path(shown) / "position.bin"), read_layer(Path(shown) / "normal.bin"))
        if albedo: self.albedo = np.where(self.other[..., None], self.albedo, read_layer(albedo)[..., :3])
        if clouds:
            for name in ("sun_straight", "sun_bounce"): light[name] = light[name] * read_layer(clouds)[..., :1]
        self.parts = {name: self.albedo * layer[..., :3] for name, layer in light.items()}
        self.variance = sum((self.albedo * layer[..., 3:]) ** 2 for layer in light.values())
        self.seen = (self.mesh > 0) & ~self.other
        self.regions = {name: eroded(mask) for name, mask in self._regions().items()}
        self.smooth = self._smooth_blocks()
        self.picture = self.compose(self.parts)

    def _other_surface(self, place, position, normal):
        """Where the renderer shows another surface: farther off than APART and NEARLY allow, or turned another way."""
        eye = np.array(self.about["from"])
        far = np.linalg.norm(place - eye, axis=-1)
        apart = np.abs(np.linalg.norm(position[..., :3] - eye, axis=-1) - far)
        length = np.maximum(np.linalg.norm(normal[..., :3], axis=-1), 1e-6)
        alike = np.abs((normal[..., :3] * self.normal).sum(-1)) / length
        there = np.linalg.norm(position[..., :3], axis=-1) > 0
        return np.where((self.mesh > 0) & there, (apart > np.maximum(APART, NEARLY * far)) | (alike < ALIKE), (self.mesh > 0) != there)

    def disagreement(self):
        """The share of the pixels, of those that show a surface in either picture, that show another one."""
        return float(self.other.sum() / max((self.other | (self.mesh > 0)).sum(), 1))

    def _regions(self):
        dark = self.seen & (self.share < 0.02)
        return {"sunlit": self.seen & (self.share > 0.9) & (self.facing > 0.2),
                "open_shade": dark & (self.open >= 0.25),
                "deep_shade": dark & (self.open < 0.25),
                "contact": self.seen & (self.share < 0.5) & (self.facing > 0.05) & (self.near > 0)}

    def _smooth_blocks(self):
        mesh, normal = blocks(self.mesh)[..., 0], blocks(self.normal)
        mean = normal.mean(2, keepdims=True)
        mean = mean / np.maximum(np.linalg.norm(mean, axis=-1, keepdims=True), 1e-9)
        return ~blocks(self.other)[..., 0].any(2) & (mesh[..., 0] > 0) & (mesh.min(2) == mesh.max(2)) & ((normal * mean).sum(-1).min(2) > FLAT)

    def compose(self, parts):
        """The parts as a picture, the bare sky behind them."""
        behind = np.where(self.seen[..., None], 0.0, np.array(self.about["sky"]))
        return Picture(parts["sun_straight"] + parts["sun_bounce"], parts["sky_straight"] + parts["sky_bounce"] + behind)

    def noise(self):
        """The worst standard error of a region's mean, as a share of that mean."""
        worst = 0.0
        for mask in self.regions.values():
            if mask.sum() < FEWEST: continue
            error = np.sqrt(self.variance[mask].sum(0)) / mask.sum()
            worst = max(worst, float(np.max(error / self.picture.both[mask].mean(0))))
        return worst


def region_mean(picture, mask):
    return picture[mask].mean(0) if mask.sum() >= FEWEST else None


class Errors:
    """One picture against another over the reference's regions. What could not be measured is None."""

    def __init__(self, drawn, truth, reference):
        regions = reference.regions
        self.sunlit = region_mean(truth, regions["sunlit"])
        self.floor = None if self.sunlit is None else luminance(self.sunlit) * FLOOR
        self.region = {name: self._stops(region_mean(drawn, mask), region_mean(truth, mask)) for name, mask in regions.items()}
        self.blocks = None
        if self.region["sunlit"] is not None:
            of_blocks = self._stops(blocks(drawn).mean(2), blocks(truth).mean(2)) - self.region["sunlit"]
            self.blocks = np.where(reference.smooth, of_blocks, np.nan)
        shade = regions["open_shade"] | regions["deep_shade"]
        self.blue = self._blue(*(region_mean(p, mask) for p in (drawn, truth) for mask in (shade, regions["sunlit"])))

    def _stops(self, drawn, truth):
        if drawn is None or truth is None or self.floor is None: return None
        return np.log2((luminance(drawn) + self.floor) / (luminance(truth) + self.floor))

    @staticmethod
    def _blue(drawn_shade, drawn_sun, true_shade, true_sun):
        means = (drawn_shade, drawn_sun, true_shade, true_sun)
        if any(m is None or m[0] <= 0 or m[2] <= 0 for m in means): return None
        ratio = [m[2] / m[0] for m in means]
        return np.log2((ratio[0] / ratio[1]) / (ratio[2] / ratio[3]))

    def terms(self):
        sun, region = self.region["sunlit"], self.region
        apart = lambda a, b: None if a is None or b is None else float(a - b)
        local = None if self.blocks is None or np.isnan(self.blocks).all() else float(np.nanpercentile(np.abs(self.blocks), 95))
        return {"open_shade_contrast": apart(sun, region["open_shade"]), "deep_shade_contrast": apart(sun, region["deep_shade"]),
                "contact_error": apart(region["contact"], sun), "shade_colour": None if self.blue is None else float(self.blue), "local_p95": local}


def rounded(value):
    return None if value is None else round(float(value), 4)


def score(drawn, reference, about=None):
    """The report of `drawn` (a Picture), and the Errors its maps are drawn from."""
    errors = {"sum": Errors(drawn.both, reference.picture.both, reference), "sun_only": Errors(drawn.sun, reference.picture.sun, reference),
              "sky_only": Errors(drawn.sky, reference.picture.sky, reference)}
    terms, sun = errors["sum"].terms(), errors["sum"].region["sunlit"]
    shares = {name: abs(value) / LIMITS[name] for name, value in terms.items() if value is not None}
    alone = lambda e: {"sun_error": rounded(e.region["sunlit"]), **{name: rounded(value) for name, value in e.terms().items()}}
    truth = reference.about
    report = {
        "version": 2, **dict.fromkeys(BUILT), "scene": truth["scene"], "camera": truth["camera"], "options": None,
        "reference": {"hash": truth["hash"], "paths": truth["paths"], "seconds": truth["card_seconds"], "max_standard_error": round(reference.noise(), 5)},
        "sun_error": rounded(sun), **{name: rounded(value) for name, value in terms.items()}, "limits": {"sun_error": SUN_LIMIT, **LIMITS},
        "pixels": {name: int(reference.regions[name].sum()) for name in REGIONS},
        "sun_only": alone(errors["sun_only"]), "sky_only": alone(errors["sky_only"]), "frame_noise_ev": None,
        "score": rounded(max(shares.values())) if shares else None, "worst": max(shares, key=shares.get) if shares else None,
        "complete": bool(len(shares) == len(LIMITS) and sun is not None and reference.noise() <= MOST_NOISE),
        "failed_by_sun_error": bool(sun is None or abs(sun) > SUN_LIMIT)}
    return {**report, **(about or {})}, errors


def error_map(errors, reference):
    """Red: too much light, blue: too little, full at one stop; grey: not measured. The regions' outlines on top."""
    height, width = reference.seen.shape
    picture = np.full((height, width, 3), 0.5)
    if errors.blocks is not None:
        full = np.repeat(np.repeat(errors.blocks, BLOCK, 0), BLOCK, 1)
        known, amount = ~np.isnan(full), np.clip(np.nan_to_num(full), -1, 1)
        colour = np.stack([1 - np.maximum(-amount, 0), 1 - np.abs(amount), 1 - np.maximum(amount, 0)], -1)
        picture[: full.shape[0], : full.shape[1]][known] = colour[known]
    picture[reference.other] = (0.55, 0.45, 0.65)
    for name, line in {"sunlit": (0.85, 0.6, 0.0), "open_shade": (0.0, 0.45, 0.2), "deep_shade": (0.3, 0.0, 0.4), "contact": (0.0, 0.0, 0.0)}.items():
        picture[reference.regions[name] & ~eroded(reference.regions[name])] = line
    return Image.fromarray((picture * 255 + 0.5).astype(np.uint8))


def write(folder, report, errors, reference):
    folder = Path(folder)
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "score.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8", newline="")
    for name, of in errors.items(): error_map(of, reference).save(folder / f"map_{name}.png")


# --- a renderer's pictures

class Drawn:
    """The frames of one view under one light, or under both."""

    def __init__(self, folder):
        self.about = json.loads((Path(folder) / "lighting.json").read_text(encoding="utf-8"))
        paths = sorted(Path(folder).glob("*/scene_hdr.bin"))
        if not paths: raise SystemExit(f"no scene_hdr.bin in the folders of {folder}")
        self.first = paths[0].parent
        self.frames = np.stack([read_layer(path)[..., :3] for path in paths]) / self.about["pre_exposure"]
        self.mean = self.frames.mean(0)

    def scale(self, light, wanted):
        """What brings its `light` ("sun" or "sky") to the reference's, colour by colour."""
        return np.array(wanted) / np.array(self.about[light])


def frame_noise(frames, reference):
    """The most a region's mean goes up and down from frame to frame: a standard deviation, in stops."""
    masks = [mask for mask in reference.regions.values() if mask.sum() >= FEWEST]
    return max(float(np.std([np.log2(max(luminance(frame[mask].mean(0)), 1e-9)) for frame in frames])) for mask in masks)


def linearity(sun, sky, both, reference):
    """The most a region's mean under both lights is off the sum of the two, in stops."""
    masks = [mask for mask in reference.regions.values() if mask.sum() >= FEWEST]
    return max(abs(float(np.log2(luminance(both[mask].mean(0)) / luminance((sun + sky)[mask].mean(0))))) for mask in masks)


def built_from(*drawn):
    """The versions the pictures were drawn by, which have to be the same for all of them, and the tool's."""
    each = [{k: d.about.get(k) for k in BUILT} for d in drawn]
    if None in each[0].values(): raise SystemExit(f"the pictures do not say what drew them: {', '.join(k for k, v in each[0].items() if v is None)} missing")
    if any(e != each[0] for e in each): raise SystemExit(f"the pictures were not all drawn by the same build: {each}")
    return each[0]


def measure(options):
    sun, sky = Drawn(options.sun), Drawn(options.sky)
    reference = Reference(options.reference, sun.first, options.albedo, options.clouds)
    both = Drawn(options.both) if options.both else None
    if sun.mean.shape != reference.albedo.shape: raise SystemExit(f"the pictures are {sun.mean.shape}, the reference {reference.albedo.shape}")
    drawn = Picture(sun.mean * sun.scale("sun", reference.about["sun"]), sky.mean * sky.scale("sky", reference.about["sky"]))
    options_of = {k: v for k, v in sun.about.items() if k not in ("sun", "sky", *BUILT)}
    about = {**built_from(sun, sky, *([both] if both else [])), "options": options_of,
             "other_surface": rounded(reference.disagreement()),
             "frame_noise_ev": rounded(max(frame_noise(sun.frames, reference), frame_noise(sky.frames, reference)))}
    if both: about["linearity_ev"] = rounded(linearity(sun.mean, sky.mean, both.mean, reference))
    report, errors = score(drawn, reference, about)
    write(options.out, report, errors, reference)
    print(json.dumps(report, indent=2))
    return 0 if about.get("linearity_ev", 0) <= MOST_LEFT else 1


def compare(options):
    one, other = Drawn(options.one), Drawn(options.other)
    reference = Reference(options.reference, one.first)
    errors = Errors(other.mean, one.mean, reference)
    whole = reference.smooth & ~np.isnan(errors.blocks) if errors.blocks is not None else None
    local = None if whole is None or not whole.any() else np.percentile(np.abs(errors.blocks[whole] + errors.region["sunlit"]), 95)
    report = {**built_from(one, other), "camera": reference.about["camera"], "stops": {name: rounded(value) for name, value in errors.region.items()}, "local_p95": rounded(local)}
    Path(options.out).write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8", newline="")
    print(json.dumps(report, indent=2))
    return 0


# --- the proof

def faults(reference, other):
    """The reference broken one part at a time, as pictures."""
    parts = reference.parts
    changed = lambda **new: reference.compose({**parts, **new})
    blue = np.array([1.0, 1.0, 1.5])
    unblocked = reference.albedo * np.array(reference.about["sky"])
    full_sun = reference.albedo * np.array(reference.about["sun"]) * reference.facing[..., None] / np.pi
    whole = reference.picture
    moved = lambda p: np.concatenate([p[:, :1], p[:, :-1]], 1)
    return {"another seed": other.picture, "all x 2^0.5": Picture(whole.sun * 2**0.5, whole.sky * 2**0.5),
            "sky x 2": Picture(whole.sun, whole.sky * 2), "blue of the sky x 1.5": Picture(whole.sun, whole.sky * blue),
            "sky not blocked": changed(sky_straight=unblocked),
            "no bounce": changed(sun_bounce=0 * unblocked, sky_bounce=0 * unblocked),
            "contact shadow lost": changed(sun_straight=np.where(reference.near[..., None] > 0, full_sun, parts["sun_straight"])),
            "moved 1 pixel": Picture(moved(whole.sun), moved(whole.sky))}


def expected(name, r):
    """What the fault `name` has to show in its report `r`."""
    terms = {k: r[k] for k in LIMITS}
    if name == "another seed": return r["score"] < 0.5
    if name == "all x 2^0.5": return r["failed_by_sun_error"] and abs(r["sun_error"] - 0.5) < 0.01 and all(abs(v) < 0.01 for v in terms.values() if v is not None)
    fails = lambda key: r[key] is not None and abs(r[key]) > LIMITS[key]
    if name == "sky x 2": return fails("open_shade_contrast") and r["open_shade_contrast"] < 0
    if name == "blue of the sky x 1.5": return r["worst"] == "shade_colour" and r["shade_colour"] > 0
    if name == "sky not blocked": return fails("deep_shade_contrast") and r["deep_shade_contrast"] < 0
    if name == "no bounce": return fails("deep_shade_contrast") and r["deep_shade_contrast"] > 0
    if name == "contact shadow lost": return r["worst"] == "contact_error" and fails("contact_error") and r["contact_error"] > 0
    return True  # (a moved picture has no one number of its own)


def proof(options):
    reference, other = Reference(options.reference), Reference(options.other)
    if reference.about["hash"] == other.about["hash"]: raise SystemExit("the two references are the same one")
    print(f"{reference.about['camera']}: {reference.about['paths']} paths, noise {reference.noise():.4f}, pixels {({n: int(m.sum()) for n, m in reference.regions.items()})}")
    print(f"{'':24}{'sun':>8}{'open':>8}{'deep':>8}{'contact':>8}{'colour':>8}{'p95':>8}{'score':>8}  worst")
    right = True
    for name, drawn in faults(reference, other).items():
        report, errors = score(drawn, reference)
        good = bool(expected(name, report))
        right &= good
        numbers = "".join("    null" if report[k] is None else f"{report[k]:8.2f}" for k in ("sun_error", *LIMITS, "score"))
        print(f"{name:24}{numbers}  {report['worst']}{'' if report['complete'] else ', incomplete'}{'' if good else '   BAD'}")
        if options.out: write(Path(options.out) / name.replace(" ", "_").replace("^", ""), report, errors, reference)
    return 0 if right else 1


def main():
    words = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    kinds = words.add_subparsers(dest="kind", required=True)
    one = kinds.add_parser("proof")
    one.add_argument("reference"), one.add_argument("other"), one.add_argument("--out")
    one.set_defaults(run=proof)
    one = kinds.add_parser("measure")
    one.add_argument("reference"), one.add_argument("sun"), one.add_argument("sky"), one.add_argument("--both"), one.add_argument("--albedo"), one.add_argument("--clouds"), one.add_argument("--out", required=True)
    one.set_defaults(run=measure)
    one = kinds.add_parser("compare")
    one.add_argument("reference"), one.add_argument("one"), one.add_argument("other"), one.add_argument("--out", required=True)
    one.set_defaults(run=compare)
    options = words.parse_args()
    return options.run(options)


if __name__ == "__main__":
    sys.exit(main())
