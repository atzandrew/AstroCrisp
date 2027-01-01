#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Links what build.sh has compiled to AstroG57Metal.bundle: link.py OUT [fake]. One program with a slice for arm64 and one for arm64e, that gives away one name, the device's class.

What the plug-in takes from macOS is found by its undefined names. Each has to belong to one of the libraries below, or the link fails: nothing else may be loaded into every program
that draws. The libraries themselves are not here; whether a name is really in one shows when the bundle is loaded."""
import plistlib
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "macos"), str(ROOT / "gpu/macos")]
sys.dont_write_bytecode = True
import build  # noqa: E402
import link  # noqa: E402

NAME, CLASS = "AstroG57Metal", "AstroG57Device"
SYSTEM, OBJC, ZLIB = "/usr/lib/libSystem.B.dylib", "/usr/lib/libobjc.A.dylib", "/usr/lib/libz.1.dylib"
CF, IOKIT, SURFACE, METAL = (build.SYSTEM.format(n) for n in ("CoreFoundation", "IOKit", "IOSurface", "Metal"))
FOUNDATION = build.SYSTEM.replace("Versions/A", "Versions/C").format("Foundation")
# The first that fits counts. Classes are written without what the compiler puts before their names
NAMES = [(OBJC, r"_objc_.*|__objc_.*|_(class|ivar|method|object|protocol|sel|property|imp)_[a-zA-Z]+"), (CF, r"_CF.*|_kCF.*|___CFConstantStringClassReference"),
         (IOKIT, r"_IO(Connect|Service|Registry|Object|Iterator|NotificationPort|MainPort|MasterPort).*|_kIO(Main|Master)Port.*"), (SURFACE, r"_IOSurface.*|_kIOSurface.*"),
         (FOUNDATION, r"_NS[A-Z]\w*(Key|Domain|Name)|_NSLog"), (METAL, r"_MTL.*"), (ZLIB, link.MORE[ZLIB].replace(" ", "|")),
         (SYSTEM, r"_dispatch_.*|__dispatch_.*|__os_log.*|_os_(log|unfair)_.*|__NSConcrete(Stack|Global)Block|__Block_.*|_pthread_.*|_mach_.*|_proc_pid.*")]
CLASSES = [(OBJC, r"NSObject"), (CF, r"NS(Mutable)?(Array|Dictionary|Data|Set)|NSURL|NSNull"), (FOUNDATION, r"NS\w+"), (SURFACE, r"IOSurface\w*"), (METAL, r"_?MTL\w+")]
IDENTIFIER = "org.astrocrisp." + NAME


def fits(table: list[tuple[str, str]], name: str) -> str | None:
    return next((library for library, names in table if re.fullmatch(names, name)), None)


def undefined(files: list[Path]) -> set[str]:
    """What these files need and do not have themselves"""
    def names(option: str) -> set[str]:
        out = subprocess.run(["llvm-nm", option, "-j", *files], capture_output=True, text=True, check=True).stdout
        return {line for line in out.splitlines() if line and not line.endswith(":")}
    return names("--undefined-only") - names("--defined-only")


def stubs(out: Path, wanted: set[str]) -> list[Path]:
    system, symbols, classes, unknown = link.system_names(), {SYSTEM: {"dyld_stub_binder"}}, {}, []
    for name in sorted(wanted):
        if m := re.fullmatch(r"_OBJC_(?:META)?CLASS_\$_(\w+)", name):
            table, into, name = CLASSES, classes, m[1]
        else:
            table, into = NAMES, symbols
        library = SYSTEM if into is symbols and name in system else fits(table, name)
        if library:
            into.setdefault(library, set()).add(name)
        else:
            unknown.append(name)
    if unknown:
        raise SystemExit("neither ours nor of an allowed library: " + " ".join(unknown))
    # What is left of Mesa and LLVM takes from the C library
    symbols[SYSTEM] |= system
    made = []
    for path in sorted({*symbols, *classes}):
        made.append(out / (Path(path).name + ".tbd"))
        text = "".join(f"    {kind}: [ {', '.join(sorted(names))} ]\n" for kind, names in (("symbols", symbols.get(path)), ("objc-classes", classes.get(path))) if names)
        made[-1].write_text(f"--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos ]\ninstall-name: '{path}'\nexports:\n  - targets: [ arm64-macos ]\n{text}...\n")
    return made


def directory_hash(data: bytes) -> str:
    """What the trust cache lists of a signed program"""
    import hashlib
    blob = next(struct.unpack_from("<I", data, at + 8)[0] for kind, at in build.commands(data) if kind == build.SIGNATURE)
    start = blob + struct.unpack_from(">I", data, blob + 16)[0]
    return hashlib.sha256(data[start:start + struct.unpack_from(">I", data, start + 4)[0]]).hexdigest()[:40]


def check_variables(objects: list[Path], to: Path) -> None:
    """No variable of a class may lie at 0, where the object says of which class it is. That happens if a header leaves out what is there"""
    for o in objects:
        to.unlink(missing_ok=True)
        subprocess.run(["llvm-objcopy", f"--dump-section=__DATA,__objc_ivar={to}", o, "/dev/null"], capture_output=True)
        if to.exists() and 0 in struct.unpack(f"<{to.stat().st_size // 4}I", to.read_bytes()):
            raise SystemExit(f"{o.name}: the first variable of a class lies over its isa")


def constructors(link_map: Path) -> dict[str, int]:
    """What runs in every program that loads the bundle, before anything is asked of it: for each file, how many. Ours must have none; LLVM has its options"""
    text, found = link_map.read_text(errors="replace"), {}
    if re.search(r"__objc_nl(cls|cat)list", text):
        raise SystemExit("a class has a +load")
    files = dict(re.findall(r"^\[\s*(\d+)\] (.*)$", text, re.M))
    for number in re.findall(r"^0x\w+\s+0x\w+\s+\[\s*(\d+)\]\s+(?:__GLOBAL__|_GLOBAL__)\S*$", text, re.M):
        name = Path(files[number]).name
        found[name] = found.get(name, 0) + 1
    size = re.search(r"^0x\w+\s+0x(\w+)\s+__TEXT\s+__init_offsets$", text, re.M)
    if (more := (int(size[1], 16) // 4 if size else 0) - sum(found.values())):
        raise SystemExit(f"{more} functions in C that run as soon as it is loaded")
    return found


def main() -> None:
    out, fake = Path(sys.argv[1]).resolve(), sys.argv[2:] == ["fake"]
    objects = [ROOT / "build" / Path(o).relative_to("/w") for o in (out / "objects").read_text().split()]
    tester, objects = [o for o in objects if o.name == "device_bundle.o"], [o for o in objects if o.name != "device_bundle.o"]
    check_variables([o for o in objects if o.name.endswith(".m.o")], out / "variables")
    libraries = link.libraries()
    ours = undefined(objects)
    rest = {n for f in libraries if "libLLVM" not in f.name for n in subprocess.run(["llvm-nm", "--defined-only", "-j", f], capture_output=True, text=True, check=True).stdout.split()}
    for f in (f for f in libraries if "libLLVM" in f.name):
        rest |= set(subprocess.run(["llvm-nm", "--defined-only", "-j", f], capture_output=True, text=True, check=True).stdout.split())
    made = stubs(out, {n for n in ours - rest if not n.startswith("l_")})

    bundle = out / f"{NAME}.bundle"
    shutil.rmtree(bundle, ignore_errors=True)
    folder = bundle / "Contents/MacOS"
    folder.mkdir(parents=True)
    plain, signed = out / f"{NAME}.arm64", out / f"{NAME}.arm64e"
    subprocess.run(["ld64.lld", "--error-limit=0", "-bundle", "-arch", "arm64", "-platform_version", "macos", "15.0", "27.0", "-fixup_chains", "-adhoc_codesign", "-dead_strip",
                    "-dead_strip_dylibs", "-S", "-x", "-exported_symbol", "_OBJC_CLASS_$_" + CLASS, "-map", out / "map", "-o", plain, *objects, *libraries, *made], check=True)
    exported = subprocess.run(["llvm-nm", "--extern-only", "--defined-only", "-j", plain], capture_output=True, text=True, check=True).stdout.split()
    if exported != ["_OBJC_CLASS_$_" + CLASS]:
        raise SystemExit(f"gives away more than the device's class: {exported}")
    started = constructors(out / "map")
    if bad := [f for f in started if not f.startswith(("libLLVM", "libc++")) and f != "fake_g57.o"]:
        raise SystemExit(f"runs code as soon as it is loaded: {bad}")
    shutil.copyfile(plain, signed)
    build.finish(signed)  # writes its .cdhash, too
    (out / f"{NAME}.arm64.cdhash").write_text(directory_hash(plain.read_bytes()) + "\n")
    subprocess.run(["llvm-lipo", "-create", plain, signed, "-output", folder / NAME], check=True)
    (folder / NAME).chmod(0o755)
    info = {"CFBundleDevelopmentRegion": "en", "CFBundleExecutable": NAME, "CFBundleIdentifier": IDENTIFIER, "CFBundleInfoDictionaryVersion": "6.0", "CFBundleName": NAME,
            "CFBundlePackageType": "BNDL", "CFBundleShortVersionString": "1.0", "CFBundleVersion": "1", "NSPrincipalClass": CLASS}
    (bundle / "Contents/Info.plist").write_bytes(plistlib.dumps(info))
    if tester:  # a program that loads the bundle; see there
        program, parts = out / "device_bundle", [*tester, next(o for o in objects if o.name == "g57_claims.c.o")]
        (out / "tester").mkdir(exist_ok=True)
        subprocess.run(["ld64.lld", "-arch", "arm64", "-platform_version", "macos", "15.0", "27.0", "-fixup_chains", "-adhoc_codesign", "-sectcreate", "__TEXT", "__plist",
                        bundle / "Contents/Info.plist", "-o", program, *parts, *stubs(out / "tester", undefined(parts) - {"__mh_execute_header"})], check=True)
        shutil.copy(program, out / "device_bundle_arm64")  # the same for the bundle's other slice
        build.finish(program)
    used = subprocess.run(["llvm-objdump", "--macho", "--dylibs-used", plain], capture_output=True, text=True, check=True).stdout.splitlines()[1:]
    print(f"{bundle}{' with the stand-in for the kernel' if fake else ''}: {(folder / NAME).stat().st_size} bytes, uses {', '.join(Path(u.split()[0]).name for u in used)}; "
          f"{sum(started.values())} constructors of LLVM and the C++ library")


if __name__ == "__main__":
    main()
