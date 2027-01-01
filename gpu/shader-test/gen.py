"""gen.py OUT NAME=FUNCTION.ll,FUNCTION.air [key=value...] ...: writes test cases for Apple's shader functions.

For each case OUT/NAME.case (inputs, for reference.cpp and run_cases.c) and OUT/NAME.ll (the function as a library for this computer's CPU).
What a function takes is in its AIR metadata. Buffers and textures get made-up contents that fit the types there.

Keys: c=SET (function constants, 0: all 0, 1: all 1, else a mix), k=INDEX:VALUE/INDEX:VALUE... (set these, on top), s=SEED, i=WxH (pixels in the imageblock, else as threads), t=WxHxD (threads in a
group), g=WxHxD (groups), l=N (lanes in a SIMD group: 16 for the GPU, 4 for on_cpu), r=LOW:HIGH (range of floats), b=BUFFER.OFFSET:TYPE:VALUE/... (put a value into a buffer), w=WxH (texture size),
b=BUFFER.OFFSET:gamma:POWER (a table of 32,768 halves, entry i is for the half with the bits 2 * i), v=NAME (this input of a fragment function is the pixel's position),
p=N (a vertex function's outputs from 8 * N on)
"""
import math
import random
import re
import signal
import struct
import subprocess
import sys
from pathlib import Path

SCALAR = {"half": ("e", 2), "float": ("f", 4), "uchar": ("B", 1), "char": ("b", 1), "bool": ("B", 1), "ushort": ("H", 2), "short": ("h", 2),
          "uint": ("I", 4), "int": ("i", 4), "ulong": ("Q", 8), "long": ("q", 8)}
KINDS = {"1d": 1, "1d_array": 2, "2d": 0, "2d_array": 3, "3d": 4}
SYSTEM = {"air.thread_position_in_grid": 0, "air.thread_position_in_threadgroup": 1, "air.threadgroup_position_in_grid": 2,
          "air.threads_per_threadgroup": 3, "air.dispatch_threads_per_threadgroup": 3, "air.threadgroups_per_grid": 4,
          "air.thread_index_in_threadgroup": 5, "air.thread_index_in_simdgroup": 6, "air.simdgroup_index_in_threadgroup": 7,
          "air.simdgroups_per_threadgroup": 8, "air.thread_index_in_quadgroup": 9, "air.quadgroup_index_in_threadgroup": 10, "air.front_facing": 11,
          "air.threads_per_simdgroup": 12, "air.threads_per_grid": 13, "air.vertex_id": 14, "air.instance_id": 15}
ZERO, TARGET, THREADGROUP, ATTRIBUTE = 6, 7, 8, 9


class Skip(Exception):
    pass


def too_long(*_):
    raise Skip("takes too long")


signal.signal(signal.SIGALRM, too_long)


def split(text):
    """Splits at commas that are in no bracket or string."""
    out, depth, start, quoted = [], 0, 0, False
    for i, c in enumerate(text):
        if c == '"':
            quoted = not quoted
        elif quoted:
            pass
        elif c in "([{<":
            depth += 1
        elif c in ")]}>":
            depth -= 1
        elif c == "," and not depth:
            out.append(text[start:i].strip())
            start = i + 1
    if text[start:].strip():
        out.append(text[start:].strip())
    return out


def first_type(text):
    """The type that a parameter or a definition begins with, and the rest."""
    text = text.strip()
    if text[0] in "<{[":
        depth = 0
        quoted = False
        for i, c in enumerate(text):
            if c == '"':
                quoted = not quoted
            if quoted:
                continue
            depth += (c in "<{[") - (c in ">}]")
            if not depth:
                return text[:i + 1], text[i + 1:]
    m = re.match(r'ptr addrspace\(\d+\)|%"[^"]*"|%[\w.]+|\w+', text)
    return m[0], text[m.end():]


class Module:
    def __init__(self, path):
        self.lines = Path(path).read_text().split("\n")
        self.md = {}
        for line in self.lines:
            m = re.match(r'!([\w.]+) = (?:distinct )?!\{(.*)\}$', line)
            if m:
                self.md[m[1]] = split(m[2])
        self.stage = next((s for s in ("kernel", "fragment", "vertex") if "air." + s in self.md), None)
        self.function, self.outputs, self.inputs = [x for x in self.md[self.md["air." + self.stage][0][1:]]][:3]
        self.function = re.search(r'@("?)([^"]*)\1$', self.function)[2]
        line = next(x for x in self.lines if re.match(r'define .*@"?%s"?\(' % re.escape(self.function), x))
        head, tail = re.match(r'define (.*?)@"?%s"?(\(.*)$' % re.escape(self.function), line).groups()
        head = re.sub(r'^((dso_local|internal|fastcc|noundef|nofpclass\([^)]*\)|zeroext|local_unnamed_addr) )*', "", head)
        self.returns = first_type(head)[0]
        depth = 0
        for i, c in enumerate(tail):
            depth += (c == "(") - (c == ")")
            if not depth:
                break
        self.params = [first_type(p)[0] for p in split(tail[1:i])]

    def node(self, ref):
        return self.md[ref.lstrip("!")]


def words(node):
    """A metadata node as plain Python values."""
    out = []
    for x in node:
        if x.startswith('!"'):
            out.append(x[2:-1])
        elif re.match(r"i\d+ ", x):
            v = x.split(" ")[1]
            out.append({"true": 1, "false": 0}.get(v, v) if not re.match(r"-?\d", v) else int(v))
        else:
            out.append(x)
    return out


def after(node, key, n=1):
    i = node.index(key)
    return node[i + 1] if n == 1 else node[i + 1:i + 1 + n]


def shape(name):
    m = re.match(r"(?:packed_)?([a-z]+)(\d)?(?:x(\d))?$", name)
    if not m or m[1] not in SCALAR:
        return None
    return m[1], int(m[2] or 1), int(m[3] or 1), name.startswith("packed_")


class Fill:
    def __init__(self, rng, low, high):
        self.rng, self.low, self.high = rng, low, high

    def scalar(self, kind):
        if kind in ("half", "float"):
            return struct.pack(SCALAR[kind][0], self.rng.uniform(self.low, self.high))
        return struct.pack(SCALAR[kind][0], self.rng.randrange(2) if kind == "bool" else self.rng.randrange(3))

    def value(self, data, at, name):
        s = shape(name)
        if not s:
            return False
        kind, rows, columns, packed = s
        size = SCALAR[kind][1]
        if columns > 1:
            rows, columns = columns, rows
        stride = size * (4 if rows == 3 and not packed else rows)
        for c in range(columns):
            for r in range(rows):
                p = at + c * stride + r * size
                data[p:p + size] = self.scalar(kind)
        return True

    def struct(self, module, data, base, info, entry=None):
        """entry(at, its AIR node): called for each pointer, texture and sampler in an argument buffer"""
        node = words(info)
        i, nested = 0, None
        while i < len(node):
            if node[i] == "air.struct_type_info":  # of the member that follows
                nested = module.node(node[i + 1])
                i += 2
                continue
            if node[i] == "air.indirect_argument":  # of the member before
                i += 2
                continue
            if isinstance(node[i], str) or i + 5 > len(node):
                raise Skip("struct member " + str(node[i]))
            offset, size, count, kind = node[i:i + 4]
            i += 5
            argument = words(module.node(node[i + 1])) if i < len(node) and node[i] == "air.indirect_argument" and isinstance(node[i + 1], str) else [0, ""]
            for k in range(max(count, 1)):
                at = base + offset + k * size
                if at + size > len(data):
                    break
                if argument[1] in ("air.buffer", "air.texture", "air.sampler", "air.indirect_buffer"):
                    entry(at, argument)
                elif nested:
                    self.struct(module, data, at, nested, entry)
                elif not self.value(data, at, kind):
                    pass  # bytes that nobody described stay zero
            nested = None


def half(v):
    return struct.pack("e", v)


def picture(rng, w, h, layers, kind, opaque=False):
    """Smooth, so that the few bits a GPU has for the place between two texels hardly matter. Premultiplied like the desktop's."""
    out = bytearray()
    f = [(rng.uniform(.05, .35), rng.uniform(.05, .35), rng.uniform(.1, 1), rng.uniform(0, 6.28)) for _ in range(4)]
    for z in range(layers):
        for y in range(h):
            for x in range(w):
                if kind == "uint":
                    out += struct.pack("4H", *[int((x * 7 + y * 13 + z * 5 + i) % 4) for i in range(4)])
                    continue
                v = [.5 + .45 * math.sin(a * x + b * y + c * z + d) for a, b, c, d in f]
                a = 1.0 if opaque else v[3]
                out += struct.pack("4e", v[0] * a, v[1] * a, v[2] * a, a)
    return bytes(out)


def constants(module, chosen, extra):
    """(index, bytes, symbol, LLVM initialiser) of each function constant."""
    out = []
    for ref in module.md.get("air.function_constants", []):
        node = words(module.node(ref))
        symbol = re.search(r'@("?)([^"]*)\1$', node[0])[2]
        kind, rows, _, _ = shape(node[1])
        index = node[3]
        values = []
        for i in range(rows):
            hashed = ((chosen * 0x9E3779B1) ^ ((index * 8 + i) * 0x85EBCA77)) & 0xFFFFFFFF
            hashed = ((hashed ^ hashed >> 15) * 0xC2B2AE3D) & 0xFFFFFFFF
            v = chosen if chosen < 2 else (hashed ^ hashed >> 16) & 1
            if index in extra:
                v = extra[index][i] if i < len(extra[index]) else 0
            values.append(v)
        data = b"".join(struct.pack(SCALAR[kind][0], v) for v in values)
        llvm = {"half": "half", "float": "float"}.get(kind, "i%d" % (8 * SCALAR[kind][1]))
        text = [("%s %s" % (llvm, "%e" % v if llvm in ("half", "float") else v)) for v in values]
        init = text[0] if rows == 1 else "<%d x %s> <%s>" % (rows, llvm, ", ".join(text))
        out.append((index, data.ljust(16, b"\0"), symbol, init))
    return out


def is_off(module, fixed, node):
    """Whether an argument or output that depends on a function constant is left out. node: with "air.function_constant" and its predicate"""
    wanted = words(module.node(node[node.index("air.function_constant") + 1]))[2]
    for ref in module.md.get("air.function_constants", []):
        c = words(module.node(ref))
        if c[2] == wanted:
            return not any(next(value for _, value, symbol, _ in fixed if symbol == re.search(r'@("?)([^"]*)\1$', c[0])[2]))
    raise Skip("a predicate that is no function constant")


def library(module, fixed, path):
    """The function for the CPU: air.* functions become calls of air_call(), and test_entry() takes the arguments as an array of pointers."""
    out, names = [], []
    init = {symbol: value for _, _, symbol, value in fixed}
    for line in module.lines:
        if line.startswith("target "):
            continue
        m = re.match(r'@("?)([^" ]+)\1 = (.*)$', line)
        if m and m[2] in init:
            section = re.sub(r'.*externally_initialized constant .*$', "", line)
            del section
            line = '@"%s" = addrspace(2) global %s' % (m[2], init[m[2]])
        elif m and (m[2].startswith("__metal_implicit_fc_pred") or "addrspace(3)" in line):
            line = re.sub(r"= internal (unnamed_addr )?", "= ", line)
        elif re.match(r"(declare|define) .*@air\.", line):
            head, tail = re.match(r'declare (.*?)@(air\.[\w.]+\(.*)$', line).groups()
            head = re.sub(r'^((noundef|zeroext|signext|nofpclass\([^)]*\)|range\([^)]*\)|captures\([^)]*\)|noalias) )*', "", head)
            name, tail = tail.split("(", 1)
            depth = 1
            for i, c in enumerate(tail):
                depth += (c == "(") - (c == ")")
                if not depth:
                    break
            params = [first_type(p)[0] for p in split(tail[:i])]
            returns = first_type(head)[0]
            n = len(names)
            names.append(name)
            body = ["define %s @%s(%s) noinline {" % (returns, name, ", ".join("%s %%a%d" % (p, k) for k, p in enumerate(params))),
                    "  %%list = alloca [%d x ptr], align 16" % max(len(params), 1), "  %ret = alloca [64 x i8], align 16"]
            for k, p in enumerate(params):
                m1 = re.match(r"(?:<(\d+) x i1>|i1)$", p)
                value = "%s %%a%d" % (p, k)
                if m1:
                    wide = "<%s x i8>" % m1[1] if m1[1] else "i8"
                    body.append("  %%z%d = zext %s to %s" % (k, value, wide))
                    value = "%s %%z%d" % (wide, k)
                body += ["  %%p%d = alloca %s, align 16" % (k, value.rsplit(" ", 1)[0]), "  store %s, ptr %%p%d, align 16" % (value, k),
                         "  %%l%d = getelementptr ptr, ptr %%list, i64 %d" % (k, k), "  store ptr %%p%d, ptr %%l%d" % (k, k)]
            body.append("  call void @air_call(ptr @test_name.%d, ptr %%list, ptr %%ret)" % n)
            if returns == "void":
                body.append("  ret void")
            elif returns == "i1":
                body += ["  %r = load i8, ptr %ret", "  %t = trunc i8 %r to i1", "  ret i1 %t"]
            else:
                body += ["  %%r = load %s, ptr %%ret, align 16" % returns, "  ret %s %%r" % returns]
            line = "\n".join(body + ["}"])
        else:  # the reference does what the shader says, without the liberties of fast math
            line = re.sub(r"\b(fast|nnan|ninf|nsz|arcp|contract|afn|reassoc) ", "", line) if line.startswith("  ") else line
        out.append(line)
    for i, name in enumerate(names):
        out.append('@test_name.%d = private constant [%d x i8] c"%s\\00"' % (i, len(name) + 1, name))
    out.append("declare void @air_call(ptr, ptr, ptr)")
    body = ["define void @test_entry(ptr %a, ptr %r) {"]
    for i, p in enumerate(module.params):
        body += ["  %%x%d = getelementptr ptr, ptr %%a, i64 %d" % (i, i), "  %%y%d = load ptr, ptr %%x%d" % (i, i)]
        if p.startswith("ptr addrspace"):
            body.append("  %%v%d = addrspacecast ptr %%y%d to %s" % (i, i, p))
        elif p == "i1":
            body += ["  %%w%d = load i8, ptr %%y%d" % (i, i), "  %%v%d = trunc i8 %%w%d to i1" % (i, i)]
        else:
            body.append("  %%v%d = load %s, ptr %%y%d" % (i, p, i))
    call = 'call %s @"%s"(%s)' % (module.returns, module.function, ", ".join("%s %%v%d" % (p, i) for i, p in enumerate(module.params)))
    if module.returns == "void":
        body.append("  " + call)
    else:
        body.append("  %ret = " + call)
        inner = re.match(r"^<?\{(.*)\}>?$", module.returns)
        for i in range(len(split(inner[1])) if inner else 1):
            value, kind = "%ret", module.returns
            if inner:
                kind, value = split(inner[1])[i], "%%e%d" % i
                body.append("  %s = extractvalue %s %%ret, %d" % (value, module.returns, i))
            body += ["  %%o%d = getelementptr ptr, ptr %%r, i64 %d" % (i, i), "  %%q%d = load ptr, ptr %%o%d" % (i, i),
                     "  store %s %s, ptr %%q%d" % (kind, value, i)]
    out += body + ["  ret void", "}"]
    Path(path).write_text("\n".join(out))


VERTEX = """target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-macosx27.2.0"
define <{ %s }> @test_vertex(i32 %%id, ptr addrspace(2) %%data) {
  %%base = mul i32 %%id, %d
%s
}
!air.version = !{!0}
!air.language_version = !{!1}
!air.vertex = !{!2}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 1, i32 0}
!2 = !{ptr @test_vertex, !3, !4}
!3 = !{%s}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.vertex_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"id"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"data"}
%s
"""


def target_picture(rng, w, h, form):
    """Before the draw. RGBA16Float (115), RGBA16Uint (113), and RGBA32Uint (123) for shaders that pack 32 bits"""
    data = picture(rng, w, h, 1, "half" if form == 115 else "uint")
    return struct.pack("<%dI" % (4 * w * h), *struct.unpack("<%dH" % (4 * w * h), data)) if form == 123 else data


def vertex_shader(varyings):
    """AIR that takes [[position]] and the fragment function's inputs from a buffer. varyings: (tag, type name)."""
    types, body, last, md, refs = ["<4 x float>"], [], "undef", ['!7 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}'], ["!7"]
    for i, (_, name) in enumerate(varyings):
        kind, rows, _, _ = shape(name)
        types.append(kind if rows == 1 else "<%d x %s>" % (rows, kind))
    whole = "<{ %s }>" % ", ".join(types)
    for i, t in enumerate(types):
        body += ["  %%i%d = add i32 %%base, %d" % (i, i), "  %%p%d = getelementptr inbounds <4 x float>, ptr addrspace(2) %%data, i32 %%i%d" % (i, i),
                 "  %%v%d = load <4 x float>, ptr addrspace(2) %%p%d, align 16" % (i, i)]
        value = "%%v%d" % i
        if i:
            kind, rows, _, _ = shape(varyings[i - 1][1])
            if rows == 1:
                body.append("  %%s%d = extractelement <4 x float> %s, i32 0" % (i, value))
                value, t32 = "%%s%d" % i, "float"
            else:
                t32 = "<%d x float>" % rows
                if rows < 4:
                    body.append("  %%s%d = shufflevector <4 x float> %s, <4 x float> undef, <%d x i32> <%s>" % (i, value, rows, ", ".join("i32 %d" % k for k in range(rows))))
                    value = "%%s%d" % i
            if kind == "half":
                body.append("  %%h%d = fptrunc %s %s to %s" % (i, t32, value, t))
                value = "%%h%d" % i
            tag, name = varyings[i - 1]
            md.append('!%d = !{!"air.vertex_output", !"%s", !"air.arg_type_name", !"%s", !"air.arg_name", !"v%d"}' % (7 + i, tag, name, i))
            refs.append("!%d" % (7 + i))
        body.append("  %%r%d = insertvalue %s %s, %s %s, %d" % (i, whole, last, t, value, i))
        last = "%%r%d" % i
    body.append("  ret %s %s" % (whole, last))
    return VERTEX % (", ".join(types), len(types), "\n".join(body), ", ".join(refs), "\n".join(md))


def wrapped_vertex(module, chosen, wide, tall):
    """The module with a function around the vertex function: vertex i of instance n goes to the middle of pixel (i, n), and the outputs 'chosen', the
    position among them, go to the fragment function. chosen: (number, tag, type name)"""
    several = re.match(r"^<?\{(.*)\}>?$", module.returns)
    fields = split(several[1]) if several else [module.returns]
    inputs = module.node(module.inputs) if module.inputs != "!{}" else []
    n = len(module.params)
    types = ["<4 x float>"] + [fields[i] for i, _, _ in chosen]
    whole = "<{ %s }>" % ", ".join(types)
    body = ["define %s @test_wrapper(%s) {" % (whole, ", ".join("%s %%a%d" % (p, i) for i, p in enumerate(module.params + ["i32", "i32"]))),
            '  %%all = call %s @"%s"(%s)' % (module.returns, module.function, ", ".join("%s %%a%d" % (p, i) for i, p in enumerate(module.params)))]
    for axis, size, sign in ((0, wide, 1), (1, tall, -1)):
        body += ["  %%f%d = call float @air.convert.f.f32.u.i32(i32 %%a%d)" % (axis, n + axis), "  %%g%d = fadd float %%f%d, 5.0e-01" % (axis, axis),
                 "  %%h%d = fmul float %%g%d, %e" % (axis, axis, sign * 2 / size), "  %%i%d = fadd float %%h%d, %e" % (axis, axis, -sign)]
    body += ["  %j0 = insertelement <4 x float> <float 0.0, float 0.0, float 5.0e-01, float 1.0>, float %i0, i32 0", "  %j1 = insertelement <4 x float> %j0, float %i1, i32 1",
             "  %%r0 = insertvalue %s undef, <4 x float> %%j1, 0" % whole]
    for k, (i, _, _) in enumerate(chosen):
        value = "%%v%d" % k if several else "%all"
        if several:
            body.append("  %s = extractvalue %s %%all, %d" % (value, module.returns, i))
        body.append("  %%r%d = insertvalue %s %%r%d, %s %s, %d" % (k + 1, whole, k, fields[i], value, k + 1))
    body += ["  ret %s %%r%d" % (whole, len(chosen)), "}"]
    if not any("@air.convert.f.f32.u.i32(" in line and line.startswith("declare") for line in module.lines):
        body.append("declare float @air.convert.f.f32.u.i32(i32)")
    node = 900000
    md = ['!%d = !{ptr @test_wrapper, !%d, !%d}' % (node, node + 1, node + 2), '!%d = !{%s}' % (node + 1, ", ".join("!%d" % (node + 3 + i) for i in range(len(chosen) + 1))),
          '!%d = !{%s}' % (node + 2, ", ".join(inputs + ["!%d" % (node + 50), "!%d" % (node + 51)])), '!%d = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"place"}' % (node + 3)]
    md += ['!%d = !{!"air.vertex_output", !"%s", !"air.arg_type_name", !"%s", !"air.arg_name", !"v%d"}' % (node + 4 + i, tag, name, i) for i, (_, tag, name) in enumerate(chosen)]
    md += ['!%d = !{i32 %d, !"air.%s", !"air.arg_type_name", !"uint", !"air.arg_name", !"test_%d"}' % (node + 50 + i, n + i, kind, i) for i, kind in enumerate(("vertex_id", "instance_id"))]
    lines, triple = [], ""
    for line in module.lines:
        if line.startswith("target triple"):  # opt does not know it
            triple = line
            continue
        if re.match(r'define .*@"?%s"?\(' % re.escape(module.function), line):
            line = re.sub(r"(#\d+ )?\{$", r"alwaysinline \1{", line)
        lines.append("!air.vertex = !{!%d}" % node if line.startswith("!air.vertex = ") else line)
    made = subprocess.run(["opt", "-S", "-passes=always-inline", "-o", "-"], input="\n".join(lines + body + md).encode(), capture_output=True)
    if made.returncode:
        raise Skip("the wrapper: " + made.stderr.decode()[:200])
    made = subprocess.run(["llvm-as", "-o", "-"], input=(triple + "\n" + made.stdout.decode()).encode(), capture_output=True)
    if made.returncode:
        raise Skip("the wrapper: " + made.stderr.decode()[:300])
    return made.stdout


def fragment_shader(inputs):
    """AIR that writes each input to a target of its own. inputs: (tag, type name)"""
    params, body, last, whole = [], [], "undef", "{ %s }" % ", ".join(["<4 x float>"] * len(inputs))
    outputs, refs = [], []
    for i, (tag, name) in enumerate(inputs):
        kind, rows, _, _ = shape(name)
        one, many = {"half": "half", "float": "float"}[kind], "%d x " % rows
        params.append("%s %%a%d" % (one if rows == 1 else "<%s%s>" % (many, one), i))
        value, t = "%%a%d" % i, "float" if rows == 1 else "<%sfloat>" % many
        if kind == "half":
            body.append("  %%e%d = fpext %s to %s" % (i, params[-1], t))
            value = "%%e%d" % i
        if rows == 1:
            body.append("  %%w%d = insertelement <4 x float> zeroinitializer, float %s, i32 0" % (i, value))
        else:
            body.append("  %%w%d = shufflevector %s %s, %s zeroinitializer, <4 x i32> <%s>" % (i, t, value, t, ", ".join("i32 %d" % (k if k < rows else rows) for k in range(4))))
        body.append("  %%r%d = insertvalue %s %s, <4 x float> %%w%d, %d" % (i, whole, last, i, i))
        last = "%%r%d" % i
        outputs.append('!%d = !{!"air.render_target", i32 %d, i32 0, !"air.arg_type_name", !"float4", !"air.arg_name", !"t%d"}' % (10 + i, i, i))
        refs.append('!%d = !{i32 %d, !"air.fragment_input", !"%s", !"air.center", !"air.perspective", !"air.arg_type_name", !"%s", !"air.arg_name", !"v%d"}' % (30 + i, i, tag, name, i))
    head = VERTEX.split("define")[0]
    n = range(len(inputs))
    return head + "\n".join(["define %s @test_fragment(%s) {" % (whole, ", ".join(params))] + body + ["  ret %s %s" % (whole, last), "}", "!air.version = !{!0}", "!air.language_version = !{!1}",
        "!air.fragment = !{!2}", "!0 = !{i32 2, i32 9, i32 0}", '!1 = !{!"Metal", i32 4, i32 1, i32 0}', "!2 = !{ptr @test_fragment, !3, !4}",
        "!3 = !{%s}" % ", ".join("!%d" % (10 + i) for i in n), "!4 = !{%s}" % ", ".join("!%d" % (30 + i) for i in n)] + outputs + refs) + "\n"


def blob(data):
    return struct.pack("<I", len(data)) + data + b"\0" * (-len(data) % 4)


def numbers(*v):
    return struct.pack("<%dI" % len(v), *v)


def case(out, name, ll, air, keys):
    module = Module(ll)
    if module.stage not in ("kernel", "fragment", "vertex"):
        raise Skip(module.stage)
    seed = int(keys.get("s", 1))
    rng = random.Random("%s %d" % (module.function, seed))
    low, high = map(float, keys.get("r", "0.05:1").split(":"))
    fill = Fill(rng, low, high)
    extra = {}
    for item in filter(None, keys.get("k", "").split("/")):
        extra[int(item.split(":")[0])] = [int(v, 0) for v in item.split(":")[1].split(",")]
    fixed = constants(module, int(keys.get("c", 0)), extra)
    size = [int(v) for v in keys.get("w", "40x28").split("x")]
    threads = [int(v) for v in keys.get("t", "8x8x1").split("x")]
    groups = [int(v) for v in keys.get("g", "2x2x1").split("x")]
    if module.stage == "kernel":  # one that does not ask which thread it is does the same in each: it is made for a single one
        asks = {kind for ref in (module.node(module.inputs) if module.inputs != "!{}" else []) for kind in module.node(ref) if isinstance(kind, str)}
        across = {"air.thread_position_in_grid", "air.threadgroup_position_in_grid"}
        if "g" not in keys and not asks & across:
            groups = [1, 1, 1]
        if "t" not in keys and not asks & (across | {k for k in SYSTEM if "position" in k or "index" in k} | {"air.imageblock"}):
            threads = [1, 1, 1]
    puts = [re.match(r"(\d+)\.(\d+):(\w+):(.*)", p).groups() for p in filter(None, keys.get("b", "").split("/"))]
    buffers, textures, samplers, args, group_memory, varyings, pixel = [], [], [], [], [], [], 0
    wide, tall = (16, 4) if module.stage == "vertex" else (48, 32)
    attributes = 0
    target_formats, reads_target = {}, False
    entries = []

    def add_buffer(node, slot):
        type_name = after(node, "air.arg_type_name")
        own = len(buffers)
        writes = "air.write" in node or "air.read_write" in node
        buffers.append(None)

        def entry(at, argument):
            what = ["air.buffer", "air.texture", "air.sampler"].index(argument[1]) if argument[1] != "air.indirect_buffer" else 3
            if what == 3 or at % 8:
                raise Skip("an argument buffer in an argument buffer")
            entries.append((own, at // 8, what, len((buffers, textures, samplers)[what])))
            if what == 0:
                add_buffer(argument, 255)
            elif what == 1:
                add_texture(argument, 255)
            else:
                samplers.append((255, 1, 0, 1))
        one = after(node, "air.arg_type_size") if "air.arg_type_size" in node else 16
        data = bytearray(after(node, "air.buffer_size") if "air.buffer_size" in node else max(one, 65536) if "air.arg_type_size" in node else 1024)
        if "air.indirect_buffer" in node[:4]:
            data = data[:one]
        for at in range(0, len(data) - one + 1, one):
            if "air.struct_type_info" in node:
                fill.struct(module, data, at, module.node(after(node, "air.struct_type_info")), entry)
            elif not fill.value(data, at, type_name):
                if type_name != "void":
                    raise Skip("a buffer of " + type_name)
                fill.value(data, at, "float4")
            elif at > 4096:
                data[at:] = (bytes(data[:at]) * (len(data) // at + 1))[at:len(data)]
                break
        for b, offset, t, v in puts:
            if int(b) == slot != 255 and t == "gamma":  # entry i belongs to the half with the bits 2 * i
                for i in range(32768):
                    x = struct.unpack("<e", struct.pack("<H", 2 * i))[0]
                    y = min(abs(x) ** float(v), 65504.) if math.isfinite(x) else 0.
                    struct.pack_into("<e", data, int(offset) + 2 * i, math.copysign(y, x))
            elif int(b) == slot != 255:
                v = [float(x) if t in ("half", "float") else int(x, 0) for x in v.split(",")]
                struct.pack_into("<%d%s" % (len(v), SCALAR[t][0]), data, int(offset), *v)
        buffers[own] = (slot, int(writes), bytes(data), type_name)

    def add_texture(node, slot):
        type_name = after(node, "air.arg_type_name")
        m = re.match(r"texture(\w+)<(\w+), (\w+)", type_name)
        if not m or m[1] not in KINDS or m[2] not in ("half", "float", "uint", "ushort"):
            raise Skip(type_name)
        integer = m[2] in ("uint", "ushort")
        w, h, layers = size[0], size[1], 1
        if "3d" in m[1]:
            w, h, layers = 9, 7, 5
        elif "array" in m[1]:
            layers = 4
        if "1d" in m[1]:
            h = 1
        writes = "air.write" in node or "air.read_write" in node
        if writes and module.stage == "kernel":
            w, h = threads[0] * groups[0], 1 if "1d" in m[1] else threads[1] * groups[1]
        textures.append((slot, KINDS[m[1]], w, h, layers, 113 if integer else 115, int(writes), picture(rng, w, h, layers, "uint" if integer else "half")))

    for ref, param in zip(module.node(module.inputs) if module.inputs != "!{}" else [], module.params):
        node = words(module.node(ref))
        kind = node[2] if node[1] == "air.function_constant" else node[1]
        if node[1] == "air.function_constant":
            predicate = re.search(r'@("?)([^"]*)\1$', words(module.node(node[2]))[0])[2].encode()
            kind = node[3]
        else:
            predicate = b""
        type_name = after(node, "air.arg_type_name")
        plain = shape(type_name)
        components, bits = (plain[1], 8 * SCALAR[plain[0]][1]) if plain else (1, 32)
        if kind in ("air.buffer", "air.indirect_buffer", "air.texture", "air.sampler"):
            slot, count = after(node, "air.location_index", 2)
            if count != 1:
                raise Skip("an array of %s" % kind)
        if kind in ("air.buffer", "air.indirect_buffer"):
            space = after(node, "air.address_space")
            if space == 3:
                args.append((THREADGROUP, len(group_memory), 1, 32, b"", predicate))
                group_memory.append((slot, min(32768, max(4096, after(node, "air.arg_type_size") * threads[0] * threads[1] * threads[2]))))
                continue
            args.append((0, len(buffers), 1, 32, b"", predicate))
            add_buffer(node, slot)
        elif kind == "air.texture":
            args.append((1, len(textures), 1, 32, b"", predicate))
            add_texture(node, slot)
        elif kind == "air.sampler":
            args.append((2, len(samplers), 1, 32, b"", predicate))
            samplers.append((slot, 1, 0, 1))
        elif kind == "air.fragment_input":
            tag = node[node.index("air.fragment_input") + 1]
            if tag.startswith("air."):
                raise Skip("an input without a name")
            flat = "air.flat" in node
            planes = [0.0] * 12
            for c in range(4):
                a, b = rng.uniform(-.05, .3), rng.uniform(.5, 1.05)
                if c % 2:
                    a, b = b, a
                dx, dy = (0, 0) if flat else ((b - a) / wide, rng.uniform(-.2, .2) / tall) if c % 2 == 0 else (rng.uniform(-.2, .2) / wide, (b - a) / tall)
                planes[c], planes[4 + c], planes[8 + c] = a, dx, dy
            if after(node, "air.arg_name") == keys.get("v"):
                planes = [0.0] * 4 + [1.0, 0.0, 0.0, 0.0] + [0.0, 1.0, 0.0, 0.0]
            args.append((3, 0, components, bits, struct.pack("<12f", *planes), predicate))
            varyings.append((tag, type_name, planes))
        elif kind == "air.vertex_input":
            if plain[0] not in ("half", "float"):
                raise Skip("an attribute of " + plain[0])
            args.append((ATTRIBUTE, after(node, "air.location_index"), components, bits, struct.pack("<I", 16 * attributes), predicate))
            attributes += 1
        elif kind == "air.position":
            args.append((4, 0, 4, 32, b"", predicate))
        elif kind == "air.render_target":
            args.append((TARGET, node[node.index(kind) + 1], components, bits, b"", predicate))
            target_formats.setdefault(node[node.index(kind) + 1], {"ushort": 113, "uint": 123}.get(plain[0] if plain else "", 115))
        elif kind == "air.point_coord":  # no points are drawn here
            args.append((ZERO, 0, 1, 32, b"", predicate))
        elif kind == "air.imageblock_data" and predicate and is_off(module, fixed, node):
            args.append((ZERO, 0, 1, 32, b"", predicate))
        elif kind == "air.imageblock":
            pixel = after(node, "air.imageblock_data_size") if "air.imageblock_data_size" in node else 0
            if not pixel:
                raise Skip("an implicit imageblock")
            args.append((ZERO, pixel, 1, 32, b"", predicate))
        elif kind in SYSTEM:
            args.append((5, SYSTEM[kind], components, bits, b"", predicate))
        else:
            raise Skip(kind)
    results = []
    if module.stage == "fragment":
        for i, ref in enumerate(module.node(module.outputs)):
            node = words(module.node(ref))
            if node[0] == "air.function_constant" and i == len(module.node(module.outputs)) - 1 and is_off(module, fixed, node):
                continue
            if node[0] != "air.render_target":
                raise Skip(node[0])
            plain = shape(after(node, "air.arg_type_name"))
            if plain[0] not in ("half", "float", "uint", "ushort"):
                raise Skip("a target of " + plain[0])
            target_formats[node[1]] = {"half": 115, "float": 115, "ushort": 113, "uint": 123}[plain[0]]
            results.append((node[1], plain[1], 8 * SCALAR[plain[0]][1]))
        for i in range(max(target_formats, default=-1)):
            target_formats.setdefault(i, 115)
    vertices, code = b"", Path(air).read_bytes()
    if module.stage == "vertex":
        found = []
        for i, ref in enumerate(module.node(module.outputs)):
            node = words(module.node(ref))
            if node[0] == "air.function_constant":
                try:
                    if is_off(module, fixed, node):
                        continue
                except Skip:
                    pass  # worked out from several constants. The function returns something in any case
                node = node[2:]
            type_name = after(node, "air.arg_type_name")
            if node[0] not in ("air.position", "air.vertex_output", "air.point_size") or shape(type_name)[0] not in ("half", "float"):
                raise Skip(node[0] + " " + type_name)
            found.append((i, node[1] if node[0] == "air.vertex_output" else "generated(7real_%02df)" % i, type_name))
        part = int(keys.get("p", 0))  # eight targets at a time
        found = found[8 * part:8 * part + 8]
        if not found:
            raise Skip("no part %d" % part)
        code = wrapped_vertex(module, found, wide, tall)
        (out / (name + ".vertex.ll")).write_text(fragment_shader([f[1:] for f in found]))
        for k, (i, _, type_name) in enumerate(found):
            kind, rows, _, _ = shape(type_name)
            target_formats[k] = 125
            results.append((k + 256 * i, rows, 8 * SCALAR[kind][1]))
        vertices = struct.pack("<%df" % (4 * attributes * wide), *[rng.uniform(low, high) for _ in range(4 * attributes * wide)])
    library(module, fixed, out / (name + ".ll"))
    if module.stage == "fragment":
        (out / (name + ".vertex.ll")).write_text(vertex_shader([v[:2] for v in varyings]))
        for x, y in ((-1, -1), (-1, 3), (3, -1)):  # clockwise, so that its front is what is seen
            at = (x + 1) / 2 * wide, (1 - y) / 2 * tall
            vertices += struct.pack("<4f", x, y, .5, 1)
            for _, _, p in varyings:
                vertices += struct.pack("<4f", *[p[c] + p[4 + c] * at[0] + p[8 + c] * at[1] for c in range(4)])
    data = numbers(["kernel", "fragment", "vertex"].index(module.stage)) + blob(name.encode()) + blob(b"test_wrapper" if module.stage == "vertex" else module.function.encode()) + blob(code)
    data += numbers(len(fixed)) + b"".join(numbers(i) + v for i, v, _, _ in fixed)
    data += numbers(len(buffers)) + b"".join(numbers(slot, w) + blob(d) for slot, w, d, _ in buffers)
    data += numbers(len(textures)) + b"".join(numbers(*t[:7]) + blob(t[7]) for t in textures)
    data += numbers(len(samplers)) + b"".join(numbers(*s) for s in samplers)
    imageblock = [int(v) for v in keys["i"].split("x")] if "i" in keys else threads[:2]
    data += numbers(len(entries)) + b"".join(numbers(*e) for e in entries)
    grid = [int(v) for v in keys["d"].split("x")] if "d" in keys else [0, 0, 0]  # dispatchThreads
    data += numbers(*groups, *threads, *imageblock, *grid, int(keys.get("l", 16)))
    data += numbers(len(group_memory)) + b"".join(numbers(*g) for g in group_memory)
    data += numbers(wide, tall, len(target_formats)) + b"".join(numbers(i, f) + blob(bytes(16 * wide * tall) if f == 125 else target_picture(rng, wide, tall, f)) for i, f in sorted(target_formats.items()))
    data += b"VERTEX  " if module.stage != "kernel" else blob(b"")
    tail = blob(vertices) + numbers(16 * (attributes if module.stage == "vertex" else 1 + len(varyings)))
    tail += numbers(len(args)) + b"".join(numbers(*a[:4]) + blob(a[4]) + blob(a[5]) for a in args)
    tail += numbers(len(results)) + b"".join(numbers(*r) for r in results)
    (out / (name + ".head")).write_bytes(data)
    (out / (name + ".tail")).write_bytes(tail)
    kinds = [t for _, w, _, t in buffers if w] + ["uint16" if t[5] == 113 else "half:%dx%dx%d" % t[2:5] for t in textures if t[6]] 
    kinds += [{113: "uint16", 123: "uint", 125: "float", 115: "half:%dx%dx1" % (wide, tall)}[f] for _, f in sorted(target_formats.items())]
    (out / (name + ".kinds")).write_text("\n".join(kinds))


if __name__ == "__main__":
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    for line in sys.stdin:
        words_ = line.split()
        if not words_:
            continue
        name, ll, air = words_[:3]
        signal.alarm(20)  # tables of a thousand textures
        try:
            case(out, name, ll, air, dict(w.split("=", 1) for w in words_[3:]))
        except Skip as e:
            print("skip", name, e)
        except (ValueError, KeyError, IndexError, StopIteration, TypeError, AttributeError, struct.error) as e:
            print("skip", name, "not understood:", type(e).__name__, e)
