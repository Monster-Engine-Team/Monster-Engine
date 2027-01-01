"""Reads the engine's frame logs (SE_FRAME_LOG=<file>) and keeps a history of runs to compare.

  python tools/frame_log.py show run.sefl              where the time goes: usual frame, 99 % frame, worst
  python tools/frame_log.py slow run.sefl --top 5      the slowest frames: what each took more than usual, and which GPU frame it waited for
  python tools/frame_log.py passes run.sefl            each GPU pass: its time and what it was asked for (draws, triangles, target, uploads)
  python tools/frame_log.py memory run.sefl            who holds the video memory, and the RAM of a run with SE_MEMORY_LOG=1
  python tools/frame_log.py add run.sefl --view forest --tag base --build C:/build   into the history (prints the run's number)
  python tools/frame_log.py runs --view forest         what the history has
  python tools/frame_log.py compare 12 15              part by part; exit code 1 when the second is slower
  python tools/frame_log.py check 15                   against the runs of that view before it; exit code 1 when it is slower than they were
  python tools/frame_log.py timeline run.sefl out.json --slowest 3   those frames and their neighbours, to open in ui.perfetto.dev or chrome://tracing
  python tools/frame_log.py sql "SELECT view, min(p50) FROM runs GROUP BY view"   the history as a database: runs, parts
  python tools/frame_log.py trend forest               a view's runs in order of time
  python tools/frame_log.py prune --keep 20            the raw logs of the latest runs of each view stay; the numbers of all do

show, slow, passes and memory take a file or a run's number. --json after any of them: the same as data.
Times are in ms. A CPU part's time is its own, without the parts inside it; "(unnamed)" is what no part covers.
"""
import argparse, bisect, collections, datetime, json, os, re, sqlite3, statistics, struct, subprocess, sys, zlib
from pathlib import Path

HISTORY = os.environ.get("SE_PERF_HISTORY", "C:/dev/_build/perf_history/history.db")
MAGIC, VERSIONS = 0x4C464553, (1, 2)
EVENT = struct.Struct("<qIIfHBB")  # FrameLog.cpp's Event: start, took, frame, value, name, lane, kind
NAME, THREAD, FRAME, CPU, GPU, GPU_FRAME, COUNT, NOTE = range(8)
TIMING_STARTS = "timing starts"  # a count: the frames before it are not measured
WAIT_FOR_GPU = "vk: wait for the GPU"
UNNAMED = "(unnamed)"
LOGS_MB = 300  # raw logs kept in the history: the oldest go first, their numbers stay
MAIN_THREADS = ("main", "vulkan")  # the others idle most of the time: what they do not name is no news
MEMORY = ("VRAM: ", "RAM: ")  # counts that are a state, not a frame's work
LOOK_STARTS = ("RAM: MB of the process", "VRAM: MB used")  # what a look at the memory writes first
SLOWER_MS, SLOWER_SHARE = 0.3, 0.05  # compare: a rise has to pass both


class Log:
    """frames: number -> {ms, start, parts {(side, thread, name): ms}, gpu ms or None, waited_for: GPU frame or None}"""

    def __init__(self, data):
        if len(data) < 8 or struct.unpack_from("<I", data)[0] != MAGIC or struct.unpack_from("<I", data, 4)[0] not in VERSIONS: raise SystemExit("not a frame log of this version")
        self.names, self.lanes, starts, cpu, gpu, whole, counts, notes = {}, {}, [], [], [], {}, [], []
        at, first = 8, 0
        while at + EVENT.size <= len(data):
            start, took, frame, value, name, lane, kind = EVENT.unpack_from(data, at)
            at += EVENT.size
            if kind in (NAME, THREAD):
                text = data[at:at + took].decode("utf-8", "replace")
                (self.names if kind == NAME else self.lanes)[name if kind == NAME else lane] = text
                at += (took + EVENT.size - 1) // EVENT.size * EVENT.size
            elif kind == FRAME: starts.append((start, frame))
            elif kind == CPU: cpu.append((start, start + took, frame, name, lane, int(value) - 1))
            elif kind == GPU: gpu.append((frame, name, took / 1e6))
            elif kind == GPU_FRAME: whole[frame] = took / 1e6
            elif kind == COUNT:
                if self.names.get(name) == TIMING_STARTS: first = frame
                else: counts.append((frame, took, name, value))
            elif kind == NOTE: notes.append((start, self.names[name], value))
        self.frames = {}
        for (start, frame), (end, following) in zip(starts, starts[1:]):
            if following == frame + 1 and frame > first:
                self.frames[frame] = {"ms": (end - start) / 1e6, "start": start, "end": end, "parts": collections.Counter(), "gpu": whole.get(frame), "waited_for": None,
                                      "asked": collections.Counter(), "notes": [], "numbered": []}
        self.stretches, self.gpu_stretches = cpu, gpu
        self._gpu(gpu)
        self._cpu(cpu)
        self._counts(counts, notes)

    def _gpu(self, gpu):
        for frame, name, ms in gpu:
            if frame in self.frames: self.frames[frame]["parts"]["gpu", "", self.names[name]] += ms
        for f in self.frames.values():
            named = sum(ms for (side, _, _), ms in f["parts"].items() if side == "gpu")
            if f["gpu"] is not None and named > 0.0: f["parts"]["gpu", "", UNNAMED] = max(0.0, f["gpu"] - named)  # (the last frames' passes never came)

    def _counts(self, counts, notes):
        """asked: (owner, name) -> sum in the frame; memory: the last look at each; sums: over the run"""
        self.memory, self.sums = {}, collections.Counter()
        for frame, owner, name, value in counts:
            key = (self.names[owner - 1] if owner else "", self.names[name])
            if key[1].startswith(MEMORY):
                if key[1] in LOOK_STARTS and not owner:  # (a run that ends on the frame of a look takes two in it: the second alone counts)
                    self.memory = {k: v for k, v in self.memory.items() if v[0] != frame or k[1].split(":")[0] != key[1].split(":")[0]}
                if key not in self.memory or self.memory[key][0] <= frame: self.memory[key] = (frame, value + (self.memory[key][1] if key in self.memory and self.memory[key][0] == frame else 0.0))
                continue
            if frame in self.frames:
                asked = self.frames[frame]["asked"]
                # Occlusion can revisit the same pass. Work adds up, target dimensions do not.
                if key[1] in ("target width", "target height"): asked[key] = max(asked[key], value)
                else: asked[key] += value
            if not key[0]: self.sums[key[1]] += value
        # (who no longer holds any is not in the last look)
        last = {name: max(f for (_, n), (f, _) in self.memory.items() if n == name) for _, name in self.memory}
        self.memory = {k: v for k, (f, v) in self.memory.items() if f == last[k[1]]}
        order = sorted(self.frames)
        begins = [self.frames[n]["start"] for n in order]
        for at, text, value in notes:
            i = bisect.bisect_right(begins, at) - 1
            if i >= 0 and at < self.frames[order[i]]["end"]: self.frames[order[i]]["notes"].append((text, value))

    def _cpu(self, cpu):
        order = sorted(self.frames)
        begins = [self.frames[n]["start"] for n in order]
        lanes = collections.defaultdict(list)
        for start, end, frame, name, lane, which in cpu: lanes[lane].append((start, -end, frame, name, which))
        for lane, events in lanes.items():
            thread = self.lanes.get(lane, f"thread {lane}")
            stack = []
            for start, minus_end, waited_for, name, which in sorted(events):
                end = -minus_end
                while stack and stack[-1][0] <= start: stack.pop()
                inside = stack[-1][1] if stack else UNNAMED
                stack.append((end, self.names[name]))
                i = max(0, bisect.bisect_right(begins, start) - 1)
                if which >= 0 and order: self.frames[order[i]]["numbered"].append(((end - start) / 1e6, f"{self.names[name]} {which}"))
                while i < len(order) and begins[i] < end:  # a stretch may cross into the next frames
                    f = self.frames[order[i]]
                    ms = (min(end, f["end"]) - max(start, f["start"])) / 1e6
                    if ms > 0:
                        f["parts"]["cpu", thread, self.names[name]] += ms
                        f["parts"]["cpu", thread, inside] -= ms
                        # This interval includes the GL call nested under it. Keep the total
                        # separate from the exclusive CPU breakdown so time is not counted twice.
                        if self.names[name] == "vk: wait for an answer": f["answer_ms"] = f.get("answer_ms", 0.0) + ms
                        if self.names[name] == WAIT_FOR_GPU and ms > f.get("longest", 0.0): f["waited_for"], f["longest"] = waited_for, ms
                    i += 1
            for f in self.frames.values():
                if thread in MAIN_THREADS: f["parts"]["cpu", thread, UNNAMED] += f["ms"]
                else: f["parts"].pop(("cpu", thread, UNNAMED), None)

    def summary(self):
        ms = [f["ms"] for f in self.frames.values()]
        gpu = [f["gpu"] for f in self.frames.values() if f["gpu"] is not None]
        keys = {k for f in self.frames.values() for k in f["parts"]}
        parts = {}
        for k in keys:
            values = [f["parts"].get(k, 0.0) for f in self.frames.values()]
            parts[k] = {"p50": share(values, 0.5), "p90": share(values, 0.9), "p99": share(values, 0.99), "max": max(values), "mean": statistics.fmean(values)}
        whole = lambda v: {"p50": share(v, 0.5), "p90": share(v, 0.9), "p99": share(v, 0.99), "max": max(v), "mean": statistics.fmean(v)} if v else None
        waits = [f.get("answer_ms", 0.0) for f in self.frames.values()]
        return {"frames": len(ms), "answer_wait": whole(waits) if any(waits) else None, "frame": whole(ms), "gpu": whole(gpu), "parts": parts, "counts": dict(self.sums), "asked": self.asked()}

    def asked(self):
        keys = {k for f in self.frames.values() for k in f["asked"]}
        found = {}
        for k in keys:
            values = [f["asked"].get(k, 0.0) for f in self.frames.values()]
            found[k] = {"p50": share(values, 0.5), "p90": share(values, 0.9), "p99": share(values, 0.99), "max": max(values), "mean": statistics.fmean(values)}
        return found


def share(values, part):
    return sorted(values)[int(part * (len(values) - 1))]


def label(key):
    side, thread, name = key
    name = re.sub(r"^(se|loco)::", "", name)
    if side == "count": return f"count {re.sub(r'^(se|loco)::', '', thread) + ': ' if thread else ''}{name}"
    return f"gpu   {name}" if side == "gpu" else f"{thread:7}{name}"


def flat(summary):
    return {**summary, "parts": {label(k): v for k, v in summary["parts"].items()}, "asked": {label(("count", *k)): v for k, v in summary["asked"].items()}}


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
        db.executemany("INSERT INTO parts VALUES (?,?,?,?,?,?,?,?)", [(run, "count", *k, v["p50"], v["p99"], v["max"], v["mean"]) for k, v in s["asked"].items()])
        drop_oldest_logs(db)
    return run


def drop_oldest_logs(db):
    room = LOGS_MB * 1e6
    for run, size in db.execute("SELECT id, length(log) FROM runs WHERE log IS NOT NULL ORDER BY id DESC").fetchall():
        room -= size
        if room < 0: db.execute("UPDATE runs SET log = NULL WHERE id = ?", (run,))


def tell_crowded(log, run=""):
    """Past what the system gives the game of the card's memory, some of it lies in the RAM, and a few passes take many times as long."""
    for counter in ("GPU marks dropped", "GPU marks not ready", "Vulkan timestamps dropped", "Vulkan statistics dropped", "Vulkan occlusion slots dropped"):
        if log.sums[counter]:
            print(f"{run}{': ' if run else ''}INCOMPLETE GPU DATA: {counter} = {log.sums[counter]:g}")
    used, room = (log.memory.get(("", f"VRAM: MB {what}"), 0.0) for what in ("used", "there is room for"))
    if room and used > room: print(f"{run}{': ' if run else ''}TIMES DO NOT COUNT: the game held {used:.0f} MB of the card's memory, {room:.0f} were free for it; close what holds the rest")


def tell_crowded_runs(db, *runs):
    for run in runs:
        log = db.execute("SELECT log FROM runs WHERE id = ?", (run,)).fetchone()[0]
        if log: tell_crowded(Log(zlib.decompress(log)), f"run {run}")


# --- the commands: each returns what it found and prints it, or its JSON ---

def show(a):
    log = open_log(a.log)
    s = log.summary()
    if not s["frames"]: raise SystemExit("no whole frame in it")
    if a.json: return flat(s)
    tell_crowded(log)
    line = lambda name, v: print(f"{name:44} {v['p50']:8.2f} {v['p90']:8.2f} {v['p99']:8.2f} {v['max']:8.2f} {v['mean']:8.2f}")
    print(f"{s['frames']} frames{'':33} {'p50':>8} {'p90':>8} {'p99':>8} {'max':>8} {'mean':>8}")
    line("frame", s["frame"])
    if s["gpu"]: line("gpu frame", s["gpu"])
    if s["answer_wait"]: line("vk: wait for an answer (inclusive)", s["answer_wait"])
    for k, v in sorted(s["parts"].items(), key=lambda kv: (kv[0][0] == "gpu", kv[0][1] != "main", kv[0][1], -kv[1]["mean"])):
        if v["p99"] >= a.least: line("  " + label(k), v)
    for (owner, name), v in sorted(s["asked"].items()):
        if not owner: line("count " + name, v)


def passes(a):
    log = open_log(a.log)
    s = log.summary()
    names = sorted({k[2] for k in s["parts"] if k[0] == "gpu"} | {k[0] for k in s["asked"] if k[0]}, key=lambda n: -s["parts"].get(("gpu", "", n), {"mean": 0.0})["mean"])
    at = lambda n, what: s["asked"].get((n, what), {"mean": 0.0})["mean"]
    rows = [{"pass": n, "gpu_ms": s["parts"].get(("gpu", "", n), {"mean": 0.0})["mean"], "gpu_p99": s["parts"].get(("gpu", "", n), {"p99": 0.0})["p99"],
             "worker_ms": s["parts"].get(("cpu", "vulkan", n), {"mean": 0.0})["mean"], **{k[1]: v["mean"] for k, v in s["asked"].items() if k[0] == n}} for n in names]
    if a.json: return {"passes": rows}
    detail = any(k[1].startswith("gpu: ") for k in s["asked"])
    print(f"means a frame, {s['frames']} frames" + ("" if detail else "; SE_FRAME_DETAIL=1 adds what the GPU counts"))
    print(f"{'pass':30} {'gpu ms':>7} {'p99':>7} {'cpu ms':>7} {'draws':>7} {'by gpu':>7} {'compute':>7} {'k tris':>8} {'target':>10} {'uploads':>7} {'KB up':>8}" +
          (f" {'k prims':>9} {'k drawn':>9} {'k pixels':>9} {'k compute':>10}" if detail else ""))
    for r in rows:
        n = r["pass"]
        if r["gpu_ms"] < a.least and r["worker_ms"] < a.least: continue
        most = lambda what: s["asked"].get((n, what), {"max": 0.0})["max"]
        print(f"{n[:30]:30} {r['gpu_ms']:7.2f} {r['gpu_p99']:7.2f} {r['worker_ms']:7.3f} {at(n, 'draws'):7.0f} {at(n, 'draws the GPU sizes'):7.0f} {at(n, 'dispatches'):7.0f} "
              f"{at(n, 'triangles') / 1e3:8.1f} {most('target width'):5.0f}x{most('target height'):<4.0f} {at(n, 'uploads'):7.0f} {at(n, 'KB uploaded'):8.1f}" +
              (f" {at(n, 'gpu: primitives') / 1e3:9.1f} {at(n, 'gpu: primitives drawn') / 1e3:9.1f} {at(n, 'gpu: pixels shaded') / 1e3:9.1f} {at(n, 'gpu: compute invocations') / 1e3:10.1f}" if detail else ""))


def memory(a):
    held = open_log(a.log).memory
    if a.json: return {"memory": [{"owner": o, "what": n, "value": v} for (o, n), v in sorted(held.items())]}
    for (owner, name), v in sorted(held.items()):
        if not owner: print(f"{name:32} {v:9.1f}")
    for kind, pieces in (("VRAM: MB held", "VRAM: pieces held"), ("RAM: MB held", "RAM: blocks held")):
        rows = sorted(((v, o) for (o, n), v in held.items() if n == kind), reverse=True)
        if not rows: continue
        print(f"\n{kind}: {sum(v for v, _ in rows):.1f} in all")
        for v, o in rows[:a.top]: print(f"  {v:9.1f} {held.get((o, pieces), 0):8.0f}x  {o}")


def more_asked(f, usual):
    """What was asked for at least half as much again as usual, the largest rises first: (how many times, now, usual, what)."""
    rises = [(now / max(usual.get(k, 0.0), 1.0), now, usual.get(k, 0.0), label(("count", *k))[6:]) for k, now in f["asked"].items()
             if now > 1.5 * usual.get(k, 0.0) + 1.0 and not k[1].startswith(("target ", "barriers", "heap: KB")) and (k[1] != "heap: allocations" or now > 1000)]
    return sorted(rises, reverse=True)[:6]


def slow(a):
    log = open_log(a.log)
    if not log.frames: raise SystemExit("no whole frame in it")
    usual = {k: v["p50"] for k, v in log.summary()["parts"].items()}
    over = lambda f, side: sorted(((ms - usual.get(k, 0.0), ms, label(k)) for k, ms in f["parts"].items() if side(k)), reverse=True)[:a.parts]
    usual_asked = {k: v["p50"] for k, v in log.asked().items()}
    found = []
    for n in sorted(log.frames, key=lambda n: -log.frames[n]["ms"])[:a.top]:
        f = log.frames[n]
        entry = {"frame": n, "ms": f["ms"], "gpu_ms": f["gpu"], "main_over_usual": over(f, lambda k: k[1] == "main"),
                 "other_threads_over_usual": over(f, lambda k: k[0] == "cpu" and k[1] != "main"), "waited_for_gpu_frame": f["waited_for"], "happened": f["notes"], "longest_numbered": sorted(f["numbered"], reverse=True)[:3], "asked_over_usual": more_asked(f, usual_asked)}
        waited = log.frames.get(f["waited_for"])
        if waited: entry.update(that_frame_gpu_ms=waited["gpu"], that_frame_passes_over_usual=over(waited, lambda k: k[0] == "gpu"), that_frame_happened=waited["notes"],
                                 that_frame_asked_over_usual=more_asked(waited, usual_asked))
        found.append(entry)
    if a.json: return found
    text = lambda parts: ", ".join(f"{re.sub('^(main|gpu) +', '', name)} {ms:.2f} ({more:+.2f})" for more, ms, name in parts if more > 0.05) or "nothing over usual"
    print(f"usual frame {share([f['ms'] for f in log.frames.values()], 0.5):.2f} ms; in brackets, over the part's usual time")
    for e in found:
        print(f"\nframe {e['frame']}: {e['ms']:.2f} ms\n  main:    {text(e['main_over_usual'])}\n  others:  {text(e['other_threads_over_usual'])}")
        tell(e["happened"], e["asked_over_usual"])
        if e["longest_numbered"]: print("  longest: " + ", ".join(f"{name} {ms:.2f}" for ms, name in e["longest_numbered"]))
        if "that_frame_gpu_ms" in e:
            print(f"  waited for the GPU of frame {e['waited_for_gpu_frame']} ({e['that_frame_gpu_ms'] or 0:.2f} ms): {text(e['that_frame_passes_over_usual'])}")
            tell(e["that_frame_happened"], e["that_frame_asked_over_usual"])


def tell(happened, asked):
    if happened: print("  happened: " + "; ".join(f"{text} ({value:.1f} MB)" if value else text for text, value in happened[:8]) + (f" and {len(happened) - 8} more" if len(happened) > 8 else ""))
    if asked: print("  asked for more: " + ", ".join(f"{what} {now:.0f} (usually {was:.0f})" for _, now, was, what in asked))


def compare(a):
    db = history()
    head = {r: db.execute("SELECT view, tag, sources, p50, p99, gpu50, gpu99 FROM runs WHERE id = ?", (r,)).fetchone() for r in (a.before, a.after)}
    if None in head.values(): raise SystemExit("not in the history: " + ", ".join(str(r) for r, h in head.items() if not h))
    parts = [{tuple(r[:3]): r[3:] for r in db.execute("SELECT side, thread, name, p50, p99 FROM parts WHERE run = ?", (r,))} for r in (a.before, a.after)]
    rows = [("frame", *head[a.before][3:5], *head[a.after][3:5]), ("gpu frame", *(v or 0.0 for v in head[a.before][5:]), *(v or 0.0 for v in head[a.after][5:]))]
    side_by_side = lambda k: (label(k), *parts[0].get(k, (0.0, 0.0)), *parts[1].get(k, (0.0, 0.0)))
    changed = [side_by_side(k) for k in {*parts[0], *parts[1]} if k[0] != "count"]
    rows += sorted((r for r in changed if max(abs(r[3] - r[1]), abs(r[4] - r[2])) >= a.least), key=lambda r: -abs(r[3] - r[1]))
    if any(k[0] == "count" for k in parts[0]):  # (a run from before the counts has none to compare)
        differ = lambda r: abs(r[3] - r[1]) > max(1.0, 0.1 * abs(r[1]))
        rows += sorted(filter(differ, (side_by_side(k) for k in {*parts[0], *parts[1]} if k[0] == "count")), key=lambda r: -abs(r[3] - r[1]) / max(abs(r[1]), 1.0))[:a.counts]
    rises = lambda was, now: now - was > SLOWER_MS and now - was > SLOWER_SHARE * was
    slower = [r[0] for r in rows[:2] if rises(r[1], r[3]) or rises(r[2], r[4])]
    if a.json: return {"slower": slower, "rows": [dict(zip(("part", "p50_before", "p99_before", "p50_after", "p99_after"), r)) for r in rows]}
    for r, h in head.items(): print(f"{r}: {h[0]} {h[1]} [{h[2]}]")
    tell_crowded_runs(db, a.before, a.after)
    print(f"{'':44} {'p50':>16} {'':8} {'p99':>16}")
    for name, p50, p99, n50, n99 in rows: print(f"{name:44} {p50:7.2f} {n50:7.2f} {n50 - p50:+8.2f}  {p99:7.2f} {n99:7.2f} {n99 - p99:+8.2f}")
    print("SLOWER: " + ", ".join(slower) if slower else "not slower")
    return 1 if slower else 0


def check(a):
    db = history()
    run = db.execute("SELECT view, args, p50, p99, gpu50 FROM runs WHERE id = ?", (a.run,)).fetchone()
    if not run: raise SystemExit(f"run {a.run} is not in the history")
    if not a.json: tell_crowded_runs(db, a.run)
    view, args, *now = run
    earlier = db.execute("SELECT id, p50, p99, gpu50 FROM runs WHERE view = ? AND args = ? AND id < ? ORDER BY id DESC LIMIT ?", (view, args, a.run, a.last)).fetchall()
    if not earlier:
        if a.json: return {"slower": [], "against": []}
        print(f"{view}: the first run of its kind, nothing to check it against")
        return 0
    slower = []
    for i, name in enumerate(("p50", "p99", "gpu p50")):
        before = [r[i + 1] for r in earlier if r[i + 1] is not None]
        if not before or now[i] is None: continue
        usual = statistics.median(before)
        if now[i] - usual > SLOWER_MS and now[i] - usual > SLOWER_SHARE * usual: slower.append({"what": name, "usual": usual, "now": now[i]})
    if a.json: return {"slower": slower, "against": [r[0] for r in earlier]}
    for s in slower: print(f"SLOWER {view}: {s['what']} {s['now']:.2f} ms, usually {s['usual']:.2f} (compare {earlier[0][0]} {a.run} says where)")
    if not slower: print(f"{view}: no slower than its {len(earlier)} runs before")
    return 1 if slower else 0


def timeline(a):
    log = open_log(a.log)
    if not log.frames: raise SystemExit("no whole frame in it")
    wanted = set()
    for n in sorted(log.frames, key=lambda n: -log.frames[n]["ms"])[:a.slowest]: wanted |= {m for m in range(n - 3, n + 2) if m in log.frames}
    spans = [(log.frames[n]["start"], log.frames[n]["end"]) for n in wanted]
    zero = min(s for s, _ in spans)
    events = [{"ph": "X", "pid": 1, "tid": 1000, "name": f"frame {n}", "ts": (log.frames[n]["start"] - zero) / 1e3, "dur": log.frames[n]["ms"] * 1e3} for n in sorted(wanted)]
    for start, end, frame, name, lane, which in log.stretches:
        if any(start < e and end > s for s, e in spans):
            events.append({"ph": "X", "pid": 1, "tid": lane, "name": log.names[name] + (f" {which}" if which >= 0 else ""), "ts": (start - zero) / 1e3, "dur": (end - start) / 1e3})
    at = {n: (log.frames[n]["start"] - zero) / 1e3 for n in wanted}  # (the log has a pass's length, not its start: laid one after the other from its frame's)
    for frame, name, ms in log.gpu_stretches:
        if frame not in at: continue
        events.append({"ph": "X", "pid": 2, "tid": frame % 4, "name": log.names[name], "ts": at[frame], "dur": ms * 1e3, "args": {"frame": frame}})
        at[frame] += ms * 1e3
    titles = [(1, 1000, "frames")] + [(1, lane, name) for lane, name in log.lanes.items()] + [(2, i, f"GPU frames, one in four ({i})") for i in range(4)]
    events += [{"ph": "M", "pid": p, "tid": t, "name": "thread_name", "args": {"name": name}} for p, t, name in titles]
    Path(a.out).write_text(json.dumps({"traceEvents": events}))
    if a.json: return {"events": len(events), "frames": sorted(wanted)}
    print(f"{len(events)} events of {len(wanted)} frames in {a.out}")


def sql(a):
    db = sqlite3.connect(f"file:{Path(HISTORY).as_posix()}?mode=ro", uri=True)
    cursor = db.execute(a.query)
    names = [c[0] for c in cursor.description]
    rows = [dict(zip(names, (f"{len(v)} bytes" if isinstance(v, bytes) else v for v in r))) for r in cursor.fetchmany(a.last)]
    if a.json: return {"rows": rows}
    print("\t".join(names))
    for r in rows: print("\t".join(f"{v:.2f}" if isinstance(v, float) else str(v) for v in r.values()))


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
        for q in positional: c.add_argument(q, type=int if q in ("before", "after", "run") else str)
        for o, default in options.items(): c.add_argument("--" + o, default=default, type=type(default))
        c.add_argument("--json", action="store_true")
        c.set_defaults(do=do)

    command(show, "show", "log", least=0.05)
    command(slow, "slow", "log", top=5, parts=5)
    command(passes, "passes", "log", least=0.01)
    command(memory, "memory", "log", top=30)
    command(add, "add", "log", view="", tag="", build="", args="")
    command(runs, "runs", view="", tag="", last=30)
    command(runs, "trend", "view", tag="", last=30)
    command(compare, "compare", "before", "after", least=0.1, counts=12)
    command(check, "check", "run", last=5)
    command(timeline, "timeline", "log", "out", slowest=3)
    command(sql, "sql", "query", last=200)
    command(prune, "prune", keep=20)
    a = p.parse_args()
    result = a.do(a)
    if a.json: print(json.dumps(result, indent=1))
    return result.get("slower") and 1 if a.json and isinstance(result, dict) else result if isinstance(result, int) else 0


if __name__ == "__main__":
    sys.exit(main())
