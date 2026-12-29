"""Verify that QRP2 differs from an earlier QRP1 capture only by descriptors."""
import argparse
import struct
from pathlib import Path

from qpu_compare import write


def unpack(data):
    magic, size, count, programs = struct.unpack_from("<4sIII", data)
    if magic != b"QRP2" or size != len(data) or size > 1048576 or not 0 < count <= 32768:
        raise ValueError("invalid QRP2 header")
    legacy = bytearray(struct.pack("<4sIII", b"QRP1", 0, count, programs))
    rows = []
    at = 16
    unique = 0
    for index in range(count):
        _, _, _, _, program, words, uniforms, reads = struct.unpack_from("<8I", data, at)
        if words:
            if program != unique or words > 4096:
                raise ValueError("invalid program")
            unique += 1
        if program >= unique or reads > 64 or uniforms + 2*reads > 256:
            raise ValueError("invalid pass")
        end = at + 32 + 8*words + 4*uniforms
        legacy.extend(data[at:end])
        at = end
        aliases = {}
        for j in range(reads):
            alias, p = struct.unpack_from("<II", data, at)
            at += 8
            w, h, mode = (p >> 8) & 2047, (p >> 20) & 2047, p & 255
            if (mode not in (5, 149) or p & 0x80080000 or
                    not 1 <= w <= 1024 or not 1 <= h <= 1024):
                raise ValueError("unsupported sampler")
            if alias == j+1:
                aliases[alias] = (w, h)
            if aliases.get(alias) != (w, h):
                raise ValueError("invalid texture alias")
            rows.append(dict(index=index, program=program, lookup=j, alias=alias, width=w, height=h,
                             layout="LT" if min(w, h) <= 16 else "T",
                             sampling="linear" if mode == 5 else "nearest"))
    if at != size or not 0 < unique == programs <= 64:
        raise ValueError("incomplete capture")
    struct.pack_into("<I", legacy, 4, len(legacy))
    return bytes(legacy), rows


def equivalent(a, b):
    if a == b:
        return True
    if a[:4] == b"QRP2" and b[:4] == b"QRP1":
        return unpack(a)[0] == b
    if b[:4] == b"QRP2" and a[:4] == b"QRP1":
        return unpack(b)[0] == a
    return False


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    parser.add_argument("original", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    data, rows = unpack(args.capture.read_bytes())
    if data != args.original.read_bytes():
        raise ValueError("changed workload")
    if rows:
        write(args.output, rows)
    print(f"{len(rows)} descriptors, QRP1 projection matches")
