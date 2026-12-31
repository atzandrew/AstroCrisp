#!/usr/bin/env python3
"""Makes an image file with an installed macOS, with Malum's own installer, for the network disk.

    image/build_image.py --out build/macos/astro-macos.img --size 28g --account NAME --password-file FILE ...

All options go to Malum's malum-install (its docs/INSTALL.md). Two differences: a system image that is in build/osimage and has the
SHA-256 that Malum expects is copied from there, and one that had to be downloaded is kept there; and the Metal plug-in is the one for
the Astro's GPU (gpu/metal), if it has been built. What the installer makes for the Raspberry Pi's own start is in the image too, and
the Astro does not use it."""
import json
import os
import runpy
import shutil
import sys
from pathlib import Path

HERE = Path(__file__).resolve()
LOCAL, METAL = HERE.parents[1] / "build/osimage", HERE.parents[1] / "build/metal"
INSTALLER = Path(os.environ.get("MALUM", HERE.parents[2] / "ProjectMalum")) / "boards" / "raspberry-pi-5" / "installer"


def copy(source: int, from_offset: int, size: int, target: int, offset: int) -> None:
    """Shares the blocks where the file system can"""
    at = 0
    while at < size:
        done = os.copy_file_range(source, target, min(size - at, 1 << 28), from_offset + at, offset + at)
        if not done:
            raise OSError("a system image ended too early")
        at += done
    os.fsync(target)


def use_our_plugin(spec: Path) -> None:
    program, info = METAL / "MalumMaliMetal", METAL / "Info.plist"
    orders = json.loads(spec.read_text())
    if not program.exists() or not orders["options"].get("metal_bundle"):
        return
    bundle = spec.parent / "MalumMaliMetal.bundle"
    shutil.rmtree(bundle, ignore_errors=True)
    (bundle / "Contents/MacOS").mkdir(parents=True)
    shutil.copy(info, bundle / "Contents")
    shutil.copy(program, bundle / "Contents/MacOS")
    orders["options"]["metal_bundle"] = str(bundle)
    spec.write_text(json.dumps(orders))


def write_disk() -> int:
    import install_events as events
    import install_media as media
    import ipsw_stream
    import linux_build

    download = ipsw_stream.write_image

    def write_image(ipsw, key, fd, offset, resume):
        name, pinned = media.IMAGES[key]
        source = LOCAL / name
        if pinned and source.exists() and not resume.get(key):
            events.CURRENT.info(media.STEP, f"Copying {name} from {LOCAL}")
            size = source.stat().st_size
            with source.open("rb") as file:
                copy(file.fileno(), 0, size, fd, offset)
            if size == ipsw_stream.image_size(ipsw, key) and \
                    ipsw_stream.read_back(fd, offset, size, f"Checking {name}", "sha256") == pinned:
                return
            events.CURRENT.warning(media.STEP, f"{source} is not what Apple published; downloading it")
        download(ipsw, key, fd, offset, resume)
        if pinned:  # it has been checked
            LOCAL.mkdir(parents=True, exist_ok=True)
            with source.with_suffix(".part").open("wb") as file:
                copy(fd, offset, ipsw_stream.image_size(ipsw, key), file.fileno(), 0)
            source.with_suffix(".part").replace(source)

    use_our_plugin(Path(sys.argv[1]))
    ipsw_stream.write_image = write_image
    runpy.run_path(linux_build.__file__, run_name="__main__")  # with its own handling of errors
    return 0


def main() -> int:
    sys.path[:0] = [str(INSTALLER)]
    if sys.argv[1:2] == ["--write-disk"]:
        del sys.argv[1]
        import malum_install  # noqa: F401 -- it adds the installer's other folders to the path
        return write_disk()
    import malum_install

    helper = malum_install.helper

    def ours(args, name, *rest, **named):
        command = helper(args, name, *rest, **named)
        if name != "linux_build.py" or named.get("root"):
            return command
        return [str(HERE) if Path(part).name == name else part for part in command] + ["--write-disk"]

    malum_install.helper = ours
    return malum_install.main()


if __name__ == "__main__":
    sys.exit(main())
