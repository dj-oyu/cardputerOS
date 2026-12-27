#!/usr/bin/env python3
"""Make a raw SD card image with a GPT and FAT file systems (needs mtools).

  mkgpt.py OUT.img MIB esp:32[:DIR] data:64[:DIR] ...

Partitions follow each other from 1 MiB on; the last one takes the rest if its size is 0.  Kinds:
esp (EFI system), data (Microsoft basic data), linux (a type the OS must ignore).  DIR is copied to
the root of the file system.  MIB must be a power of two for QEMU.  Only writes OUT.img.
"""
import os
import struct
import subprocess
import sys
import uuid
import zlib

TYPES = {"esp": "C12A7328-F81F-11D2-BA4B-00A0C93EC93B", "data": "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7",
         "linux": "0FC63DAF-8483-4772-8E79-3D69D8477DE4"}
ENTRIES, ESIZE = 128, 128


def header(my, alt, first, last, array_lba, array_crc, disk):
    h = struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, 0, 0, my, alt, first, last,
                    disk.bytes_le, array_lba, ENTRIES, ESIZE, array_crc)
    return h[:16] + struct.pack("<I", zlib.crc32(h)) + h[20:]


def tables(total, parts):
    """parts: (kind, first, last).  Returns {lba: bytes} of the protective MBR and both GPT copies."""
    arr = bytearray(ENTRIES * ESIZE)
    for i, (kind, first, last) in enumerate(parts):
        t = uuid.UUID(TYPES[kind]).bytes_le
        g = uuid.uuid5(uuid.NAMESPACE_OID, f"part{i}").bytes_le
        struct.pack_into("<16s16sQQQ72s", arr, i * ESIZE, t, g, first, last, 0, kind.encode("utf-16-le"))
    crc = zlib.crc32(bytes(arr))
    disk = uuid.uuid5(uuid.NAMESPACE_OID, "disk")
    n = len(arr) // 512
    mbr = bytearray(512)
    mbr[446:462] = struct.pack("<B3sB3sII", 0, b"\0\x02\0", 0xEE, b"\xff\xff\xff", 1, min(total - 1, 0xFFFFFFFF))
    mbr[510:512] = b"\x55\xaa"
    first, last = 2 + n, total - 2 - n
    return {0: bytes(mbr), 1: header(1, total - 1, first, last, 2, crc, disk), 2: bytes(arr),
            total - 1 - n: bytes(arr), total - 1: header(total - 1, 1, first, last, total - 1 - n, crc, disk)}


def make(out, mib, specs):
    total, lba, parts, dirs = mib * 2048, 2048, [], []
    for s in specs:
        kind, size, *d = s.split(":", 2)
        n = int(size) * 2048 or (total - 34 - lba) // 2048 * 2048
        parts.append((kind, lba, lba + n - 1))
        dirs.append(d[0] if d else None)
        lba += n
    if os.path.exists(out):
        os.remove(out)
    with open(out, "wb") as f:
        f.truncate(total * 512)
        for at, data in tables(total, parts).items():
            f.seek(at * 512)
            f.write(data)
    env = dict(os.environ, MTOOLS_SKIP_CHECK="1")
    for i, ((kind, first, last), d) in enumerate(zip(parts, dirs)):
        if kind == "linux":
            continue
        img = f"{out}@@{first * 512}"
        n = last - first + 1
        fat = ["-F"] if n >= 70000 else []
        subprocess.run(["mformat", "-i", img, *fat, "-T", str(n), "-h", "64", "-s", "32", "-H", str(first), "-c", "1",
                        "-N", f"{0xC0DE0000 + i:08x}", "-v", f"{kind.upper()}{i + 1}", "::"],
                       check=True, env=env)
        for e in sorted(os.listdir(d)) if d else []:
            subprocess.run(["mcopy", "-i", img, "-s", "-Q", "-m", "-o", os.path.join(d, e), "::/"], check=True, env=env)
    return parts


if __name__ == "__main__":
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    for kind, first, last in make(sys.argv[1], int(sys.argv[2]), sys.argv[3:]):
        print(f"{kind}: LBA {first}..{last}")
