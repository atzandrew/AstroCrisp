#!/usr/bin/env python3
"""Where the time of each picture goes, from macOS's own kernel trace with the marks of kext/astro_trace.hpp in it.

On the Astro, as root, while something moves:
  ktrace dump -f S0x0140,S0x05f0,S0x010c -T 5 /tmp/a.ktrace; ktrace trace -t -N -R /tmp/a.ktrace | gzip > a.txt.gz
Then: report.py a.txt.gz [--timeline FROM_MS TO_MS] [--chrome OUT.json]   (OUT.json is for ui.perfetto.dev)"""
import argparse, bisect, gzip, json, re, sys
from collections import defaultdict

HZ = 13000.0  # ticks of the clock in a millisecond
MARKS = {1: "swap", 2: "draw", 3: "panel", 4: "job", 5: "shown", 6: "submit"}
LINE = re.compile(r"^(\d+)\s+[\d.]+(?:\([\d.]+\))?\s+([0-9a-f]+)\s+([0-9a-f]+)\s+([0-9a-f]+)\s+([0-9a-f]+)\s+([0-9a-f]+)\s+([0-9a-f]+)\s+(\d+)\(\w+\)\s+(.*?)\s*$")


def read(path):
    """Events, runs of threads on cores, names"""
    events, names, runs, on = [], {}, defaultdict(list), {}
    start = None
    for line in (gzip.open(path, "rt", errors="replace") if path.endswith(".gz") else open(path, errors="replace")):
        m = LINE.match(line)
        if not m: continue
        start = start if start is not None else int(m[1])
        t = (int(m[1]) - start) / HZ
        code, args, tid, cpu = int(m[2], 16), [int(m[i], 16) for i in range(3, 7)], m[7], int(m[8])
        names.setdefault(tid, m[9])
        if code in (0x1400000, 0x1400008):  # another thread gets the core
            if cpu in on: runs[on[cpu][0]].append((on[cpu][1], t))
            on[cpu] = ("%x" % args[1], t)
        elif code >> 16 == 0x5F0:
            events.append((t, MARKS.get((code & 0xFFFF) >> 2, "?"), code & 3, args, tid))
        elif code & ~3 == 0x10C017C and code & 1:  # mk_timer_arm_leeway
            events.append((t, "timer", 0, [(args[2] - start) / HZ, args[0]], tid))
    return start, events, runs, names


def spans(events, what):
    """(begin, end, arguments at the begin, at the end, thread)"""
    is_open, out = {}, []
    for t, name, kind, args, tid in events:
        if name != what: continue
        if kind == 1: is_open[tid if what in ("job", "panel", "submit") else 0] = (t, args, tid)
        elif kind == 2:
            b = is_open.pop(tid if what in ("job", "panel", "submit") else 0, None)
            if b: out.append((b[0], t, b[1], args, tid))
    return out


def union(parts):
    out = []
    for a, b in sorted(parts):
        if out and a <= out[-1][1]: out[-1][1] = max(b, out[-1][1])
        else: out.append([a, b])
    return out


class Cover:
    """How much of [a, b] is covered by a set of spans"""
    def __init__(self, parts):
        self.parts = union(parts); self.begins = [p[0] for p in self.parts]
    def within(self, a, b):
        i, n = max(bisect.bisect_right(self.begins, a) - 1, 0), 0.0
        while i < len(self.parts) and self.parts[i][0] < b:
            n += max(0.0, min(b, self.parts[i][1]) - max(a, self.parts[i][0])); i += 1
        return n


def pct(v, p): return sorted(v)[min(len(v) - 1, int(len(v) * p / 100))] if v else 0.0


def main():
    ap = argparse.ArgumentParser(); ap.add_argument("trace"); ap.add_argument("--timeline", nargs=2, type=float); ap.add_argument("--chrome")
    o = ap.parse_args()
    start, events, runs, names = read(o.trace)
    name = lambda tid: re.sub(r"\(\d+\)$", "", names.get(tid, "?"))
    swaps, draws, panels, jobs, submits = (spans(events, w) for w in ("swap", "draw", "panel", "job", "submit"))
    length = max([r[1] for v in runs.values() for r in v] or [0])
    if len(swaps) < 3: sys.exit("no pictures in this trace of %.0f ms (%d submits)" % (length, len(submits)))
    ws = lambda tid: name(tid) == "WindowServer"
    main_thread = max({s[4] for s in swaps}, key=lambda t: sum(s[4] == t for s in swaps))
    shown = [s for s in swaps if s[3][0] == 1]
    ends = [d[1] for d in draws if d[3][0]]  # handed to the panel
    period = [b - a for a, b in zip(ends, ends[1:])]
    span = ends[-1] - ends[0]
    if len({s[2][2] for s in swaps}) > 1:  # two ways of swapping in one trace (the third argument of the mark): their pictures apart
        for way in sorted({s[2][2] for s in swaps}):
            its = [(b[1] - a[1]) for a, b in zip(draws, draws[1:]) if way == _way(swaps, a[0]) == _way(swaps, b[0])]
            print("way %d: %d pictures, %.1f a second, median %.1f ms, 90%% %.1f" % (way, len(its), 1e3 * len(its) / sum(its), pct(its, 50), pct(its, 90)))
    print("%.0f ms, %d swaps, %d shown: %.1f pictures/s" % (length, len(swaps), len(shown), (len(ends) - 1) / span * 1e3))
    print("time from picture to picture, ms: median %.1f, 90%% %.1f, 99%% %.1f, longest %.1f" % (pct(period, 50), pct(period, 90), pct(period, 99), max(period)))
    edges = [0, 14, 18, 23, 28, 35, 52, 100, 1e9]
    print("  " + "  ".join("%s-%s: %d" % (a, b if b < 1e8 else "", sum(a <= p < b for p in period)) for a, b in zip(edges, edges[1:])))
    bad = [s for s in submits if s[3][0]]
    if bad: print("submits refused: %d, first with %x" % (len(bad), bad[0][3][0]))

    cpu_main, cpu_ws = Cover(runs[main_thread]), Cover([r for t in runs if ws(t) for r in runs[t]])
    gpu_ws, gpu_all = Cover([j[:2] for j in jobs if ws(j[4])]), Cover([j[:2] for j in jobs])
    rows = defaultdict(list)
    for a, b in zip(shown, shown[1:]):
        begin, swap, end = a[1], b[0], b[1]
        if end - begin > 60: continue  # nothing moved, or a pause (below)
        busy = [r for r in runs[main_thread] if r[0] > begin + 0.3 and r[1] < swap + 0.5 and r[1] - r[0] > 0.8]
        work = busy[0][0] if busy else swap
        rows["1 last swap's end -> WindowServer begins"].append(work - begin)
        rows["2 begins -> swap"].append(swap - work)
        rows["3 swap -> it returns"].append(end - swap)
        rows["  main thread on a core"].append(cpu_main.within(begin, end))
        rows["  any WindowServer thread on a core"].append(cpu_ws.within(begin, end))
        rows["  GPU at work for WindowServer"].append(gpu_ws.within(begin, end))
        rows["  GPU at work for others"].append(gpu_all.within(begin, end) - gpu_ws.within(begin, end))
        rows["  GPU before the swap"].append(gpu_all.within(begin, swap))
        rows["  neither WindowServer nor GPU"].append(idle(cpu_ws, gpu_all, begin, end))
    print("\nper picture, ms                                median    90%   mean")
    for k in sorted(rows, key=lambda k: (k[0] == " ", k if k[0] != " " else "")):
        v = rows[k]; print("  %-44s %6.2f %6.2f %6.2f" % (k, pct(v, 50), pct(v, 90), sum(v) / len(v)))

    n = len(shown)
    print("\nGPU jobs                        per picture    ms per picture   longest ms")
    by = defaultdict(list)
    for j in jobs: by[name(j[4]), "pixels" if j[2][0] == 0 else "vertices, compute"].append(j[1] - j[0])
    for k, v in sorted(by.items(), key=lambda x: -sum(x[1])): print("  %-30s %8.1f %16.2f %12.2f" % (" ".join(k)[:30], len(v) / n, sum(v) / n, max(v)))
    print("\nthreads on a core                ms per picture   times per picture")
    for tid, v in sorted(((t, v) for t, v in runs.items() if name(t) != "kernel_task" or sum(b - a for a, b in v) < length * .5), key=lambda x: -sum(b - a for a, b in x[1]))[:14]:
        print("  %-30s %15.2f %12.1f%s" % (name(tid)[:22] + " " + tid, sum(b - a for a, b in v) / n, len(v) / n, "  <- swaps" if tid == main_thread else ""))

    long = [(p, a) for p, a in zip(period, ends) if p > 40]
    if long: print("\npauses over 40 ms: %d, %.0f ms in all" % (len(long), sum(p for p, _ in long)))
    for p, a in long[:8]:
        who = sorted(((sum(max(0, min(y, a + p) - max(x, a)) for x, y in v), t) for t, v in runs.items() if name(t) != "kernel_task"), reverse=True)[:4]
        timers = [e for e in events if e[1] == "timer" and e[4] == main_thread and a <= e[0] <= a + p]
        print("  at %.0f: %.0f ms; submits %d, GPU %.1f ms, main thread's timers set %d; on cores: %s" % (a, p, sum(a < s[0] < a + p for s in submits), gpu_all.within(a, a + p), len(timers), ", ".join("%s %s %.1f" % (name(t), t, w) for w, t in who)))

    if o.timeline:
        lo, hi = o.timeline; out = []
        for tid, v in runs.items():
            for a, b in v:
                if lo <= a < hi and b - a > .15 and name(tid) != "kernel_task": out.append((a, "%-24s ran %.2f" % (name(tid)[:16] + " " + tid, b - a)))
        for label, v in (("GPU", jobs), ("  swap", swaps), ("  draw", draws), ("  panel", panels)):
            out += [(a, "%s %.2f%s" % (label, b - a, " " + name(t) + (" pixels" if x[0] == 0 else " others") if label == "GPU" else "")) for a, b, x, y, t in v if lo <= a < hi]
        out += [(t, "  main sets a timer for %.2f (in %.2f)" % (a[0], a[0] - t)) for t, w, k, a, tid in events if w == "timer" and tid == main_thread and lo <= t < hi]
        out += [(t, "  reported as shown at %.2f (%.2f ago)" % ((a[0] - start) / HZ, (a[1] - a[0]) / HZ)) for t, w, k, a, tid in events if w == "shown" and lo <= t < hi]
        print(); [print("%9.2f %s" % r) for r in sorted(out)]
    if o.chrome:
        js = [{"ph": "X", "name": name(t), "pid": name(t), "tid": int(t, 16), "ts": a * 1e3, "dur": (b - a) * 1e3} for t, v in runs.items() if name(t) != "kernel_task" for a, b in v]
        for label, v in (("GPU", jobs), ("swap", swaps), ("draw", draws), ("panel", panels)):
            js += [{"ph": "X", "name": label + (" pixels" if label == "GPU" and x[0] == 0 else ""), "pid": "pictures", "tid": label, "ts": a * 1e3, "dur": (b - a) * 1e3, "args": {"by": name(t)}} for a, b, x, y, t in v]
        json.dump({"traceEvents": js}, open(o.chrome, "w"))


def _way(swaps, t):
    i = bisect.bisect_right([s[0] for s in swaps], t) - 1
    return swaps[max(i, 0)][2][2]


def idle(c, g, a, b):
    parts = []
    for cover in (c, g):
        i = max(bisect.bisect_right(cover.begins, a) - 1, 0)
        while i < len(cover.parts) and cover.parts[i][0] < b: parts.append(cover.parts[i]); i += 1
    return b - a - Cover(parts).within(a, b)


if __name__ == "__main__": main()
