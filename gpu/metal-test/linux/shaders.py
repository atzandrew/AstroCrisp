#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""shaders.py FOLDER: looks through the shader sources that metal_linux.m has written there, as no Metal compiler runs here. clang reads them as C++ with a small metal_stdlib of our own, which has names,
types and numbers of arguments but does nothing and knows no address spaces. So a wrong name, type or bracket is found; what only Metal forbids is not."""
import itertools
import subprocess
import sys
from pathlib import Path

WORDS = "device constant threadgroup thread kernel vertex fragment"
SCALARS = "bool char uchar short ushort int uint long ulong half float bfloat".split()


def header() -> str:
    o = ["#pragma once", "#pragma clang diagnostic ignored \"-Wunknown-attributes\"", "namespace metal {"]
    o += [f"#define {w}" for w in WORDS.split()]
    o.append("""typedef unsigned char uchar; typedef unsigned short ushort; typedef unsigned uint; typedef unsigned long ulong; typedef __SIZE_TYPE__ size_t;
typedef uchar uint8_t; typedef signed char int8_t; typedef ushort uint16_t; typedef short int16_t; typedef uint uint32_t; typedef int int32_t; typedef ulong uint64_t; typedef long int64_t;
typedef _Float16 half;
struct bfloat { bfloat(float = 0); operator float() const; };
template <class T, int N> struct vec;
template <class T> struct same { typedef T type; };
template <bool B, class T> struct when {}; template <class T> struct when<true, T> { typedef T type; };
template <class T> struct is_number { enum { v = 0 }; };
""")
    o += [f"template <> struct is_number<{t}> {{ enum {{ v = 1 }}; }};" for t in SCALARS + ["double"]] # as 0.5 is one in C++
    for n in (2, 3, 4): # the operators as friends of a base, so that swizzles turn into vectors for them
        o.append(f"template <class T> struct ops{n} {{ typedef vec<T, {n}> V; typedef vec<bool, {n}> B;")
        o += [f"  friend V operator{x}(V, V);" for x in "+ - * / % & | ^ << >>".split()]
        o += [f"  friend B operator{x}(V, V);" for x in "== != < > <= >= && ||".split()]
        o += [f"  friend V operator{x}(V);" for x in "-~"] + ["  friend B operator!(V);", "};"]
    for n in (2, 3, 4):
        o.append(f"template <class T, int M> struct swizzle{n} : ops{n}<T> {{ T t[M]; operator vec<T, {n}>() const; swizzle{n} &operator=(vec<T, {n}>); swizzle{n} &operator+=(vec<T, {n}>); swizzle{n} &operator*=(vec<T, {n}>); }};")
    for m in (2, 3, 4):
        o.append(f"template <class T> struct vec<T, {m}> : ops{m}<T> {{ enum {{ size = {m} }}; union {{ T t[{m}];")
        for letters in ("xyzw", "rgba"):
            own = letters[:m]
            o.append("  struct { T " + ", ".join(own) + "; };")
            for n in (2, 3, 4):
                o.append(f"  swizzle{n}<T, {m}> " + ", ".join("".join(c) for c in itertools.product(own, repeat=n)) + ";")
        o.append("  };")
        o.append("  vec(); vec(const vec &); vec &operator=(const vec &);")
        o.append("  template <class S, class = typename when<is_number<S>::v, int>::type> vec(S);")
        o.append(f"  template <class S> explicit vec(vec<S, {m}>); template <class S, int M> explicit vec(swizzle{m}<S, M>);")
        # Everything that fills it: counts of components that add up
        for parts in (p for k in range(2, m + 1) for p in itertools.product((1, 2, 3), repeat=k) if sum(p) == m):
            o.append("  vec(" + ", ".join("T" if q == 1 else f"vec<T, {q}>" for q in parts) + ");")
        o.append("  T &operator[](int); const T &operator[](int) const;")
        o += [f"  vec &operator{x}=(vec);" for x in "+ - * / & | ^ << >>".split()] + ["};"]
    for t in SCALARS:
        for n in (2, 3, 4):
            o.append(f"typedef vec<{t}, {n}> {t}{n};" + (f" struct packed_{t}{n} {{ union {{ {t} t[{n}]; struct {{ {t} {', '.join('xyzw'[:n])}; }}; }}; packed_{t}{n}(); packed_{t}{n}({t}{n}); operator {t}{n}() const; {t} &operator[](int); {t} operator[](int) const; }};" if t != "bool" else ""))
    for t in ("float", "half"):
        for c, r in itertools.product((2, 3, 4), repeat=2):
            o.append(f"struct {t}{c}x{r} {{ {t}{r} c[{c}]; {t}{c}x{r}(); {t}{c}x{r}(" + ", ".join([f"{t}{r}"] * c) + f"); {t}{r} &operator[](int); {t}{r} operator[](int) const; }}; {t}{r} operator*({t}{c}x{r}, {t}{c}); {t}{c} operator*({t}{r}, {t}{c}x{r});")
    o.append("""typedef float2 (*unused_)();
template <class T, int N> bool all(vec<T, N>); template <class T, int N> bool any(vec<T, N>);
bool isnan(float); bool isinf(float);
template <class T, class S> T as_type(S);
template <class T> T identity_(T);
#define ONE(f) template <class T> T f(T);
#define TWO(f) template <class T> T f(T, typename same<T>::type);
#define THREE(f) template <class T> T f(T, typename same<T>::type, typename same<T>::type);
ONE(abs) ONE(floor) ONE(ceil) ONE(fract) ONE(sqrt) ONE(sin) ONE(cos) ONE(exp) ONE(exp2) ONE(log) ONE(log2) ONE(round) ONE(rint) ONE(trunc) ONE(sign) ONE(saturate) ONE(normalize) ONE(popcount) ONE(clz) ONE(ctz) ONE(reverse_bits)
ONE(dfdx) ONE(dfdy) ONE(fwidth) TWO(min) TWO(max) TWO(fmin) TWO(fmax) TWO(pow) TWO(step) TWO(fmod) TWO(atan2) TWO(rotate) THREE(clamp) THREE(mix) THREE(fma) THREE(smoothstep)
template <class T, class B> T select(T, typename same<T>::type, B);
template <class T, int N> T dot(vec<T, N>, vec<T, N>); template <class T, int N> T length(vec<T, N>); template <class T, int N> T distance(vec<T, N>, vec<T, N>);
template <class T> T extract_bits(T, uint, uint); template <class T> T insert_bits(T, typename same<T>::type, uint, uint);
void discard_fragment(); template <class T> bool is_function_constant_defined(T);
enum class mem_flags { mem_none = 0, mem_device = 1, mem_threadgroup = 2, mem_texture = 4, mem_threadgroup_imageblock = 8 }; mem_flags operator|(mem_flags, mem_flags);
void threadgroup_barrier(mem_flags); void simdgroup_barrier(mem_flags);
enum memory_order { memory_order_relaxed };
template <class T> struct atomic { T t; }; typedef atomic<uint> atomic_uint; typedef atomic<int> atomic_int; typedef atomic<float> atomic_float; typedef atomic<ulong> atomic_ulong;
#define ATOMIC(f) template <class T> T f(atomic<T> *, typename same<T>::type, memory_order);
ATOMIC(atomic_fetch_add_explicit) ATOMIC(atomic_fetch_sub_explicit) ATOMIC(atomic_fetch_max_explicit) ATOMIC(atomic_fetch_min_explicit) ATOMIC(atomic_fetch_or_explicit) ATOMIC(atomic_fetch_and_explicit) ATOMIC(atomic_fetch_xor_explicit) ATOMIC(atomic_exchange_explicit)
template <class T> void atomic_store_explicit(atomic<T> *, typename same<T>::type, memory_order); template <class T> T atomic_load_explicit(const atomic<T> *, memory_order);
template <class T> bool atomic_compare_exchange_weak_explicit(atomic<T> *, T *, typename same<T>::type, memory_order, memory_order);
ONE(simd_sum) ONE(simd_max) ONE(simd_min) ONE(simd_product) ONE(simd_prefix_exclusive_sum) ONE(simd_prefix_inclusive_sum) ONE(simd_broadcast_first) ONE(quad_sum) ONE(quad_max) ONE(quad_min)
bool simd_all(bool); bool simd_any(bool);
template <class T> T simd_shuffle(T, ushort); template <class T> T simd_broadcast(T, ushort); template <class T> T simd_shuffle_and_fill_up(T, T, ushort); template <class T> T quad_broadcast(T, ushort); template <class T> T quad_shuffle_xor(T, ushort);
template <class T> struct uniform { uniform(T); operator T() const; }; template <class T> uniform<T> make_uniform(T);
template <class T, size_t N> struct array { T t[N]; T &operator[](size_t); const T &operator[](size_t) const; size_t size() const; };
enum class access { sample, read, write, read_write };
enum class coord { normalized, pixel }; enum class address { clamp_to_edge, repeat, mirrored_repeat, clamp_to_zero, clamp_to_border, mirrored_clamp_to_edge }; enum class filter { nearest, linear }; enum class mip_filter { none, nearest, linear };
enum class compare_func { never, less, less_equal, greater, greater_equal, equal, not_equal, always };
struct sampler { template <class... A> constexpr sampler(A...) {} };
struct bias { explicit bias(float); }; struct level { explicit level(float); }; struct gradient2d { gradient2d(float2, float2); }; struct min_lod_clamp { explicit min_lod_clamp(float); };
enum class component { x, y, z, w };
""")
    # name: the place to sample, the place of a texel, what comes after either (a slice), sizes
    kinds = {"texture1d": ("float", "uint", "ushort", ""), "texture1d_array": ("float", "uint", "ushort", "uint"), "texture2d": ("float2", "uint2", "ushort2", ""), "texture2d_array": ("float2", "uint2", "ushort2", "uint"),
             "texture3d": ("float3", "uint3", "ushort3", ""), "texturecube": ("float3", "uint2", "ushort2", "face"), "texturecube_array": ("float3", "uint2", "ushort2", "both"),
             "texture2d_ms": (None, "uint2", "ushort2", "sample"), "texture2d_ms_array": (None, "uint2", "ushort2", "samples")}
    for depth in (0, 1):
        for name, (at, texel, small, more) in kinds.items():
            if depth and ("1d" in name or "3d" in name):
                continue
            result = "T" if depth else "vec<T, 4>"
            o.append(f"template <class T, access A = access::{'read' if 'ms' in name else 'sample'}> struct {name.replace('texture', 'depth') if depth else name} {{")
            slice_ = {"uint": ", uint", "both": ", uint"}.get(more, "")
            if at:
                tail = ("", ", level", ", bias", ", gradient2d", ", gradient2d, min_lod_clamp", ", min_lod_clamp", ", level, int2", ", int2") if "2d" in name else ("", ", level", ", bias")
                o += [f"  {result} sample(sampler, {at}{slice_}{t}) const;" for t in tail]
                if depth:
                    o += [f"  T sample_compare(sampler, {at}{slice_}, float{t}) const;" for t in tail]
                if "2d" in name:
                    o.append(f"  vec<T, 4> gather(sampler, {at}{slice_}" + ("" if depth else ", int2 = int2(0), component = component::x") + ") const;")
            last = {"uint": ", uint", "face": ", uint", "both": ", uint, uint", "sample": ", uint", "samples": ", uint, uint"}.get(more, "")
            for p in (texel, small):
                level = "" if "ms" in name else ", uint = 0"
                o.append(f"  {result} read({p}{last}{level}) const;")
                if "ms" not in name:
                    o.append(f"  void write(vec<T, 4>, {p}{last}{level}) const;")
            o.append("  uint get_width(uint = 0) const; uint get_height(uint = 0) const; uint get_depth(uint = 0) const; uint get_num_mip_levels() const; uint get_num_samples() const; uint get_array_size() const; void fence();\n};")
    o.append("template <class T> struct texture_buffer_; template <class T, access A = access::read> struct texture_buffer { vec<T, 4> read(uint) const; void write(vec<T, 4>, uint) const; uint get_width() const; void fence(); };")
    o.append("template <class T> struct patch_control_point { const T &operator[](int) const; };")
    o += [f"template <class T, int N, class = typename when<(is_number<T>::v), int>::type> T {f}(vec<T, N>, typename same<T>::type);" for f in ()]
    o.append("}")
    return "\n".join(o) + "\n"


def main() -> int:
    folder = Path(sys.argv[1])
    (folder / "metal_stdlib").write_text(header())
    sources, bad = sorted(folder.glob("*.metal")), 0
    for f in sources:
        text = f.read_text()
        r = subprocess.run(["clang++", "-x", "c++", "-std=c++17", "-fsyntax-only", "-I", str(folder), "-Wall", "-Wno-unused", "-Wno-unknown-attributes", "-Wno-ignored-attributes", "-Wno-main", "-Wno-undefined-inline", "-Wno-undefined-internal",
                            "-Wno-uninitialized", "-Wno-return-type-c-linkage", "-Wno-missing-braces", "-Wno-undefined-var-template", "-ferror-limit=4", "-"], input=text.replace("[[threadgroup(", "[[group_memory("), capture_output=True, text=True)
        want = "this is no program" in text
        if (r.returncode != 0) != want or (r.stderr and not want):
            bad += 1
            print(f"{f.name}:\n" + "\n".join(line[:260] for line in r.stderr.splitlines() if "error" in line or "warning" in line))
    print(f"{len(sources)} sources, {bad} wrong")
    return bad != 0 or not sources


sys.exit(main())
