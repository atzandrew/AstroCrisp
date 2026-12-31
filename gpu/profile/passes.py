#!/usr/bin/env python3
"""What the GPU does for each picture, pass by pass: from a trace of report.py's kind, made after a start with astro_look=1 (kext/gpu_look.hpp).
  passes.py TRACE [--pictures N] [--from K]      the passes of N pictures, from the K-th
  passes.py TRACE --sum                          the average of all pictures, passes of one kind together"""
import argparse, bisect, sys
from collections import defaultdict
from pathlib import Path
sys.path.insert(0, str(Path(__file__).parent)); import report  # noqa: E402

FORMATS = {187: "8888", 237: "8888", 223: "half", 67: "10-10-10-2", 238: "10-10-10-2", 163: "8", 171: "88", 199: "R16F", 207: "RG16F", 167: "R32F", 191: "RGBA32F", 188: "16161616", 155: "8888ui"}
INNER = {1: "8888", 2: "10-10-10-2", 16: "R16F", 17: "RG16F", 18: "half", 20: "11-11-10", 32: "raw8", 33: "raw16", 34: "raw32", 35: "raw64"}
BLOCK = {0: "not stored", 1: "tiled", 2: "linear", 12: "AFBC", 13: "AFBC tiled"}
lo, hi = lambda x: x & 0xFFFFFFFF, lambda x: x >> 32


class Job:
    def __init__(self): self.fb = self.at = None; self.draws = []; self.compute = []; self.ms = 0.0; self.pixels = False; self.t = 0.0; self.who = ""

    def text(self):
        if not self.pixels: return None
        (a, b, c, d) = self.fb
        w, h = (lo(a) & 0xFFFF) + 1, (lo(a) >> 16) + 1
        x0, y0, x1, y1 = lo(b) & 0xFFF, lo(b) >> 16 & 0xFFF, hi(b) & 0xFFF, hi(b) >> 16 & 0xFFF
        pre = [hi(a) & 7, hi(a) >> 3 & 7, hi(a) >> 6 & 7]
        self.size = (w, h); self.area = min(w, (x1 + 1) * 16) * 1.0 - x0 * 16; self.area *= min(h, (y1 + 1) * 16) - y0 * 16
        return "%4dx%-4d tiles %3d-%-3d %3d-%-3d %5.2f Mpx  %-10s %-6s at %08x pitch %-6d %s%s%s" % (
            w, h, x0, x1, y0, y1, self.area / 1e6, INNER.get(lo(d) >> 26, lo(d) >> 26), BLOCK.get(hi(d) >> 8 & 15, "?"), lo(self.at[0]) if self.at else 0, lo(self.at[1]) if self.at else 0,
            "LOADS(%d,%d) " % (pre[0], pre[1]) if any(pre) else "", "rts %d " % ((lo(c) >> 19 & 15) + 1) if lo(c) >> 19 & 15 else "", "tile %d" % (1 << (lo(c) >> 9 & 15)))


def jobs_of(events):
    out, now = [], defaultdict(Job)
    for t, name, kind, args, tid in events:
        j = now[tid]
        if name == "look0": j.fb = args
        elif name == "look1": j.at = args
        elif name == "look2": j.draws.append((args, []))
        elif name == "look3": (j.draws[-1][1] if j.draws else j.compute[-1][1] if j.compute else []).append(args)
        elif name == "look4": j.compute.append((args, []))
        elif name == "job" and kind == 1: j.t = t; j.pixels = args[0] == 0
        elif name == "job" and kind == 2: j.ms = t - j.t; j.who = tid; out.append(now.pop(tid))
    return out


def source(s):
    w, h = (lo(s[1]) & 0xFFFF) + 1, (lo(s[1]) >> 16) + 1
    f = lo(s[0]) >> 22 & 255
    order = lo(s[2]) >> 8 & 15
    return "%dx%d %s %s %08x/%d" % (w, h, FORMATS.get(f, f), {1: "tiled", 2: "linear"}.get(order, order), lo(s[3]), hi(s[2]))


def main():
    ap = argparse.ArgumentParser(); ap.add_argument("trace"); ap.add_argument("--pictures", type=int, default=2); ap.add_argument("--from", dest="first", type=int, default=20); ap.add_argument("--sum", action="store_true")
    o = ap.parse_args()
    report.MARKS.update({7 + i: "look%d" % i for i in range(5)})
    _, events, _, names = report.read(o.trace)
    events.sort(key=lambda e: e[0])
    jobs = jobs_of(events); ends = [d[1] for d in report.spans(events, "draw")]
    frames = defaultdict(list)
    for j in jobs: frames[bisect.bisect_left(ends, j.t)].append(j)
    order = sorted(frames)
    if o.sum:
        kinds = defaultdict(lambda: [0, 0.0, 0.0]); n = len(order)
        for k in order:
            before = []
            for j in frames[k]:
                if j.pixels and j.fb:
                    j.text(); key = "%dx%d %s%s, %d draws" % (*j.size, INNER.get(lo(j.fb[3]) >> 26, "?"), " LOADS" if hi(j.fb[0]) & 63 else "", len(before)); area = j.area / 1e6; before = []
                else: before = j.draws; key = "vertices" if j.draws else "compute %s" % " ".join("%x" % lo(c[0][2]) for c in j.compute[:2]); area = 0
                v = kinds[key]; v[0] += 1; v[1] += j.ms; v[2] += area
        for k, v in sorted(kinds.items(), key=lambda x: -x[1][1])[:40]: print("%-60s %5.2f per picture %6.2f ms per picture %6.2f ms each %6.2f Mpx" % (k, v[0] / n, v[1] / n, v[1] / v[0], v[2] / v[0]))
        return
    for k in order[o.first:o.first + o.pictures]:
        print("\npicture %d: %d jobs, %.2f ms" % (k, len(frames[k]), sum(j.ms for j in frames[k])))
        for j in frames[k]:
            if j.pixels and j.fb: print("  %6.2f PASS %s" % (j.ms, j.text())); continue
            print("  %6.2f %s" % (j.ms, "vertices" if j.draws else "compute"))
            for (a, src) in j.draws: print("           draw %d,%d-%d,%d n %d x%d shader %08x flags %x: %s" % (lo(a[0]) & 0xFFFF, lo(a[0]) >> 16, hi(a[0]) & 0xFFFF, hi(a[0]) >> 16, lo(a[1]), lo(a[3]), lo(a[2]), hi(a[1]), "; ".join(map(source, src))))
            for (a, src) in j.compute: print("           groups %d x %d x %d of %dx%d shader %08x: %s" % (hi(a[0]), lo(a[1]), hi(a[1]), (lo(a[0]) & 1023) + 1, (lo(a[0]) >> 10 & 1023) + 1, lo(a[2]), "; ".join(map(source, src))))


if __name__ == "__main__": main()
