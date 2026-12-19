#!/usr/bin/env python3
"""Convert a raw 320x170 RGB565 dump (render_host output) to a PNG.
usage: png.py in.rgb565 out.png [scale]"""
import struct
import sys
import zlib

W, H = 320, 170


def main():
    src, dst = sys.argv[1], sys.argv[2]
    scale = int(sys.argv[3]) if len(sys.argv) > 3 else 3
    px = struct.unpack("<%dH" % (W * H), open(src, "rb").read())
    rows = bytearray()
    for y in range(H):
        line = bytearray()
        for x in range(W):
            c = px[y * W + x]
            r, g, b = (c >> 11) & 31, (c >> 5) & 63, c & 31
            line += bytes((r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2)) * scale
        for _ in range(scale):
            rows += b"\x00" + line

    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)

    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W * scale, H * scale, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(rows), 9)) + chunk(b"IEND", b"")
    open(dst, "wb").write(png)


if __name__ == "__main__":
    main()
