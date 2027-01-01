#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Writes build.ninja for build.sh, in the container: ninja.py OUT [TEST ...]. See there."""
import glob, json, os, shlex, sys
from pathlib import Path

AC = Path('/ac'); P = AC / 'gpu/plugin'; N = AC / 'gpu/native'; T = P / 'test'; W = Path('/w')
OUT = Path(sys.argv[1]); DEBIAN = bool(os.environ.get('DEBIAN')); PANFROST = DEBIAN or bool(os.environ.get('PANFROST'))
ALL = ['device', 'commands', 'resources', 'encoders', 'copies', 'pipelines']
parts = os.environ.get('PARTS', ' '.join(ALL)).split()
if bad := [p for p in parts if p not in ALL]: sys.exit(f'no part is called {bad[0]}; there are {" ".join(ALL)}')
forms = ['plain'] if DEBIAN else os.environ.get('FORMS', 'plain address thread').split()
MESA = Path(os.environ.get('MESA', W)); SRC, BUILD = MESA / 'mesa-src', MESA / 'mesa-build'
OBJC = Path(sorted(glob.glob('/nix/store/*-gnustep-libobjc-*/lib'))[-1]).parent


def part_of(f):
    r = f.relative_to(P)
    if len(r.parts) == 1: return 'kernel' if r.name == 'kernel_mach.c' else 'device'
    return 'copies' if r.as_posix() == 'encoders/blit.m' else r.parts[0]


def sources(folder, *endings): return sorted(f for e in endings for f in folder.glob(e) if not f.name.startswith('.'))


plugin = [f for f in sources(P, '*.c', '*.m', '*/*.c', '*/*.m', '*/*/*.c', '*/*/*.m') if T not in f.parents]
# g57_claims.c always: everybody takes the limits from it
plugin = [f for f in plugin if part_of(f) in parts or f.name == 'g57_claims.c' or (part_of(f) == 'kernel' and not PANFROST)]
stubs = [f for p in ALL if p not in parts for f in sources(T, f'stub_{p}.c', f'stub_{p}.m')]
fake = sources(T / 'fake', '*.m', '*.c')
kernel = [T / 'kernel_panfrost.c', N / 'test/jobs.c', N / 'test' / ('open_node.c' if DEBIAN else 'fake_panfrost.c'), T / 'fake_iokit.c'] if PANFROST else [N / 'test/fake_g57.cpp', T / 'fake_iokit.c']
TOGETHER = {'large': {'device', 'commands', 'resources', 'encoders', 'pipelines'}} # tests that want several parts as they are, and no stub
tests = []
for f in sources(T, '*_test.c', '*_test.m'):
    mine = f.name.split('_')[0]
    if sys.argv[2:]: wanted = any(f.name.startswith(t) for t in sys.argv[2:])
    else: wanted = mine in parts or mine not in ALL
    if wanted and TOGETHER.get(mine, set()) <= set(parts): tests.append(f)

# Mesa, LLVM and the translator only where somebody needs them: commands and the device don't
heavy = bool({'resources', 'encoders', 'copies', 'pipelines'} & set(parts))
if heavy: native = [f for f in sources(N, '*.c') if f.name != 'cases_on_cpu.c']
else: native = []
CHECK = [AC / 'gpu/job-check/job_check.c'] if heavy and (AC / 'gpu/job-check/job_check.c').exists() else []

command = next(e for e in json.load(open(BUILD / 'compile_commands.json')) if e['file'].endswith('panfrost/pan_shader.c'))['command']
defines = [a for a in shlex.split(command) if a.startswith('-D')]
RT = OUT / 'translator/malum/drivers/v3d71/air2v3d/runtime'; METAL = OUT / 'translator/metal'
folders = '. src src/compiler src/compiler/nir src/util src/panfrost src/panfrost/compiler src/panfrost/model src/panfrost/shared src/panfrost/lib src/panfrost/genxml src/gallium/include src/gallium/auxiliary'
mesa = [f'-isystem {r}/{d}' for d in ['include'] + folders.split() for r in (SRC, BUILD)] + ['-isystem /usr/include/libdrm']
ours = [f'-I{d}' for d in (P, N, AC / 'kext/g57', T, T / 'fake', N / 'test', AC / 'gpu/job-check', AC / 'gpu/shader-test', N / 'test/fake_mach', AC / 'gpu/macos/include', RT, METAL, '/malum/drivers/v3d71/metal/v3d')]
FORM = {'plain': '-O2 -g', 'address': '-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined', 'thread': '-O1 -g -fsanitize=thread'}
WARN = '-Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers -Werror=implicit-function-declaration -Werror=incompatible-pointer-types -Werror=int-conversion'
OBJ = '-fobjc-runtime=gnustep-1.9 -fblocks -fno-objc-arc -Werror=objc-method-access -Werror=undeclared-selector'

Path(OUT, 'flags').write_text(' '.join(ours + mesa) + ' ' + shlex.join(defines).replace('\\', '\\\\') + ' -D_GNU_SOURCE\n') # a file, so that messages stay short
o = ['ninja_required_version = 1.10', '']
for form, flags in FORM.items():
    if form not in forms: continue
    o += [f'rule cc_{form}', f'  command = clang {flags} $flags @{OUT}/flags -MMD -MF $out.d -c $in -o $out', '  depfile = $out.d', '  deps = gcc', f'  description = {form} $in',
          f'rule link_{form}', f'  command = clang++ {flags} -rdynamic -o $out $in $libs', '  description = link $out']
o += ['rule ar', '  command = rm -f $out && ar rcs $out $in', '  description = ar $out',
      'rule translator', f'  command = bash {T}/translator.sh {OUT}/translator > {OUT}/translator.log 2>&1 && touch $out', '  description = translator', '']
stamp = OUT / 'translator.stamp' # everybody's headers want air2nir.h
needs = ['/ac/gpu/shader-check/' + f for f in ('mali.patch', 'cache.patch', 'vertex-buffers.patch', 'air2nir.patch')] + [str(N / 'air2nir.patch'), str(N / 'imageblock.patch'), str(T / 'translator.sh')]
made = [RT / 'air2nir.c', RT / 'air2nir_passes.cpp', METAL / 'mali_imageblock.c', METAL / 'mali_air_nir.c']
o += [f'build {stamp} | {" ".join(map(str, made))}: translator | {" ".join(needs)}', '']
libs_mesa = ''
WRAP = '-Wl,--wrap=g57m_memory_open' if PANFROST else ''
if heavy:
    archives = sorted(str(f) for f in BUILD.rglob('*.a') if 'clc' not in f.name and '/targets/' not in str(f))
    llvm = os.popen('llvm-config --libs --system-libs').read().split()
    libs_mesa = f'-Wl,--start-group {" ".join(archives)} -Wl,--end-group {" ".join(llvm)} -ldrm -lz -lzstd -lexpat'

programs = []
for form in forms:
    d = f'{OUT}/{form}'

    def compile(f, extra=''):
        to = f'{d}/o/{f.relative_to(AC).as_posix().replace("/", "_")}.o'
        lang = {'.m': f'-std=gnu11 {OBJ}', '.c': '-std=gnu11', '.cpp': '-std=c++20'}[f.suffix]
        o.extend([f'build {to}: cc_{form} {f} || {stamp}', f'  flags = {lang} {WARN} {extra}'])
        return to
    # What a program needs is pulled out of these, so a test of one part doesn't need what it never calls
    base = [compile(f) for f in plugin if f.suffix == '.m'] + [compile(f) for f in stubs + fake if f.suffix == '.m']
    plain = [compile(f, '-DPAN_ARCH=9') for f in plugin + stubs + fake if f.suffix == '.c'] + [compile(f, '-DPAN_ARCH=9') for f in kernel]
    rest = [compile(f, '-DPAN_ARCH=9 -DNATIVE -Wno-everything -Werror=implicit-function-declaration') for f in native + CHECK]
    if heavy:
        quiet = '-w -DNATIVE'
        for f in (RT / 'air2nir.c', METAL / 'mali_imageblock.c', METAL / 'mali_air_nir.c', Path('/src/combine_threads.c'), Path('/src/meet_at_barriers.c')):
            to = f'{d}/o/t_{f.stem}.o'
            o.extend([f'build {to}: cc_{form} {f} | {stamp}', f'  flags = -std=gnu11 {quiet} {"-include /src/llvm_compat.h" if f.stem == "air2nir" else ""}'])
            rest.append(to)
        to = f'{d}/o/t_air2nir_passes.o'
        o.extend([f'build {to}: cc_{form} {RT}/air2nir_passes.cpp | {stamp}', '  flags = -std=c++17 -fno-rtti -fno-exceptions -DNDEBUG -w'])
        rest.append(to)
    # Of a program in plain C the Objective-C files, too, so that a test can have a part of them, or of the kernel's side, itself
    o += [f'build {d}/libobjects.a: ar {" ".join(base)}', f'build {d}/libplain.a: ar {" ".join(plain)}', f'build {d}/libnative.a: ar {" ".join(rest)}']
    for f in tests:
        name = f.stem
        t = compile(f, '-DPAN_ARCH=9' + (' -DPANFROST' if PANFROST else ''))
        objects = ' '.join(base) if f.suffix == '.m' else ''; archive = '' if objects else f'{d}/libobjects.a'
        o += [f'build {d}/{name}: link_{form} {t} {objects} | {d}/libplain.a {d}/libnative.a {archive}',
              f'  libs = {WRAP} -Wl,--start-group {archive} {d}/libplain.a {d}/libnative.a -Wl,--end-group {libs_mesa} -L{OBJC}/lib -Wl,-rpath,{OBJC}/lib -lobjc {"-ldrm" if DEBIAN else ""} -lm -lpthread -ldl']
        programs.append(f'{form}/{name}')
    if 'metal_linux' in sys.argv[2:]: # the phone's test over the stand-ins: ../../metal-test/check.sh
        o += [f'rule own_{form}', f'  command = clang {FORM[form]} -std=gnu11 {OBJ} -Wall -I{AC}/gpu/metal-test/linux -D_GNU_SOURCE -MMD -MF $out.d -c $in -o $out', '  depfile = $out.d', '  deps = gcc']
        t = []
        for f in sources(AC / 'gpu/metal-test', '*.m'):
            if f.name != 'surface_probe.m': t.append(f'{d}/o/metal-test_{f.name}.o'); o.append(f'build {t[-1]}: own_{form} {f}')
        t.append(f'{d}/o/metal_linux.o'); o.append(f'build {t[-1]}: own_{form} {AC}/gpu/metal-test/linux/metal_linux.m')
        o += [f'build {d}/metal_test: link_{form} {" ".join(t + base)} | {d}/libplain.a {d}/libnative.a',
              f'  libs = -Wl,--start-group {d}/libplain.a {d}/libnative.a -Wl,--end-group {libs_mesa} -L{OBJC}/lib -Wl,-rpath,{OBJC}/lib -lobjc -lm -lpthread -ldl']
        programs.append(f'{form}/metal_test')
Path(OUT, 'build.ninja').write_text('\n'.join(o) + '\n')
Path(OUT, 'programs').write_text(''.join(p + '\n' for p in programs))
if DEBIAN:
    Path(OUT, 'collect.sh').write_text(f'''set -e; cd {OUT}; rm -rf run; mkdir -p run/lib
while read -r p; do strip -o "run/$(basename "$p")" "$p"; ldd "$p" | grep -oE '/[^ ]+' | xargs -I{{}} cp -nL {{}} run/lib/; done < programs
printf '#!/bin/sh\\ncd "$(dirname "$0")"\\np=$1; shift\\nexec ./lib/ld-linux-aarch64.so.1 --library-path ./lib ./$p "$@"\\n' > run/run.sh; chmod +x run/run.sh
''')
