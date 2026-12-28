"""Reads the engine's frame logs (SE_FRAME_LOG=<file>) and keeps a history of runs to compare.

  python tools/frame_log.py show run.sefl              where the time goes: usual frame, 99 % frame, worst
  python tools/frame_log.py slow run.sefl --top 5      the slowest frames: what each took more than usual, and which GPU frame it waited for
  python tools/frame_log.py add run.sefl --view forest --tag base --build C:/build   into the history (prints the run's number)
  python tools/frame_log.py runs --view forest         what the history has
  python tools/frame_log.py compare 12 15              part by part; exit code 1 when the second is slower
  python tools/frame_log.py trend forest               a view's runs in order of time
  python tools/frame_log.py prune --keep 20            the raw logs of the latest runs of each view stay; the numbers of all do

show and slow take a file or a run's number. --json after any of them: the same as data.
Times are in ms. A CPU part's time is its own, without the parts inside it; "(unnamed)" is what no part covers.
"""
import argparse, bisect, collections, datetime, json, os, re, sqlite3, statistics, struct, subprocess, sys, zlib
from pathlib import Path

HISTORY = os.environ.get("SE_PERF_HISTORY", "C:/dev/_build/perf_history/history.db")
MAGIC, VERSION = 0x4C464553, 1
EVENT = struct.Struct("<qIIfHBB")  # FrameLog.cpp's Event: start, took, frame, value, name, lane, kind
NAME, THREAD, FRAME, CPU, GPU, GPU_FRAME, COUNT = range(7)
TIMING_STARTS = "timing starts"  # a count: the frames before it are not measured
WAIT_FOR_GPU = "vk: wait for the GPU"
UNNAMED = "(unnamed)"
LOGS_MB = 300  # raw logs kept in the history: the oldest go first, their numbers stay
SLOWER_MS, SLOWER_SHARE = 0.3, 0.05  # compare: a rise has to pass both


class Log:
    """frames: number -> {ms, start, parts {(side, thread, name): ms}, gpu ms or None, waited_for: GPU frame or None}"""

    def __init__(self, data):
        if len(data) < 8 or struct.unpack_from("<II", data) != (MAGIC, VERSION): raise SystemExit("not a frame log of this version")
        self.names, self.lanes, starts, cpu, gpu, whole, self.counts = {}, {}, [], [], [], {}, collections.Counter()
        at, first = 8, 0
        while at + EVENT.size <= len(data):
            start, took, frame, value, name, lane, kind = EVENT.unpack_from(data, at)
            at += EVENT.size
            if kind in (NAME, THREAD):
                text = data[at:at + took].decode("utf-8", "replace")
                (self.names if kind == NAME else self.lanes)[name if kind == NAME else lane] = text
                at += (took + EVENT.size - 1) // EVENT.size * EVENT.size
            elif kind == FRAME: starts.append((start, frame))
            elif kind == CPU: cpu.append((start, start + took, frame, name, lane))
            elif kind == GPU: gpu.append((frame, name, took / 1e6))
            elif kind == GPU_FRAME: whole[frame] = took / 1e6
            elif kind == COUNT:
                if self.names.get(name) == TIMING_STARTS: first = frame
                else: self.counts[name] += value
        self.counts = {self.names[k]: v for k, v in self.counts.items()}
        self.frames = {}
        for (start, frame), (end, following) in zip(starts, starts[1:]):
            if following == frame + 1 and frame > first:
                self.frames[frame] = {"ms": (end - start) / 1e6, "start": start, "end": end, "parts": collections.Counter(), "gpu": whole.get(frame), "waited_for": None}
        self._gpu(gpu)
        self._cpu(cpu)

    def _gpu(self, gpu):
        for frame, name, ms in gpu:
            if frame in self.frames: self.frames[frame]["parts"]["gpu", "", self.names[name]] += ms
        for f in self.frames.values():
            named = sum(ms for (side, _, _), ms in f["parts"].items() if side == "gpu")
            if f["gpu"] is not None and named > 0.0: f["parts"]["gpu", "", UNNAMED] = max(0.0, f["gpu"] - named)  # (the last frames' passes never came)

    def _cpu(self, cpu):
        order = sorted(self.frames)
        begins = [self.frames[n]["start"] for n in order]
        lanes = collections.defaultdict(list)
        for start, end, frame, name, lane in cpu: lanes[lane].append((start, -end, frame, name))
        for lane, events in lanes.items():
            thread = self.lanes.get(lane, f"thread {lane}")
            stack = []
            for start, minus_end, waited_for, name in sorted(events):
                end = -minus_end
                while stack and stack[-1][0] <= start: stack.pop()
                inside = stack[-1][1] if stack else UNNAMED
                stack.append((end, self.names[name]))
                i = max(0, bisect.bisect_right(begins, start) - 1)
                while i < len(order) and begins[i] < end:  # a stretch may cross into the next frames
                    f = self.frames[order[i]]
                    ms = (min(end, f["end"]) - max(start, f["start"])) / 1e6
                    if ms > 0:
                        f["parts"]["cpu", thread, self.names[name]] += ms
                        f["parts"]["cpu", thread, inside] -= ms
                        if self.names[name] == WAIT_FOR_GPU and ms > f.get("longest", 0.0): f["waited_for"], f["longest"] = waited_for, ms
                    i += 1
            for f in self.frames.values(): f["parts"]["cpu", thread, UNNAMED] += f["ms"]

    def summary(self):
        ms = [f["ms"] for f in self.frames.values()]
        gpu = [f["gpu"] for f in self.frames.values() if f["gpu"] is not None]
        keys = {k for f in self.frames.values() for k in f["parts"]}
        parts = {}
        for k in keys:
            values = [f["parts"].get(k, 0.0) for f in self.frames.values()]
            parts[k] = {"p50": share(values, 0.5), "p99": share(values, 0.99), "max": max(values), "mean": statistics.fmean(values)}
        whole = lambda v: {"p50": share(v, 0.5), "p99": share(v, 0.99), "max": max(v), "mean": statistics.fmean(v)} if v else None
        return {"frames": len(ms), "frame": whole(ms), "gpu": whole(gpu), "parts": parts, "counts": self.counts}


def share(values, part):
    return sorted(values)[int(part * (len(values) - 1))]


def label(key):
    side, thread, name = key
    return f"gpu   {name}" if side == "gpu" else f"{thread:7}{name}"


def flat(summary):
    return {**summary, "parts": {label(k): v for k, v in summary["parts"].items()}}


# --- the history ---

def history():
    Path(HISTORY).parent.mkdir(parents=True, exist_ok=True)
    db = sqlite3.connect(HISTORY, timeout=30)
    db.executescript("""
        CREATE TABLE IF NOT EXISTS runs (id INTEGER PRIMARY KEY, at TEXT, view TEXT, tag TEXT, sources TEXT, args TEXT, frames INTEGER,
                                         p50 REAL, p99 REAL, worst REAL, gpu50 REAL, gpu99 REAL, log BLOB);
        CREATE TABLE IF NOT EXISTS parts (run INTEGER, side TEXT, thread TEXT, name TEXT, p50 REAL, p99 REAL, worst REAL, mean REAL);
        CREATE INDEX IF NOT EXISTS parts_of_run ON parts (run);""")
    return db


def open_log(what):
    if Path(what).is_file(): return Log(Path(what).read_bytes())
    if not what.isdigit(): raise SystemExit(f"{what}: no such file")
    row = history().execute("SELECT log FROM runs WHERE id = ?", (int(what),)).fetchone()
    if not row: raise SystemExit(f"run {what} is not in the history")
    if row[0] is None: raise SystemExit(f"run {what}: its log was pruned; compare still has its numbers")
    return Log(zlib.decompress(row[0]))


def sources_of(build):
    """The commits a build folder is made from; + after one with changes not committed."""
    cache = Path(build) / "CMakeCache.txt" if build else None
    if not cache or not cache.is_file(): return ""
    found = []
    for folder in dict.fromkeys(re.findall(r"^(?:CMAKE_HOME_DIRECTORY|MONSTER_ENGINE_DIR):\w+=(.+)$", cache.read_text(errors="replace"), re.M)):
        git = lambda *a: subprocess.run(["git", "-C", folder, *a], capture_output=True, text=True, errors="replace").stdout.strip()
        found.append(f"{Path(folder).name} {git('rev-parse', '--short', 'HEAD')}{'+' if git('status', '--porcelain', '-uno') else ''}")
    return ", ".join(found)


def add_run(file, view, tag="", build="", args=""):
    if not Path(file).is_file(): raise SystemExit(f"{file}: no such file")
    data = Path(file).read_bytes()
    s = Log(data).summary() if data else {"frames": 0}
    if not s["frames"]: raise SystemExit(f"{file}: no whole frame in it")
    gpu = s["gpu"] or {"p50": None, "p99": None}
    now = datetime.datetime.now().isoformat(" ", "seconds")
    with history() as db:
        run = db.execute("INSERT INTO runs (at, view, tag, sources, args, frames, p50, p99, worst, gpu50, gpu99, log) VALUES (?,?,?,?,?,?,?,?,?,?,?,?)",
                         (now, view, tag, sources_of(build), args, s["frames"], s["frame"]["p50"], s["frame"]["p99"], s["frame"]["max"], gpu["p50"], gpu["p99"],
                          zlib.compress(data, 6))).lastrowid
        db.executemany("INSERT INTO parts VALUES (?,?,?,?,?,?,?,?)", [(run, *k, v["p50"], v["p99"], v["max"], v["mean"]) for k, v in s["parts"].items()])
        drop_oldest_logs(db)
    return run


def drop_oldest_logs(db):
    room = LOGS_MB * 1e6
    for run, size in db.execute("SELECT id, length(log) FROM runs WHERE log IS NOT NULL ORDER BY id DESC").fetchall():
        room -= size
        if room < 0: db.execute("UPDATE runs SET log = NULL WHERE id = ?", (run,))


# --- the commands: each returns what it found and prints it, or its JSON ---

def show(a):
    s = open_log(a.log).summary()
    if not s["frames"]: raise SystemExit("no whole frame in it")
    if a.json: return flat(s)
    line = lambda name, v: print(f"{name:44} {v['p50']:8.2f} {v['p99']:8.2f} {v['max']:8.2f} {v['mean']:8.2f}")
    print(f"{s['frames']} frames{'':33} {'p50':>8} {'p99':>8} {'max':>8} {'mean':>8}")
    line("frame", s["frame"])
    if s["gpu"]: line("gpu frame", s["gpu"])
    for k, v in sorted(s["parts"].items(), key=lambda kv: (kv[0][0] == "gpu", kv[0][1] != "main", kv[0][1], -kv[1]["mean"])):
        if v["p99"] >= a.least: line("  " + label(k), v)
    for name, n in s["counts"].items(): print(f"count {name}: {n:g}")


def slow(a):
    log = open_log(a.log)
    if not log.frames: raise SystemExit("no whole frame in it")
    usual = {k: v["p50"] for k, v in log.summary()["parts"].items()}
    over = lambda f, side: sorted(((ms - usual.get(k, 0.0), ms, label(k)) for k, ms in f["parts"].items() if side(k)), reverse=True)[:a.parts]
    found = []
    for n in sorted(log.frames, key=lambda n: -log.frames[n]["ms"])[:a.top]:
        f = log.frames[n]
        entry = {"frame": n, "ms": f["ms"], "gpu_ms": f["gpu"], "main_over_usual": over(f, lambda k: k[1] == "main"),
                 "other_threads_over_usual": over(f, lambda k: k[0] == "cpu" and k[1] != "main"), "waited_for_gpu_frame": f["waited_for"]}
        waited = log.frames.get(f["waited_for"])
        if waited: entry.update(that_frame_gpu_ms=waited["gpu"], that_frame_passes_over_usual=over(waited, lambda k: k[0] == "gpu"))
        found.append(entry)
    if a.json: return found
    text = lambda parts: ", ".join(f"{name.strip()} {ms:.2f} ({more:+.2f})" for more, ms, name in parts if more > 0.05) or "nothing over usual"
    print(f"usual frame {share([f['ms'] for f in log.frames.values()], 0.5):.2f} ms; in brackets, over the part's usual time")
    for e in found:
        print(f"\nframe {e['frame']}: {e['ms']:.2f} ms\n  main:    {text(e['main_over_usual'])}\n  others:  {text(e['other_threads_over_usual'])}")
        if "that_frame_gpu_ms" in e: print(f"  waited for the GPU of frame {e['waited_for_gpu_frame']} ({e['that_frame_gpu_ms'] or 0:.2f} ms): {text(e['that_frame_passes_over_usual'])}")


def compare(a):
    db = history()
    head = {r: db.execute("SELECT view, tag, sources, p50, p99, gpu50, gpu99 FROM runs WHERE id = ?", (r,)).fetchone() for r in (a.before, a.after)}
    if None in head.values(): raise SystemExit("not in the history: " + ", ".join(str(r) for r, h in head.items() if not h))
    parts = [{tuple(r[:3]): r[3:] for r in db.execute("SELECT side, thread, name, p50, p99 FROM parts WHERE run = ?", (r,))} for r in (a.before, a.after)]
    rows = [("frame", *head[a.before][3:5], *head[a.after][3:5]), ("gpu frame", *(v or 0.0 for v in head[a.before][5:]), *(v or 0.0 for v in head[a.after][5:]))]
    changed = [(label(k), *parts[0].get(k, (0.0, 0.0)), *parts[1].get(k, (0.0, 0.0))) for k in {*parts[0], *parts[1]}]
    rows += sorted((r for r in changed if max(abs(r[3] - r[1]), abs(r[4] - r[2])) >= a.least), key=lambda r: -abs(r[3] - r[1]))
    rises = lambda was, now: now - was > SLOWER_MS and now - was > SLOWER_SHARE * was
    slower = [r[0] for r in rows[:2] if rises(r[1], r[3]) or rises(r[2], r[4])]
    if a.json: return {"slower": slower, "rows": [dict(zip(("part", "p50_before", "p99_before", "p50_after", "p99_after"), r)) for r in rows]}
    for r, h in head.items(): print(f"{r}: {h[0]} {h[1]} [{h[2]}]")
    print(f"{'':44} {'p50':>16} {'':8} {'p99':>16}")
    for name, p50, p99, n50, n99 in rows: print(f"{name:44} {p50:7.2f} {n50:7.2f} {n50 - p50:+8.2f}  {p99:7.2f} {n99:7.2f} {n99 - p99:+8.2f}")
    print("SLOWER: " + ", ".join(slower) if slower else "not slower")
    return 1 if slower else 0


def runs(a):
    rows = history().execute("SELECT id, at, view, tag, frames, p50, p99, worst, gpu50, gpu99, sources, args FROM runs WHERE view LIKE ? AND tag LIKE ? ORDER BY id DESC LIMIT ?",
                             (f"%{a.view}%", f"%{a.tag}%", a.last)).fetchall()[::-1]
    names = ("id", "at", "view", "tag", "frames", "p50", "p99", "max", "gpu_p50", "gpu_p99", "sources", "args")
    if a.json: return [dict(zip(names, r)) for r in rows]
    for r in rows: print(f"{r[0]:4} {r[1]} {r[2]:16} {r[3]:14} {r[4]:5} frames  p50 {r[5]:6.2f}  p99 {r[6]:6.2f}  max {r[7]:6.2f}  gpu {r[8] or 0:6.2f} / {r[9] or 0:6.2f}  [{r[10]}] {r[11]}")


def add(a):
    run = add_run(a.log, a.view, a.tag, a.build, a.args)
    if a.json: return {"run": run}
    print(f"run {run}")


def prune(a):
    db = history()
    with db:
        n = db.execute("UPDATE runs SET log = NULL WHERE log IS NOT NULL AND (SELECT count(*) FROM runs r WHERE r.view = runs.view AND r.id > runs.id) >= ?", (a.keep,)).rowcount
    db.execute("VACUUM")
    if a.json: return {"pruned": n}
    print(f"{n} logs dropped")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = p.add_subparsers(required=True)

    def command(do, name, *positional, **options):
        c = commands.add_parser(name)
        for q in positional: c.add_argument(q, type=int if q in ("before", "after") else str)
        for o, default in options.items(): c.add_argument("--" + o, default=default, type=type(default))
        c.add_argument("--json", action="store_true")
        c.set_defaults(do=do)

    command(show, "show", "log", least=0.05)
    command(slow, "slow", "log", top=5, parts=5)
    command(add, "add", "log", view="", tag="", build="", args="")
    command(runs, "runs", view="", tag="", last=30)
    command(runs, "trend", "view", tag="", last=30)
    command(compare, "compare", "before", "after", least=0.1)
    command(prune, "prune", keep=20)
    a = p.parse_args()
    result = a.do(a)
    if a.json: print(json.dumps(result, indent=1))
    return result.get("slower") and 1 if a.json and isinstance(result, dict) else result if isinstance(result, int) else 0


if __name__ == "__main__":
    sys.exit(main())
