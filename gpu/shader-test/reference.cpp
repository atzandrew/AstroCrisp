/* What Apple's shaders compute, worked out on the CPU without Malum's translator, Mesa or a GPU.
 *
 * gen.py turns a function's AIR into a shared library: the arithmetic in it is ordinary LLVM IR, and each air.* function calls air_call()
 * below, which has its meaning from the Metal Shading Language Specification. Threads of a group (and the four pixels of a quad) are
 * fibers that stop at every barrier (or derivative) until the others have come that far.
 *
 * reference CASE LIBRARY RESULT: runs one case and writes every buffer, texture and render target that it can change. */
#include "case.h"
#include <cmath>
#include <dlfcn.h>
#include <string>
#include <sys/mman.h>
#include <ucontext.h>
#include <unordered_map>
#include <vector>

typedef _Float16 half;
struct texture { uint32_t kind, width, height, layers, format; uint8_t *data; };
struct sampler { bool linear, normalized; uint32_t address[3]; };

static test_case T;
static texture textures[MAX_ITEMS], null_texture = {0, 0, 0, 0, 0, nullptr};
static sampler samplers[MAX_ITEMS], read_sampler = {false, false, {0, 0, 0}};
static std::vector<uint8_t> buffers[MAX_ITEMS], targets[8], imageblock, group_memory[MAX_ITEMS];
static uint8_t zeros[1 << 20];

/* ---- fibers ---- */
struct fiber { ucontext_t context; char *stack; bool done, discarded; uint32_t index, position[3], group[3]; double value[4]; void *in[4]; };
static std::vector<fiber> fibers;
static size_t running;
static ucontext_t scheduler;
static double nudge; /* moves every sampling position by this part of a texel */
static bool backwards; /* the last thread first, and memory that starts with anything but 0 */
/* Which bytes do several threads write, without atomics and without a barrier in between? The last one wins, and which that is, is chance. */
struct written { const uint8_t *now; std::vector<uint8_t> was; std::vector<uint32_t> by, when; std::vector<bool> shared; };
static bool watching;
static std::vector<written> watched;
static uint32_t group_number, phase;
static void look(size_t threads) {
    const uint32_t me = group_number * (uint32_t)threads + (uint32_t)running + 1;
    for (written &w : watched) {
        const size_t n = w.was.size(), step = 256;
        for (size_t at = 0; at < n; at += step) {
            const size_t end = std::min(n, at + step);
            if (!memcmp(w.now + at, &w.was[at], end - at)) continue;
            for (size_t i = at; i < end; i++) {
                if (w.now[i] == w.was[i]) continue;
                if (w.by[i] && w.by[i] != me && ((w.by[i] - 1) / threads != group_number || w.when[i] == phase)) w.shared[i] = true;
                w.by[i] = me, w.when[i] = phase, w.was[i] = w.now[i];
            }
        }
    }
}
static void by_atomic(const void *p, size_t bytes) { /* that was no plain write */
    for (written &w : watched)
        if (p >= w.now && p < w.now + w.was.size()) memcpy(&w.was[(const uint8_t *)p - w.now], p, bytes);
}
static void sync_group() { swapcontext(&fibers[running].context, &scheduler); }
static void run_group(size_t n, void (*body)()) {
    enum { STACK = 1 << 18 };
    if (fibers.size() < n) {
        const size_t had = fibers.size();
        fibers.resize(n);
        for (size_t i = had; i < n; i++)
            fibers[i].stack = (char *)mmap(nullptr, STACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    }
    for (size_t i = 0; i < n; i++) {
        fiber &f = fibers[i];
        f.done = f.discarded = false;
        getcontext(&f.context), f.context.uc_stack.ss_sp = f.stack, f.context.uc_stack.ss_size = STACK, f.context.uc_link = &scheduler;
        makecontext(&f.context, body, 0);
    }
    for (bool left = true; left;) {
        left = false;
        for (size_t k = 0; k < n; k++)
            if (const size_t i = backwards ? n - 1 - k : k; !fibers[i].done) {
                running = i, swapcontext(&scheduler, &fibers[i].context), left |= !fibers[i].done;
                if (watching) look(n);
            }
        phase++;
    }
}

/* ---- textures ---- */
struct vec4 { double v[4]; };
static vec4 texel(const texture *t, int x, int y, int z) {
    vec4 r = {{0, 0, 0, 0}};
    if (!t->data || x < 0 || y < 0 || z < 0 || x >= (int)t->width || y >= (int)t->height || z >= (int)t->layers) return r;
    const uint8_t *p = t->data + 8 * (((size_t)z * t->height + y) * t->width + x);
    for (int i = 0; i < 4; i++)
        if (t->format == 113) { uint16_t v; memcpy(&v, p + 2 * i, 2), r.v[i] = v; }
        else { half v; memcpy(&v, p + 2 * i, 2), r.v[i] = v; }
    return r;
}
static void put(const texture *t, int x, int y, int z, const vec4 &c) {
    if (!t->data || x < 0 || y < 0 || z < 0 || x >= (int)t->width || y >= (int)t->height || z >= (int)t->layers) return;
    uint8_t *p = t->data + 8 * (((size_t)z * t->height + y) * t->width + x);
    for (int i = 0; i < 4; i++)
        if (t->format == 113) { const uint16_t v = (uint16_t)c.v[i]; memcpy(p + 2 * i, &v, 2); }
        else { const half v = (half)c.v[i]; memcpy(p + 2 * i, &v, 2); }
}
/* MTLSamplerAddressMode; -1: a border of zeros */
static int address(int i, int n, uint32_t mode) {
    switch (mode) {
    case 1: i = i < 0 ? -1 - i : i; return i >= n ? n - 1 : i;
    case 2: return ((i % n) + n) % n;
    case 3: i = ((i % (2 * n)) + 2 * n) % (2 * n); return i >= n ? 2 * n - 1 - i : i;
    case 4: case 5: return i < 0 || i >= n ? -1 : i;
    default: return i < 0 ? 0 : i >= n ? n - 1 : i;
    }
}
static vec4 sample(const texture *t, const sampler *s, double x, double y, double z, int layer, const int *offset) {
    vec4 r = {{0, 0, 0, 0}};
    if (!t->data) return r;
    const bool linear = s->linear && t->format != 113; /* whole numbers are never blended */
    const int dims = t->kind == 4 ? 3 : t->kind == 1 || t->kind == 2 ? 1 : 2;
    const int size[3] = {(int)t->width, (int)t->height, (int)t->layers};
    double at[3] = {x, y, z};
    int low[3] = {0, 0, layer};
    double part[3] = {0, 0, 0};
    for (int i = 0; i < dims; i++) {
        if (std::isnan(at[i])) at[i] = 0;
        double c = std::fmin(std::fmax(at[i], -1e6), 1e6) * (s->normalized ? size[i] : 1);
        c += nudge;
        if (linear) c -= .5, low[i] = (int)std::floor(c), part[i] = c - low[i];
        else low[i] = (int)std::floor(c);
        low[i] += offset[i];
    }
    for (int corner = 0; corner < 8; corner++) {
        double weight = 1;
        int p[3] = {low[0], low[1], low[2]};
        for (int i = 0; i < 3; i++) {
            const int up = corner >> i & 1;
            weight *= up ? part[i] : 1 - part[i];
            if (i < dims) p[i] = address(low[i] + up, size[i], s->address[i]);
            else if (i == 2) p[i] = layer < 0 ? 0 : layer >= size[2] ? size[2] - 1 : layer;
        }
        if (weight <= 0) continue;
        const vec4 c = texel(t, p[0], p[1], p[2]);
        for (int i = 0; i < 4; i++) r.v[i] += weight * c.v[i];
    }
    return r;
}

/* ---- the air.* functions ---- */
struct type { int n; char kind; int bits; }; /* kind: f, s, u */
static type parse_type(const std::string &s) {
    type t = {1, 'f', 32};
    size_t i = 0;
    if (s[0] == 'v') { t.n = s[1] - '0', i = 2; if (s.size() > 2 && isdigit(s[2])) t.n = t.n * 10 + s[2] - '0', i = 3; }
    t.kind = s[i] == 'f' ? 'f' : 'u', t.bits = atoi(s.c_str() + i + 1);
    return t;
}
static double get(const void *p, type t, int i) {
    if (t.kind == 'f') return t.bits == 16 ? (double)((const half *)p)[i] : (double)((const float *)p)[i];
    const bool s = t.kind == 's';
    switch (t.bits) {
    case 1: return ((const uint8_t *)p)[i] & 1;
    case 8: return s ? (double)((const int8_t *)p)[i] : (double)((const uint8_t *)p)[i];
    case 16: return s ? (double)((const int16_t *)p)[i] : (double)((const uint16_t *)p)[i];
    default: return s ? (double)((const int32_t *)p)[i] : (double)((const uint32_t *)p)[i];
    }
}
static void set(void *p, type t, int i, double v) {
    if (t.kind == 'f') { if (t.bits == 16) ((half *)p)[i] = (half)v; else ((float *)p)[i] = (float)v; return; }
    /* a conversion from floating point saturates in Metal */
    const double low = t.kind == 's' ? -std::ldexp(1, t.bits - 1) : 0, high = std::ldexp(1, t.kind == 's' ? t.bits - 1 : t.bits) - 1;
    if (t.bits > 1) v = std::isnan(v) ? 0 : v < low ? low : v > high ? high : std::trunc(v);
    const int64_t w = t.bits == 1 ? v != 0 : (int64_t)v;
    if (t.bits <= 8) ((uint8_t *)p)[i] = (uint8_t)w;
    else if (t.bits == 16) ((uint16_t *)p)[i] = (uint16_t)w;
    else ((uint32_t *)p)[i] = (uint32_t)w;
}
[[noreturn]] static void unknown(const char *name) { fprintf(stderr, "no reference for %s\n", name); exit(3); }
static double clamp(double x, double a, double b) { return std::fmin(std::fmax(x, a), b); }

typedef double (*fn1)(double); typedef double (*fn2)(double, double); typedef double (*fn3)(double, double, double);
static const std::unordered_map<std::string, fn1> ones = {
    {"fabs", [](double x) { return std::fabs(x); }}, {"sqrt", [](double x) { return std::sqrt(x); }}, {"rsqrt", [](double x) { return 1 / std::sqrt(x); }},
    {"floor", [](double x) { return std::floor(x); }}, {"ceil", [](double x) { return std::ceil(x); }}, {"trunc", [](double x) { return std::trunc(x); }},
    {"rint", [](double x) { return std::nearbyint(x); }}, {"round", [](double x) { return std::round(x); }},
    {"fract", [](double x) { return x - std::floor(x); }}, {"saturate", [](double x) { return clamp(x, 0, 1); }},
    {"sin", [](double x) { return std::sin(x); }}, {"cos", [](double x) { return std::cos(x); }}, {"tan", [](double x) { return std::tan(x); }},
    {"asin", [](double x) { return std::asin(x); }}, {"acos", [](double x) { return std::acos(x); }}, {"atan", [](double x) { return std::atan(x); }},
    {"sinh", [](double x) { return std::sinh(x); }}, {"cosh", [](double x) { return std::cosh(x); }}, {"tanh", [](double x) { return std::tanh(x); }},
    {"exp", [](double x) { return std::exp(x); }}, {"exp2", [](double x) { return std::exp2(x); }}, {"exp10", [](double x) { return std::pow(10, x); }},
    {"log", [](double x) { return std::log(x); }}, {"log2", [](double x) { return std::log2(x); }}, {"log10", [](double x) { return std::log10(x); }},
    {"sign", [](double x) { return x > 0 ? 1. : x < 0 ? -1. : 0.; }},
};
static const std::unordered_map<std::string, fn2> twos = {
    {"fmax", [](double a, double b) { return std::fmax(a, b); }}, {"fmin", [](double a, double b) { return std::fmin(a, b); }},
    {"pow", [](double a, double b) { return std::pow(a, b); }}, {"powr", [](double a, double b) { return std::pow(a, b); }},
    {"atan2", [](double a, double b) { return std::atan2(a, b); }}, {"fmod", [](double a, double b) { return std::fmod(a, b); }},
    {"step", [](double a, double b) { return b < a ? 0. : 1.; }},
};
static const std::unordered_map<std::string, fn3> threes = {
    {"fma", [](double a, double b, double c) { return a * b + c; }}, {"mix", [](double a, double b, double c) { return a + (b - a) * c; }},
    {"clamp", clamp}, {"fmax3", [](double a, double b, double c) { return std::fmax(a, std::fmax(b, c)); }},
    {"fmin3", [](double a, double b, double c) { return std::fmin(a, std::fmin(b, c)); }},
    {"smoothstep", [](double a, double b, double x) { const double t = clamp((x - a) / (b - a), 0, 1); return t * t * (3 - 2 * t); }},
};

static const sampler *sampler_of(const void *p) {
    if (p == &read_sampler || (p >= (const void *)samplers && p < (const void *)(samplers + MAX_ITEMS))) return (const sampler *)p;
    static std::unordered_map<const void *, sampler> known; /* constexpr samplers: 64 bits in the shader */
    auto it = known.find(p);
    if (it != known.end()) return &it->second;
    uint64_t bits;
    memcpy(&bits, p, 8);
    static const uint32_t modes[8] = {4, 0, 2, 3, 5, 1, 0, 0};
    sampler s = {(bits >> 9 & 1) != 0, !(bits >> 15 & 1), {modes[bits & 7], modes[bits >> 3 & 7], modes[bits >> 6 & 7]}};
    return &(known[p] = s);
}

static void coordinates(const void *p, type t, int n, int *to) { for (int i = 0; i < n; i++) to[i] = (int)get(p, t, i); }

extern "C" void air_call(const char *full, void **a, void *ret) {
    std::string name = full + 4;
    std::vector<std::string> part;
    for (size_t at = 0; at <= name.size();) { size_t dot = name.find('.', at); if (dot == std::string::npos) dot = name.size(); part.push_back(name.substr(at, dot - at)), at = dot + 1; }
    std::string op = part[0];
    if (!op.compare(0, 5, "fast_")) op = op.substr(5);
    const type last = parse_type(part.back());
    if (op == "convert") { /* convert.TO_KIND.TO.FROM_KIND.FROM */
        type to = parse_type(part[2]), from = parse_type(part[4]);
        to.kind = part[1][0], from.kind = part[3][0];
        for (int i = 0; i < to.n; i++) set(ret, to, i, get(a[0], from, i));
        return;
    }
    if (last.kind == 'f' || part.size() < 3) {
        auto one = ones.find(op); auto two = twos.find(op); auto three = threes.find(op);
        if (one != ones.end()) { for (int i = 0; i < last.n; i++) set(ret, last, i, one->second(get(a[0], last, i))); return; }
        if (two != twos.end()) { for (int i = 0; i < last.n; i++) set(ret, last, i, two->second(get(a[0], last, i), get(a[1], last, i))); return; }
        if (three != threes.end()) { for (int i = 0; i < last.n; i++) set(ret, last, i, three->second(get(a[0], last, i), get(a[1], last, i), get(a[2], last, i))); return; }
    }
    fiber &f = fibers[running];
    if (op == "dot") { double s = 0; for (int i = 0; i < last.n; i++) s += get(a[0], last, i) * get(a[1], last, i); set(ret, last, 0, s); return; }
    if (op == "any" || op == "all") { bool r = op == "all"; for (int i = 0; i < last.n; i++) { const bool v = get(a[0], last, i) != 0; r = op == "all" ? r && v : r || v; } *(uint8_t *)ret = r; return; }
    if (part.size() == 3 && op.find("_texture_") == std::string::npos && (part[1] == "s" || part[1] == "u")) {
        type t = last; t.kind = part[1][0];
        for (int i = 0; i < t.n; i++) {
            const double x = get(a[0], t, i);
            if (op == "abs") set(ret, t, i, std::fabs(x));
            else if (op == "min") set(ret, t, i, std::fmin(x, get(a[1], t, i)));
            else if (op == "max") set(ret, t, i, std::fmax(x, get(a[1], t, i)));
            else if (op == "clamp") set(ret, t, i, clamp(x, get(a[1], t, i), get(a[2], t, i)));
            else unknown(full);
        }
        return;
    }
    if (op == "dfdx" || op == "dfdy" || op == "fwidth") {
        for (int i = 0; i < last.n; i++) f.value[i] = get(a[0], last, i);
        sync_group();
        const size_t me = running;
        for (int i = 0; i < last.n; i++) {
            const double x = fibers[me | 1].value[i] - fibers[me & ~1ul].value[i], y = fibers[me | 2].value[i] - fibers[me & ~2ul].value[i];
            set(ret, last, i, op == "dfdx" ? x : op == "dfdy" ? y : std::fabs(x) + std::fabs(y));
        }
        sync_group();
        return;
    }
    if (op == "wg" || op == "simdgroup") { sync_group(); return; }
    if (op.compare(0, 5, "simd_") == 0 || op.compare(0, 5, "quad_") == 0) {
        for (int i = 0; i < 2; i++) f.in[i] = a[i];
        sync_group();
        const std::string what = op.substr(5);
        const size_t size = op[0] == 'q' ? 4 : T.simd, me = running, base = me / size * size;
        const int lane = (int)(me - base), lanes = (int)std::min<size_t>(size, T.threads[0] * T.threads[1] * T.threads[2] - base);
        const auto of = [&](int l, int i, int from = 0) { return l >= 0 && l < lanes ? get(fibers[base + l].in[from], last, i) : 0.; };
        double r[4] = {0, 0, 0, 0};
        if (what == "is_first") { sync_group(); *(uint8_t *)ret = lane == 0; return; }
        for (int i = 0; i < last.n; i++) {
            const int delta = what.compare(0, 7, "shuffle") == 0 ? *(uint16_t *)a[what.find("fill") != std::string::npos ? 2 : 1] : 0;
            if (what == "broadcast_first") r[i] = of(0, i);
            else if (what == "shuffle_xor") r[i] = of(lane ^ delta, i);
            else if (what == "shuffle_down") r[i] = of(size == 4 ? (lane + delta) & 3 : lane + delta, i); /* down: from a higher lane */
            else if (what == "shuffle_rotate_down") r[i] = of((lane + delta) % (int)size, i);
            else if (what == "shuffle_and_fill_down") {
                const int modulo = *(uint16_t *)a[3], first = lane / modulo * modulo, from = lane - first + delta;
                r[i] = from < modulo ? of(first + from, i) : of(first + from - modulo, i, 1);
            } else if (what == "sum" || what == "prefix_inclusive_sum") {
                for (int l = 0; l < (what == "sum" ? lanes : lane + 1); l++) r[i] += of(l, i);
            } else if (what == "max" || what == "min") {
                r[i] = of(0, i);
                for (int l = 1; l < lanes; l++) r[i] = what == "max" ? std::fmax(r[i], of(l, i)) : std::fmin(r[i], of(l, i));
            } else unknown(full);
        }
        for (int i = 0; i < last.n; i++) set(ret, last, i, r[i]);
        sync_group();
        return;
    }
    if (op == "atomic") { /* the threads take turns, so nothing comes between. air.atomic.global.add.u.i32: pointer, value, order, ... */
        uint32_t *const p = *(uint32_t **)a[0], old = *p, v = *(uint32_t *)a[1];
        const std::string &what = part[2];
        const bool is_signed = part[3] == "s";
        if (what == "load") {}
        else if (what == "store" || what == "xchg") *p = v;
        else if (what == "add") *p += v;
        else if (what == "sub") *p -= v;
        else if (what == "and") *p &= v;
        else if (what == "or") *p |= v;
        else if (what == "xor") *p ^= v;
        else if (what == "max") *p = is_signed ? (uint32_t)std::max((int32_t)old, (int32_t)v) : std::max(old, v);
        else if (what == "min") *p = is_signed ? (uint32_t)std::min((int32_t)old, (int32_t)v) : std::min(old, v);
        else unknown(full);
        if (what != "store") memcpy(ret, &old, 4);
        if (watching) by_atomic(p, 4);
        return;
    }
    if (op == "get_simdgroup_size") { set(ret, last, 0, T.simd); return; }
    if (op == "discard_fragment") { f.discarded = true; return; }
    if (op == "is_function_constant_defined") { *(uint8_t *)ret = 1; return; }
    if (op == "normalize_function_constant_predicate") { *(uint8_t *)ret = *(uint8_t *)a[0] != 0; return; }
    if (op == "get_read_sampler") { *(const void **)ret = &read_sampler; return; }
    if (!op.compare(0, 16, "get_null_texture")) { *(const void **)ret = &null_texture; return; }
    if (op == "unpack" && part[1] == "unorm4x8") { const uint32_t v = *(uint32_t *)a[0]; for (int i = 0; i < 4; i++) set(ret, last, i, (v >> 8 * i & 255) / 255.); return; }
    if (op == "imageblock_data") {
        const uint16_t *c = *(uint16_t(*)[2])a[0];
        *(void **)ret = imageblock.data() + (c[1] * T.imageblock[0] + c[0]) * (imageblock.size() / (T.imageblock[0] * T.imageblock[1]));
        return;
    }
    if (op == "write_imageblock_slice_to_texture_2d") { /* texture, imageblock member, a region is given, its origin and size, place, level, ... */
        const texture *t = *(const texture **)a[0];
        const uint16_t *o = (uint16_t *)a[3], *s = (uint16_t *)a[4], *d = (uint16_t *)a[5];
        if (*(uint16_t *)a[6]) return; /* the test's textures that are written have one level */
        const size_t pixel = imageblock.size() / (T.imageblock[0] * T.imageblock[1]), member = (size_t)(*(uint8_t **)a[1] - imageblock.data()) % pixel;
        for (int y = 0; y < s[1]; y++)
            for (int x = 0; x < s[0]; x++) {
                vec4 c;
                for (int i = 0; i < 4; i++) c.v[i] = get(imageblock.data() + ((o[1] + y) * T.imageblock[0] + o[0] + x) * pixel + member, last, i);
                put(t, d[0] + x, d[1] + y, 0, c);
            }
        return;
    }
    const size_t dim = op.find("_texture_");
    if (dim != std::string::npos) {
        const std::string what = op.substr(0, dim), kind = op.substr(dim + 9);
        const texture *t = *(const texture **)a[0];
        const int dims = kind[0] - '0';
        const bool array = kind.find("array") != std::string::npos;
        if (kind.size() > 2 && !array) unknown(full);
        type index = {2, 's', 32};
        if (part.size() > 2 && part[1] == "i16") index.bits = 16, index.kind = 'u';
        type value = last;
        if (part.size() > 2 && (part[1] == "u" || part[1] == "s")) value.kind = part[1][0];
        if (what == "get_width") { *(uint32_t *)ret = t->width; return; }
        if (what == "get_height") { *(uint32_t *)ret = t->height; return; }
        if (what == "get_depth" || what == "get_array_size") { *(uint32_t *)ret = t->layers; return; }
        if (what == "get_num_mip_levels") { *(uint32_t *)ret = 1; return; }
        if (what == "sample") { /* texture, sampler, place, [layer], has offset, offset, ... */
            const type coord = {dims, 'f', 32}, off = {dims, 's', 32};
            double c[3] = {0, 0, 0};
            int o[3] = {0, 0, 0}, layer = array ? *(int32_t *)a[3] : 0;
            for (int i = 0; i < dims; i++) c[i] = get(a[2], coord, i);
            if (*(uint8_t *)a[array ? 4 : 3] & 1) coordinates(a[array ? 5 : 4], off, dims, o);
            const vec4 r = sample(t, sampler_of(*(const void **)a[1]), c[0], c[1], c[2], layer, o);
            for (int i = 0; i < 4; i++) set(ret, value, i, r.v[i]);
            *((uint8_t *)ret + 4 * value.bits / 8) = 1;
            return;
        }
        if (what == "read" && !array) { /* texture, sampler, place, offset?, level, access */
            int c[3] = {0, 0, 0};
            coordinates(a[2], index, dims, c);
            const uint32_t level = index.bits == 16 ? *(uint16_t *)a[4] : *(uint32_t *)a[4]; /* the textures have one */
            const vec4 r = level ? vec4{} : texel(t, c[0], c[1], c[2]);
            for (int i = 0; i < 4; i++) set(ret, value, i, r.v[i]);
            *((uint8_t *)ret + 4 * value.bits / 8) = 1;
            return;
        }
        if (what == "write" && !array) {
            int c[3] = {0, 0, 0};
            vec4 v;
            coordinates(a[1], index, dims, c);
            for (int i = 0; i < 4; i++) v.v[i] = get(a[2], value, i);
            put(t, c[0], c[1], c[2], v);
            return;
        }
    }
    unknown(full);
}

/* ---- running a function ---- */
static void (*entry)(void **, void **);
static bool off[MAX_ARGS];
static uint32_t px, py;

static type target_type(uint32_t i) { const uint32_t f = T.target[i].format; return {4, f == 115 || f == 125 ? 'f' : 'u', f >= 123 ? 32 : 16}; }

static void call() {
    const size_t me = running;
    fiber &f = fibers[me];
    void *args[MAX_ARGS], *results[16];
    alignas(16) uint8_t values[MAX_ARGS][64], out[16][16];
    memset(values, 0, sizeof(values)), memset(out, 0, sizeof(out));
    if (T.stage) f.position[0] = px + (me & 1), f.position[1] = py + (me >> 1);
    for (uint32_t i = 0; i < T.args; i++) {
        const auto &g = T.arg[i];
        args[i] = values[i];
        const type t = {(int)g.components, 'f', (int)g.bits};
        switch (g.kind) {
        case ARG_BUFFER: args[i] = off[i] ? zeros : buffers[g.a].data(); break;
        case ARG_TEXTURE: args[i] = off[i] ? &null_texture : &textures[g.a]; break;
        case ARG_SAMPLER: args[i] = &samplers[g.a]; break;
        case ARG_THREADGROUP: args[i] = group_memory[g.a].data(); break;
        case ARG_VARYING: { /* value + x * dx + y * dy at the pixel's centre */
            const float *p = (const float *)g.data.data;
            for (int c = 0; c < t.n; c++) set(values[i], t, c, off[i] ? 0 : p[c] + p[4 + c] * (f.position[0] + .5) + p[8 + c] * (f.position[1] + .5));
            break;
        }
        case ARG_POSITION: {
            const double p[4] = {f.position[0] + .5, f.position[1] + .5, .5, 1};
            for (int c = 0; c < t.n; c++) set(values[i], t, c, p[c]);
            break;
        }
        case ARG_TARGET: {
            const uint8_t *p = targets[g.a].data() + target_type(g.a).bits / 2 * (f.position[1] * T.width + f.position[0]);
            for (int c = 0; c < t.n; c++) set(values[i], T.target[g.a].format != 115 ? type{4, 'u', (int)g.bits} : t, c, get(p, target_type(g.a), c));
            break;
        }
        case ARG_ATTRIBUTE: {
            const float *p = (const float *)(T.vertices.data + T.stride * f.position[0] + *(const uint32_t *)g.data.data);
            for (int c = 0; c < t.n; c++) set(values[i], t, c, off[i] ? 0 : p[c]);
            break;
        }
        case ARG_SYSTEM: {
            const uint32_t *w = T.threads, total = w[0] * w[1] * w[2];
            uint32_t v[3] = {0, 0, 0};
            for (int c = 0; c < 3; c++) switch (g.a) {
                case 0: v[c] = f.position[c] + f.group[c] * w[c]; break;       /* thread_position_in_grid */
                case 1: v[c] = f.position[c]; break;                           /* thread_position_in_threadgroup */
                case 2: v[c] = f.group[c]; break;                              /* threadgroup_position_in_grid */
                case 3: v[c] = w[c]; break;                                    /* threads_per_threadgroup */
                case 4: v[c] = T.groups[c]; break;                             /* threadgroups_per_grid */
                case 5: v[c] = f.index; break;                                 /* thread_index_in_threadgroup */
                case 6: v[c] = f.index % T.simd; break;                        /* thread_index_in_simdgroup */
                case 7: v[c] = f.index / T.simd; break;                        /* simdgroup_index_in_threadgroup */
                case 8: v[c] = (total + T.simd - 1) / T.simd; break;           /* simdgroups_per_threadgroup */
                case 9: v[c] = f.index % 4; break;                             /* thread_index_in_quadgroup */
                case 10: v[c] = f.index / 4; break;                            /* quadgroup_index_in_threadgroup */
                case 11: v[c] = 1; break;                                      /* front_facing */
                case 12: v[c] = T.simd; break;                                 /* threads_per_simdgroup */
                case 14: v[c] = f.position[0]; break;                          /* vertex_id */
                case 15: v[c] = f.position[1]; break;                          /* instance_id */
                case 13: v[c] = T.groups[c] * w[c]; break;                     /* threads_per_grid */
                }
            for (uint32_t c = 0; c < g.components; c++) set(values[i], type{1, 'u', (int)g.bits}, (int)c, v[c]);
            break;
        }
        }
    }
    for (int i = 0; i < 16; i++) results[i] = out[i];
    entry(args, results);
    if (T.stage && !f.discarded)
        for (uint32_t i = 0; i < T.results; i++) {
            const uint32_t n = T.result[i].target & 255;
            uint8_t *p = targets[n].data() + target_type(n).bits / 2 * (f.position[1] * T.width + f.position[0]);
            const type to = target_type(n), from = {4, to.kind, (int)T.result[i].bits};
            for (uint32_t c = 0; c < T.result[i].components; c++) set(p, to, (int)c, get(out[T.stage == 2 ? T.result[i].target >> 8 : i], from, (int)c));
        }
    f.done = true;
}

static void in_grid() { /* dispatchThreads: the threads outside do not run */
    const fiber &f = fibers[running];
    for (int c = 0; c < 3; c++) if (f.position[c] + f.group[c] * T.threads[c] >= T.grid[c]) { fibers[running].done = true; return; }
    call();
}
int main(int argc, char **argv) {
    /* Metal's compiler marks its shaders with air.compile.denorms_disable: 32-bit numbers below the normal ones are zero, 16-bit ones stay */
    uint64_t control;
    asm volatile("mrs %0, fpcr" : "=r"(control));
    asm volatile("msr fpcr, %0" : : "r"(control | 1ull << 24));
    backwards = argc > 4 && !strcmp(argv[4], "backwards"), watching = argc > 4 && !strcmp(argv[4], "watch"), nudge = argc > 4 ? atof(argv[4]) : 0;
    if (argc < 4) return 2;
    size_t size;
    case_read(case_file(argv[1], &size), &T);
    void *library = dlopen(argv[2], RTLD_NOW);
    if (!library) { fprintf(stderr, "%s\n", dlerror()); return 2; }
    entry = (void (*)(void **, void **))dlsym(library, "test_entry");
    static uint32_t pixel;
    for (uint32_t i = 0; i < T.args; i++) {
        if (T.arg[i].kind == ARG_ZERO && T.arg[i].a) pixel = T.arg[i].a;
        if (!T.arg[i].predicate.size) continue;
        const std::string name((const char *)T.arg[i].predicate.data, T.arg[i].predicate.size);
        const uint8_t *p = (const uint8_t *)dlsym(library, name.c_str());
        if (!p) { fprintf(stderr, "no %s\n", name.c_str()); return 2; }
        off[i] = !(*p & 1);
    }
    for (uint32_t i = 0; i < T.buffers; i++) buffers[i].assign(T.buffer[i].data.data, T.buffer[i].data.data + T.buffer[i].data.size);
    for (uint32_t i = 0; i < T.textures; i++) {
        const auto &t = T.texture[i];
        uint8_t *data = (uint8_t *)malloc(t.data.size);
        memcpy(data, t.data.data, t.data.size), textures[i] = {t.kind, t.width, t.height, t.layers, t.format, data};
    }
    for (uint32_t i = 0; i < T.samplers; i++) samplers[i] = {T.sampler[i].linear != 0, T.sampler[i].normalized != 0, {T.sampler[i].address, T.sampler[i].address, T.sampler[i].address}};
    for (uint32_t i = 0; i < T.entries; i++) {
        const auto &e = T.entry[i];
        const void *const what[] = {buffers[e.what ? 0 : e.item].data(), &textures[e.what == 1 ? e.item : 0], &samplers[e.what == 2 ? e.item : 0]};
        memcpy(buffers[e.buffer].data() + 8 * e.id, &what[e.what], 8);
    }
    for (uint32_t i = 0; i < T.targets; i++) targets[i].assign(T.target[i].data.data, T.target[i].data.data + T.target[i].data.size);
    if (T.stage == 0) {
        const uint32_t n = T.threads[0] * T.threads[1] * T.threads[2];
        const uint32_t all = T.groups[0] * T.groups[1] * T.groups[2];
        const auto watch = [](const uint8_t *p, size_t bytes) { watched.push_back({p, {p, p + bytes}, std::vector<uint32_t>(bytes), std::vector<uint32_t>(bytes), std::vector<bool>(bytes)}); };
        for (uint32_t i = 0; watching && i < T.buffers; i++) watch(buffers[i].data(), buffers[i].size());
        for (uint32_t i = 0; watching && i < T.textures; i++) watch((const uint8_t *)textures[i].data, T.texture[i].data.size);
        for (uint32_t k = 0; k < all; k++) {
            const uint32_t g = backwards ? all - 1 - k : k;
            group_number = g;
            imageblock.assign(T.imageblock[0] * T.imageblock[1] * pixel, backwards ? 0x35 : 0);
            for (uint32_t i = 0; i < T.threadgroups; i++) group_memory[i].assign(T.threadgroup[i].size, backwards ? 0x35 : 0);
            if (fibers.size() < n) run_group(n, [] { fibers[running].done = true; });
            for (uint32_t i = 0; i < n; i++) {
                fiber &f = fibers[i];
                f.index = i, f.position[0] = i % T.threads[0], f.position[1] = i / T.threads[0] % T.threads[1], f.position[2] = i / (T.threads[0] * T.threads[1]);
                f.group[0] = g % T.groups[0], f.group[1] = g / T.groups[0] % T.groups[1], f.group[2] = g / (T.groups[0] * T.groups[1]);
            }
            run_group(n, T.grid[0] ? in_grid : call);
        }
    } else
        for (py = 0; py < T.height; py += 2)
            for (px = 0; px < T.width; px += 2) run_group(4, call);
    for (written &w : watched) /* their bytes get another value: compare.py leaves them out */
        for (size_t i = 0; i < w.was.size(); i++) if (w.shared[i]) *const_cast<uint8_t *>(w.now + i) ^= 0xff;
    FILE *out = fopen(argv[3], "wb");
    for (uint32_t i = 0; i < T.entries; i++) memcpy(buffers[T.entry[i].buffer].data() + 8 * T.entry[i].id, T.buffer[T.entry[i].buffer].data.data + 8 * T.entry[i].id, 8);
    for (uint32_t i = 0; i < T.buffers; i++) if (T.buffer[i].out) case_out(out, buffers[i].data(), (uint32_t)buffers[i].size());
    for (uint32_t i = 0; i < T.textures; i++) if (T.texture[i].out) case_out(out, textures[i].data, T.texture[i].data.size);
    for (uint32_t i = 0; i < T.targets; i++) case_out(out, targets[i].data(), (uint32_t)targets[i].size());
    fclose(out);
    return 0;
}
