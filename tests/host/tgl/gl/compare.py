"""compare.py DIR PROGRAM.c...: are the pictures DIR/*.png what OpenGL draws?
compare.py --store DIR PROGRAM.c...: write expected.bin from DIR/*.ppm (mesa/make.sh).

Each picture is 320 x 170; both sides are averaged over 4 x 4 pixels first, so
an edge or line one pixel off costs little and a wrong colour, side or place a lot."""
import os
import struct
import sys
import zlib

W, H, N = 320, 170, 4
CW, CH = W // N, H // N
EXPECTED = os.path.join(os.path.dirname(__file__), "expected.bin")


def ppm(path):
    data = open(path, "rb").read()
    px = bytearray(data[data.index(b"255\n") + 4:])
    # to RGB565 as the V3D's tile store rounds (measured: drivers/vc/v3d_shaders.h), and back as the PNG has it
    five = bytes((n << 3 | n >> 2) for n in ((v - v // 32 + 4) >> 3 for v in range(256)))
    six = bytes((n << 2 | n >> 4) for n in ((v - v // 64 + 2) >> 2 for v in range(256)))
    for c, to in enumerate((five, six, five)):
        px[c::3] = px[c::3].translate(to)
    return bytes(px)


def png(path):
    data, i, z = open(path, "rb").read(), 8, b""
    while i < len(data):
        n = struct.unpack(">I", data[i:i + 4])[0]
        if data[i + 4:i + 8] == b"IDAT":
            z += data[i + 8:i + 8 + n]
        i += 12 + n
    raw, row = zlib.decompress(z), W * 3 + 1
    return b"".join(raw[y * row + 1:(y + 1) * row] for y in range(H))


def small(px):
    out = bytearray()
    for y in range(CH):
        rows = [px[(y * N + k) * W * 3:(y * N + k + 1) * W * 3] for k in range(N)]
        for x in range(CW):
            for c in range(3):
                at = x * N * 3 + c
                out.append(sum(sum(r[at:at + N * 3:3]) for r in rows) // (N * N))
    return bytes(out)


# OpenGL leaves these open: which diagonal cuts a quad with four colours in two,
# and the pixel at the end of a line on a border between pixels.
OPEN = {"t_midmat": 30, "t_lines": 16}

store = sys.argv[1] == "--store"
where, programs = sys.argv[1 + store], sys.argv[2 + store:]
names = [os.path.basename(p)[:-2] for p in programs]
size = CW * CH * 3
if store:
    data = b"".join(n.encode().ljust(16, b"\0") + small(ppm(f"{where}/{n}.ppm")) for n in names)
    open(EXPECTED, "wb").write(zlib.compress(data, 9))
    print(f"{len(names)} pictures, {os.path.getsize(EXPECTED)} bytes")
    sys.exit()
data = zlib.decompress(open(EXPECTED, "rb").read())
expected = {data[i:i + 16].rstrip(b"\0").decode(): data[i + 16:i + 16 + size] for i in range(0, len(data), 16 + size)}
bad = 0
for n in names:
    have, want = small(png(f"{where}/{n}.png")), expected[n]
    worst = [max(abs(have[i + c] - want[i + c]) for c in range(3)) for i in range(0, size, 3)]
    # one step of RGB565 is free: 0.1 is 25.5 of 255, and either way of rounding is right
    mean, off = sum(max(0, w - 8) for w in worst) / len(worst), sum(w > 40 for w in worst)
    good = mean < 1 and off <= OPEN.get(n, 8) and len(set(want)) > 2
    bad += not good
    print(f"{'  ' if good else 'FAIL'} {n:12} mean difference beyond one step {mean:4.2f} of 255, {off} of {len(worst)} places off")
print(f"tgl pictures: {len(names)} checks, {bad} failures")
sys.exit(bad != 0)
