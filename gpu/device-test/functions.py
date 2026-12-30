"""functions.py FILE.metallib FOLDER [NAME...]: writes the bitcode (AIR) of an Apple shader library's functions, one file each."""
import struct
import sys
from pathlib import Path


def functions(data: bytes):
    """(name, bitcode) of each function."""
    if data[:4] == b"\xca\xfe\xba\xbe":  # for several GPUs; the AIR part has CPU type 0x01000017
        for i in range(struct.unpack(">I", data[4:8])[0]):
            cpu, _, at, size, _ = struct.unpack(">5I", data[8 + 20 * i:28 + 20 * i])
            if cpu == 0x01000017:
                data = data[at:at + size]
                break
    if data[:4] != b"MTLB":
        raise ValueError("not a metallib")
    table, code = struct.unpack("<Q", data[0x18:0x20])[0], struct.unpack("<Q", data[0x48:0x50])[0]
    at = table + 4
    for _ in range(struct.unpack("<I", data[table:at])[0]):
        end, p, tags = at + struct.unpack("<I", data[at:at + 4])[0], at + 4, {}
        while p + 6 <= end and data[p:p + 4] != b"ENDT":
            n = struct.unpack("<H", data[p + 4:p + 6])[0]
            tags[data[p:p + 4]] = data[p + 6:p + 6 + n]
            p += 6 + n
        start = code + struct.unpack("<3Q", tags[b"OFFT"][:24])[2]
        yield tags[b"NAME"].rstrip(b"\0").decode(), data[start:start + struct.unpack("<Q", tags[b"MDSZ"][:8])[0]]
        at = end


if __name__ == "__main__":
    folder, wanted = Path(sys.argv[2]), set(sys.argv[3:])
    folder.mkdir(parents=True, exist_ok=True)
    for name, code in functions(Path(sys.argv[1]).read_bytes()):
        if not wanted or name in wanted:
            (folder / f"{name}.air").write_bytes(code)
