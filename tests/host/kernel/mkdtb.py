#!/usr/bin/env python3
"""Write a minimal flattened device tree with /chosen rng-seed + kaslr-seed
(like the Raspberry Pi firmware provides) for testing the kernel's DTB
entropy path:  czrun --qemu-arg=-dtb --qemu-arg=OUT.dtb
usage: mkdtb.py OUT.dtb"""
import os
import struct
import sys

strings = b""
def stroff(name):
    global strings
    i = strings.find(name.encode() + b"\0")
    if i < 0:
        i = len(strings)
        strings += name.encode() + b"\0"
    return i

def pad4(b):
    return b + b"\0" * (-len(b) % 4)

def node(name, *body):
    return struct.pack(">I", 1) + pad4(name.encode() + b"\0") + b"".join(body) + struct.pack(">I", 2)

def prop(name, data):
    return struct.pack(">III", 3, len(data), stroff(name)) + pad4(data)

cells = lambda *v: struct.pack(">" + "I" * len(v), *v)
dt = node("",
          prop("#address-cells", cells(1)), prop("#size-cells", cells(1)),
          prop("compatible", b"raspberrypi,3-model-a-plus\0"),
          node("memory@0", prop("device_type", b"memory\0"), prop("reg", cells(0, 0x1C000000))),
          node("chosen", prop("rng-seed", os.urandom(64)), prop("kaslr-seed", os.urandom(8)))) \
    + struct.pack(">I", 9)
rsv = b"\0" * 16
off_rsv = 40
off_struct = off_rsv + len(rsv)
off_strings = off_struct + len(dt)
total = off_strings + len(strings)
hdr = struct.pack(">10I", 0xd00dfeed, total, off_struct, off_strings, off_rsv, 17, 16, 0, len(strings), len(dt))
with open(sys.argv[1], "wb") as f:
    f.write(hdr + rsv + dt + strings)
print(f"{sys.argv[1]}: {total} bytes")
