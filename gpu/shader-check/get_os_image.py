"""Takes one encrypted image out of the IPSW and decrypts it, with Malum's code. Needs the network once: Apple's server gives the key.

Usage: get_os_image.py FILE.ipsw 141-12228-174.dmg.aea OUTPUT_FOLDER   (the macOS system volume; 25 GB of space)"""
import sys, zipfile, shutil
from pathlib import Path
sys.path.insert(0, "/malum/core/kernel")
import fetch_macos27_rootfs as f
ipsw, name, out = sys.argv[1], sys.argv[2], Path(sys.argv[3])
enc, dec = out / name, out / name.removesuffix(".aea")
if not dec.exists():
    if not enc.exists():
        part = enc.with_suffix(".part")
        with zipfile.ZipFile(ipsw) as z, z.open(name) as s, part.open("wb") as d:
            shutil.copyfileobj(s, d, 1 << 24)
        part.replace(enc)
    f.decrypt_aea_file(enc, dec)
print(dec, dec.stat().st_size)
