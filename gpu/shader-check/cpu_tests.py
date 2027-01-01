#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Cases for ../native/cases_on_cpu (and native_cases on the phone), in the form of ../shader-test/case.h, with what has to come out to the bit.
cpu_tests.py texels-write AIR FOLDER, texels-compare FOLDER RESULTS: the same for ../native/test/shaders/texels.ll: two texture buffers, as 2D textures of 4096 x 3 (kind 13; "layers": how many texels they have).
cpu_tests.py write AIR FOLDER: AIR is ../native/test/shaders/numbers.ll assembled.   cpu_tests.py compare FOLDER RESULTS [gpu]: 'gpu': with what llvmpipe does otherwise."""
import glob, math, os, random, struct, sys

def f32(u): return struct.unpack('<f', struct.pack('<I', u))[0]
def bits(f):
    try: return struct.unpack('<I', struct.pack('<f', f))[0]
    except OverflowError: return 0xff800000 if f < 0 else 0x7f800000
def narrow(u): # float to bfloat: nearest, ties to even
    if u & 0x7fffffff > 0x7f800000: return u >> 16 | 0x40
    up, rest = u >> 16, u & 0xffff
    return up + (rest > 0x8000 or (rest == 0x8000 and up & 1))
def nan16(b): return b & 0x7fff > 0x7f80
def flushed(u): return u & 0x80000000 if u & 0x7f800000 == 0 else u
def float32(x): # a number of any precision to float, once rounded
    return bits(struct.unpack('<f', struct.pack('<f', x))[0]) if math.isfinite(x) and abs(x) < 3.5e38 else bits(x)

def cases(rng):
    yield 'widen', struct.pack('<65536H', *range(65536)), 65536, 4 * 65536, [b << 16 for b in range(65536)], 'I'
    edge = [0, 1, 0x7fff, 0x8000, 0x8001, 0xffff, 0x10000, 0x18000, 0x17fff, 0x18001]
    x = [h << 16 ^ e for h in (0, 1, 0x7f, 0x80, 0x3f80, 0x3f81, 0x7f7f, 0x7f7e, 0x7f80, 0x7fc0) for e in edge for s in (0, 1) for h in (h | s << 15,)]
    x += [rng.getrandbits(32) for _ in range(1 << 20)]
    x = x[:1 << 20]
    yield 'narrow', struct.pack(f'<{len(x)}I', *x), len(x), 2 * len(x), [narrow(u) for u in x], 'H'
    n, v, want = 20000, [], []
    for i in range(n):
        def one(): return rng.choice([rng.getrandbits(1) << 15 | rng.randrange(0x3b00, 0x4500), rng.getrandbits(1) << 15 | rng.randrange(0x3f00, 0x4100), 0x3f80, 0x0000, 0x8000, 0x7f80, 0x7fc0] if i % 8 == 0
                                     else [rng.getrandbits(1) << 15 | rng.randrange(0x3b00, 0x4500)])
        a, b, c = one(), one(), one(); v += [a, b, c]
        A, B, C = (f32(k << 16) for k in (a, b, c))
        def r(x): return narrow(float32(x))
        h = struct.unpack('<e', struct.pack('<H', a))[0]
        product = f32(float32(A * B))
        want += [r(A + B), r(A - B), r(A * B), r(product + C), a ^ 0x8000, a & 0x7fff, None if math.isnan(A) or math.isnan(B) else r(max(A, B)) if A != B else None, a if A < B else 0x3fc0, r(A * 1.5),
                 narrow(bits(h)), r(float(b)), r(float(b)), int(A < B), None if not abs(C) < 32768 else int(C) & 0xffff, r(A + 1), r(B - 2)]
    yield 'bfloats', struct.pack(f'<{3 * n}H', *v), n, 32 * n, want, 'H'
    n, v, want = 20000, [], []
    def small_float(u, mantissa): # unsigned, 5 bits of exponent
        e, m = u >> mantissa, u & (1 << mantissa) - 1
        return bits(math.inf) if e == 31 and not m else None if e == 31 else bits(m / (1 << mantissa) * 2 ** -14 if e == 0 else (1 + m / (1 << mantissa)) * 2.0 ** (e - 15))
    for i in range(n):
        a, b, c = (rng.getrandbits(32) if i % 3 == 0 else rng.choice([0, 1, 0xffffffff, 0x80000000, 0x7fffffff, rng.getrandbits(8), 1 << rng.randrange(32)]) if i % 3 == 1 else rng.getrandbits(12) * (1 << rng.randrange(20)) for _ in range(3))
        v += [a, b, c]
        def ctz(x, w): x &= (1 << w) - 1; return w if not x else (x & -x).bit_length() - 1
        w4 = [ctz(a, 32), ctz(a, 16), ctz(a, 8), a]
        for signed in (1, 0):
            for w in (32, 16, 8):
                def of(x): x &= (1 << w) - 1; return x - (1 << w) if signed and x >> (w - 1) else x
                low, high = (-(1 << w - 1), (1 << w - 1) - 1) if signed else (0, (1 << w) - 1)
                w4.append(min(max(of(a) * of(b) + of(c), low), high) & (1 << w) - 1)
        want += w4 + [small_float(a & 2047, 6), small_float(a >> 11 & 2047, 6), small_float(a >> 22, 5), {1: 71, 3: 73}.get(b >> 5 & 3, 70), 0, 0]
    yield 'small', struct.pack(f'<{3 * n}I', *v), n, 64 * n, want, 'I'
    v = [0, 0x80000000, 1, 0x80000001, 0x007fffff, 0x807fffff, 0x00800000, 0x00012345, bits(1.0), bits(-2.5)] + [rng.getrandbits(1) << 31 | rng.getrandbits(24) for _ in range(246)]
    want = []
    for u in v:
        h = u >> 13 & 0xffff; bad = h & 0x7fff > 0x7c00
        want += [flushed(u), 0 if flushed(u) == 0x80000000 else flushed(u), None if bad else h, None if bad else 0 if h == 0x8000 else h]
    yield 'subnormals', struct.pack('<256I', *v), 256, 4096, want, 'I'

def word(*v): return struct.pack(f'<{len(v)}I', *v)
def blob(b): return word(len(b)) + b + bytes(-len(b) & 3)
def texels():
    rng = random.Random(58)
    sizes, width = (10000, 9001), 4096
    x = [0, 4095, 4096, 8191, 8192, 9000, 9001, 9999, 10000, 12287, 12288, 65536, 0x7fffffff, 0x80000000, 0xffffffff]
    x += rng.sample([i for i in range(14000) if i not in x], 2033)
    pixels = [(i * 31 + k * 977 + 5) & 0xffff for i in range(3 * width) for k in range(4)] # also where there are no texels any more
    return sizes, width, x, pixels
if sys.argv[1] == 'texels-write':
    sizes, width, x, pixels = texels()
    c = word(0) + blob(b'numbers.texels') + blob(b'texels') + blob(open(sys.argv[2], 'rb').read()) + word(0)
    c += word(2, 0, 0) + blob(word(*x)) + word(1, 1) + blob(bytes(16 * len(x)))
    c += word(2, 0, 13, width, 3, sizes[0], 113, 0) + blob(struct.pack(f'<{len(pixels)}H', *pixels)) + word(1, 13, width, 3, sizes[1], 113, 1) + blob(bytes(8 * 3 * width))
    c += word(0, 0) + word(len(x) // 64, 1, 1, 64, 1, 1, 0, 0, len(x), 1, 1, 16) + word(0) + word(*[0] * 8)
    open(f'{sys.argv[3]}/numbers.texels.case', 'wb').write(c)
elif sys.argv[1] == 'texels-compare':
    sizes, width, x, pixels = texels()
    got = open(f'{sys.argv[3]}/numbers.texels.got', 'rb').read()
    want = struct.pack(f'<I{4 * len(x)}I', 16 * len(x), *(v for i in x for v in (*(pixels[4 * i:4 * i + 3] if i < sizes[0] else (0, 0, 0)), sizes[0] | sizes[1] << 16)))
    out = [0] * len(pixels)
    for i, at in enumerate(x):
        if at < sizes[1]: out[4 * at:4 * at + 4] = [7 * i + 1 + k for k in range(4)]
    want += struct.pack(f'<I{len(out)}H', 2 * len(out), *out)
    wrong = [i for i in range(0, len(want), 2) if want[i:i + 2] != got[i:i + 2]]
    print('WRONG' if wrong or len(got) != len(want) else 'ok   ', f'texels: {len(x)} reads and writes, {len(wrong)} wrong halves', *wrong[:5])
    sys.exit(len(wrong) != 0 or len(got) != len(want))
elif sys.argv[1] == 'write':
    air, folder = open(sys.argv[2], 'rb').read(), sys.argv[3]
    for name, data, threads, out, want, kind in cases(random.Random(57)):
        groups = (threads + 63) // 64
        c = word(0) + blob(b'numbers.' + name.encode()) + blob(name.encode()) + blob(air) + word(0)
        c += word(2, 0, 0) + blob(data) + word(1, 1) + blob(bytes(out)) + word(0, 0, 0)
        c += word(groups, 1, 1, 64, 1, 1, 0, 0, threads, 1, 1, 16) + word(0) + word(*[0] * 8)
        open(f'{folder}/numbers.{name}.case', 'wb').write(c)
else:
    bad = 0
    for name, _, threads, out, want, kind in cases(random.Random(57)):
        path = f'{sys.argv[3]}/numbers.{name}.got'
        if not os.path.exists(path): print('none ', name); bad += 1; continue
        got = struct.unpack_from(f'<{out // struct.calcsize(kind)}{kind}', open(path, 'rb').read(), 4)
        if name == 'subnormals' and sys.argv[4:] != ['gpu']: print('left out  subnormals: only the GPU does what the compiler says about them'); continue
        def same(g, w): return w is None or g == w or (kind == 'H' and name != 'small' and nan16(w) and nan16(g)) or (name == 'subnormals' and w & 0x7fffffff == 0 and g & 0x7fffffff == 0)
        wrong = [i for i in range(len(want)) if not same(got[i], want[i])]
        print('WRONG' if wrong else 'ok   ', name, f'{len(want)} values, {sum(w is None for w in want)} not looked at, {len(wrong)} wrong',
              *(f'[{i // (len(want) // threads)}].{i % (len(want) // threads)}: {got[i]:x} and not {want[i]:x}' for i in wrong[:6]))
        bad += bool(wrong)
    sys.exit(bad != 0)
