"""compare.py FOLDER RESULTS [-v]: the GPU's results (RESULTS/*.got) against the reference's (FOLDER/*.want)."""
import os
import re
import struct
import sys
from pathlib import Path

import numpy as np

LIMIT = float(os.environ.get("LIMIT", .012))  # what a number may be off: absolute below 1, relative above. 3 of 255


def blobs(path):
    data, at, out = path.read_bytes(), 0, []
    while at < len(data):
        n = struct.unpack_from("<I", data, at)[0]
        out.append(data[at + 4:at + 4 + n])
        at += 4 + (n + 3 & ~3)
    return out


def wanted_type(kind):
    base = kind.split(":")[0].removeprefix("packed_")
    if base.startswith("half"):
        dtype = "<f2"
    elif base.startswith("float"):
        dtype = "<f4"
    elif "16" in base or "short" in base:
        dtype = "<u2"
    elif "int" in base:
        dtype = "<u4"
    else:
        dtype = "<u1"
    return dtype


def differences(kind, want, got):
    dtype = wanted_type(kind)
    n = len(want) // np.dtype(dtype).itemsize
    w, g = np.frombuffer(want, dtype, n).astype(np.float64), np.frombuffer(got, dtype, n).astype(np.float64)
    with np.errstate(all="ignore"):
        d = np.abs(w - g) / np.maximum(1, np.abs(w))
    d[(np.isnan(w) & np.isnan(g)) | (w == g)] = 0
    d[np.isnan(d)] = np.inf
    if dtype == "<u1":  # perhaps a struct: four bytes that are a float (and no small whole number) in both may be off as floats are
        a, b = (np.frombuffer(x, "<f4", n // 4).astype(np.float64) for x in (want, got))
        with np.errstate(all="ignore"):
            near = (np.abs(a) > 1e-20) & (np.abs(a) < 1e20) & (np.abs(b) > 1e-20) & (np.abs(a - b) <= LIMIT / 10 * np.abs(a))
        d[:n // 4 * 4][np.repeat(near, 4)] = 0
    return d, w, g


def main():
    folder, results = Path(sys.argv[1]), Path(sys.argv[2])
    rows, open_results, open_values, near_results, near_values = [], 0, 0, 0, 0
    for want in sorted(folder.glob("*.want")):
        name = want.name[:-5]
        got = results / (name + ".got")
        if not got.exists():
            rows.append((9, name, "no result"))
            continue
        kinds = (folder / (name + ".kinds")).read_text().split("\n")
        # The reference once more, with the threads in the other order: what then differs depends on the order or on memory
        # that nobody has written, and has no right answer.
        # The same goes for places that several threads write, without atomics or a barrier in between.
        others = [blobs(p) for p in (folder / (name + ".other"), folder / (name + ".shared")) if p.exists()]
        nears = [p for p in (folder / (name + ".near" + n) for n in ("1", "-1", "0")) if p.exists()]
        for i, (kind, w, g) in enumerate(zip(kinds, blobs(want), blobs(got))):
            if len(w) != len(g):
                rows.append((9, name, "out %d: %d bytes, not %d" % (i, len(g), len(w))))
                continue
            d, wv, gv = differences(kind, w, g)
            undefined = np.isnan(wv)  # with "fast", a result that is not a number may be anything
            if wanted_type(kind) == "<u1":
                undefined[:len(w) // 4 * 4] = np.repeat(np.isnan(np.frombuffer(w, "<f4", len(w) // 4)), 4)
            for o in others:
                undefined |= differences(kind, w, o[i])[0] > 0
            d[undefined] = 0
            open_results, open_values = open_results + bool(undefined.any()), open_values + int(undefined.sum())
            # And with every sampling position moved by 1/512 of a texel, both ways: the GPU's steps between two texels are 1/256. What it
            # gives between the three answers is right, too. That matters where a position is on the border of two texels.
            # The third is compiled without optimisation: AIR says "fast" at most operations, which leaves their order and rounding open.
            if (d > LIMIT).any() and nears:
                around = np.array([wv] + [np.frombuffer(blobs(near)[i], wanted_type(kind), len(wv)).astype(np.float64) for near in nears])
                slack = LIMIT * np.maximum(1, np.abs(wv))
                fits = (d > LIMIT) & (gv >= around.min(0) - slack) & (gv <= around.max(0) + slack)
                near_results, near_values = near_results + bool(fits.any()), near_values + int(fits.sum())
                d[fits] = 0
            bad = int((d > LIMIT).sum())
            at = place = int(np.argmax(d)) if len(d) else 0
            if re.search(r":\d+x\d+x\d+$", kind):
                width, height, _ = map(int, kind.split(":")[1].split("x"))
                pixel = at // 4
                place = "x%d y%d z%d c%d" % (pixel % width, pixel // width % height, pixel // width // height, at % 4)
            few = " (few values)" if len(np.unique(wv)) <= 8 else ""  # such a case tells little
            nan = int(np.isnan(wv).sum())
            text = "%s out %d %s: %d of %d off, worst %.3g at %s (is %.5g, should be %.5g)%s%s" % (
                "OFF" if bad else "ok", i, kind, bad, len(d), d[at], place, gv[at], wv[at], few, " %d nan" % nan if nan else "")
            rows.append((bad / len(d) + 1e-6 if bad else 0, name, text))
    for share, name, text in sorted(rows):
        if share or "-v" in sys.argv:
            print(name, text)
    print("%d of %d results right; %d values in %d results have no defined answer and are left out; %d in %d on the border of two texels or left open by fast-math" % (sum(r[0] == 0 for r in rows), len(rows), open_values, open_results, near_values, near_results))


main()
