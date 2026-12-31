#!/usr/bin/env python3
"""Links build/metal/MalumMaliMetal, the program of MalumMaliMetal.bundle, and writes its Info.plist: the plug-in (compile.sh), backend.c, and the Mali code, Mesa and LLVM of ../macos."""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "macos"), str(ROOT / "gpu/macos"), str(ROOT / "build/metal/tree/drivers/v3d71/metal")]
sys.dont_write_bytecode = True
import build  # noqa: E402
import build_malum_metal as malum  # noqa: E402
import link  # noqa: E402

OUT, NAME, CLASS = ROOT / "build/metal", "MalumMaliMetal", "MalumMaliMTLDevice"  # the names in g610_service.cpp


def undefined(files: list[Path]) -> set[str]:
    return {line.split()[-1] for line in subprocess.run(["llvm-nm", "-u", *files], capture_output=True, text=True, check=True).stdout.splitlines() if line and not line.endswith(":")}


def main() -> None:
    objects = [ROOT / "build" / Path(o).relative_to("/w") for o in (link.OUT / "objects").read_text().split()]
    objects = [o for o in objects if o.name not in ("gpu.o", "air.o")] + [OUT / "plugin.o", OUT / "backend.o", OUT / "present.o"]
    objects += [o for o in [OUT / "record.o"] if o.exists()]  # RECORD=1
    wanted = undefined([OUT / "plugin.o"])
    foundation = build.SYSTEM.replace("Versions/A", "Versions/C").format("Foundation")
    more = {path: set(names.split()) for path, names in link.MORE.items() if "IOMobileFramebuffer" not in path}
    io, surface, cf = (build.SYSTEM.format(n) for n in ("IOKit", "IOSurface", "CoreFoundation"))
    more[io] |= {n for n in wanted if n.startswith(("_IOConnect", "_IOService", "_IORegistry", "_IOObject"))}
    more[surface] |= {n for n in wanted if n.startswith("_IOSurface")}
    more[cf] |= {n for n in wanted if n.startswith(("_CF", "___CF"))}
    objc = {n for n in wanted if n.startswith(("_objc_", "__objc_", "_class_", "_ivar_", "_method_", "_object_", "_protocol_", "_sel_"))}
    more["/usr/lib/libobjc.A.dylib"] = objc
    more["/usr/lib/libSystem.B.dylib"] = link.system_names() | {n for n in wanted if n.startswith(("_dispatch_", "__os_log", "_os_unfair"))}
    classes = {"/usr/lib/libobjc.A.dylib": "NSObject", foundation: "NSString", build.SYSTEM.format("Metal"): "_MTLDevice"}
    stubs = []
    for path in {**more, **classes}:
        stubs.append(OUT / (Path(path).name + ".tbd"))
        names, objects_ = " ".join(sorted(more.get(path, ()))), classes.get(path)
        stubs[-1].write_text(f"--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos ]\ninstall-name: '{path}'\nexports:\n  - targets: [ arm64-macos ]\n"
                             + (f"    symbols: [ {', '.join(names.split())} ]\n" if names else "") + (f"    objc-classes: [ {objects_} ]\n" if objects_ else "") + "...\n")
    program = OUT / NAME
    subprocess.run(["ld64.lld", "--error-limit=0", "-bundle", "-arch", "arm64", "-platform_version", "macos", "15.0", "27.0", "-fixup_chains", "-adhoc_codesign",
                    "-dead_strip", "-S", "-x", "-exported_symbol", "_OBJC_CLASS_$_" + CLASS, "-o", program, *objects, *link.libraries(), *stubs], check=True)
    build.finish(program)
    (OUT / "Info.plist").write_text(malum.INFO_PLIST.format(name=NAME, identifier="com.malum." + NAME, principal=CLASS))


if __name__ == "__main__":
    main()
