"""What no file gives: how often something was asked for, chains of sheets, and files with other types."""
import json
import re
import struct
import zlib


def font(advances):
    """A TrueType font whose characters are squares of one em, {character: advance in em}."""
    def table_of(chars):
        seg = [(c, c, i + 1) for i, c in enumerate(chars)] + [(0xFFFF, 0xFFFF, 0)]
        n = len(seg)
        two = 1
        while two * 2 <= n:
            two *= 2
        sub = struct.pack(">HHHH", n * 2, two * 2, two.bit_length() - 1, n * 2 - two * 2)
        sub += b"".join(struct.pack(">H", s[1]) for s in seg) + b"\0\0" + b"".join(struct.pack(">H", s[0]) for s in seg)
        sub += b"".join(struct.pack(">H", (g - a) & 0xFFFF) for a, _, g in seg[:-1]) + struct.pack(">H", 1) + b"\0\0" * n
        return struct.pack(">HHHHI", 0, 1, 3, 1, 12) + struct.pack(">HHH", 4, 6 + len(sub), 0) + sub
    chars = sorted(advances)
    n = len(chars) + 1
    square = struct.pack(">hhhhh", 1, 0, 0, 1000, 1000) + struct.pack(">HH", 3, 0) + bytes([1] * 4)
    square += struct.pack(">hhhh", 0, 1000, 0, -1000) + struct.pack(">hhhh", 0, 0, 1000, 0)
    names = "".join(["Test", "Regular", "Test Regular", "Test-Regular"]).encode("utf-16-be")
    at, records = 0, b""
    for i, t in ((1, "Test"), (2, "Regular"), (4, "Test Regular"), (6, "Test-Regular")):
        records += struct.pack(">HHHHHH", 3, 1, 0x409, i, len(t) * 2, at)
        at += len(t) * 2
    widest = int(max(advances.values()) * 1000)
    tables = {
        b"OS/2": struct.pack(">HhHHH", 4, 1000, 400, 5, 0) + struct.pack(">10h", *[100] * 10) + struct.pack(">h", 0) + bytes(10) + bytes(16) + b"TEST"
                 + struct.pack(">HHHhhhHH", 64, chars[0], chars[-1], 1000, 0, 0, 1000, 0) + bytes(8) + struct.pack(">hhHHH", 500, 1000, 0, 32, 1),
        b"cmap": table_of(chars),
        b"glyf": square * n,
        b"head": struct.pack(">IIIIHHQQhhhhHHhhh", 0x10000, 0x10000, 0, 0x5F0F3CF5, 3, 1000, 0, 0, 0, 0, 1000, 1000, 0, 8, 2, 1, 0),
        b"hhea": struct.pack(">IhhhHhhhhhhhhhhhH", 0x10000, 1000, 0, 0, widest, 0, 0, 1000, 1, 0, 0, 0, 0, 0, 0, 0, n),
        b"hmtx": struct.pack(">Hh", 1000, 0) + b"".join(struct.pack(">Hh", int(advances[c] * 1000), 0) for c in chars),
        b"loca": b"".join(struct.pack(">I", i * len(square)) for i in range(n + 1)),
        b"maxp": struct.pack(">IHHHHHHHHHHHHHH", 0x10000, n, 4, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0),
        b"name": struct.pack(">HHH", 0, 4, 6 + len(records)) + records + names,
        b"post": struct.pack(">IIhhIIIII", 0x30000, 0, 0, 0, 0, 0, 0, 0, 0),
    }
    return tables


def _sum(b):
    b += bytes(-len(b) % 4)
    return sum(struct.unpack(f">{len(b) // 4}I", b)) & 0xFFFFFFFF


def ttf(tables):
    n = len(tables)
    head = struct.pack(">IHHHH", 0x10000, n, 128, 3, n * 16 - 128)
    at, body = 12 + 16 * n, b""
    for tag, b in sorted(tables.items()):
        head += tag + struct.pack(">III", _sum(b), at + len(body), len(b))
        body += b + bytes(-len(b) % 4)
    whole = bytearray(head + body)
    where = whole.index(struct.pack(">I", 0x5F0F3CF5)) - 4
    whole[where:where + 4] = struct.pack(">I", (0xB1B0AFBA - _sum(bytes(whole))) & 0xFFFFFFFF)
    return bytes(whole)


def woff(plain):
    n = struct.unpack(">H", plain[4:6])[0]
    at, head, body = 44 + 20 * n, b"", b""
    for i in range(n):
        tag, total, off, size = struct.unpack(">4sIII", plain[12 + 16 * i:28 + 16 * i])
        b = plain[off:off + size]
        z = zlib.compress(b, 9)
        z = z if len(z) < size else b
        head += tag + struct.pack(">IIII", at + len(body), len(z), size, total)
        body += z + bytes(-len(z) % 4)
    return struct.pack(">4sIIHHIHHIIIII", b"wOFF", 0x10000, at + len(body), n, 0, len(plain), 1, 0, 0, 0, 0, 0, 0) + head + body


def woff2(plain):
    """Not compressed: Brotli has a kind of block for that."""
    known = [b"cmap", b"head", b"hhea", b"hmtx", b"maxp", b"name", b"OS/2", b"post", b"cvt ", b"fpgm", b"glyf", b"loca"]
    n = struct.unpack(">H", plain[4:6])[0]
    rows = [struct.unpack(">4sIII", plain[12 + 16 * i:28 + 16 * i]) for i in range(n)]
    head, data = b"", b""
    for tag, _, off, size in rows:
        head += bytes([known.index(tag) | (3 << 6 if tag in (b"glyf", b"loca") else 0)])      # 3: as they are
        parts = [size & 127]
        while size >> 7 * len(parts):
            parts.insert(0, size >> 7 * len(parts) & 127 | 128)
        head += bytes(parts)
        data += plain[off:off + size]
    bits = 0 | 0 << 1 | 0 << 2 | (len(data) - 1) << 4 | 1 << 20       # window; not the last; 4 nibbles; length; as it is
    z = bits.to_bytes(3, "little") + data + b"\3"
    total = 48 + len(head) + len(z)
    pad = -total % 4
    return struct.pack(">4sIIHHIIHHIIIII", b"wOF2", 0x10000, total + pad, n, 0, len(plain), len(z), 1, 0, 0, 0, 0, 0, 0) + head + z + bytes(pad)




def answer(h, path, query, body):
    if path == "/asked":                                 # how often a path with this in it
        h.reply(json.dumps(sum(query in p for _, p in h.server.seen if "/asked" not in p)).encode(), ctype="application/json")
        return True
    if path == "/other":                                 # an address of this area on the other origin
        h.reply(f"http://{h.headers['Host'].split(':')[0]}:{h.server.other}/display{query}".encode())
        return True
    if path.startswith("/font/"):                        # a.ttf, a.woff, a.woff2: U+E000 and A are 3 em; b: they are 2 em, U+E001 too
        name, kind = path[6:].split(".")
        plain = ttf(font({0xE000: 3, 0x41: 3} if name == "a" else {0xE000: 2, 0xE001: 2, 0x41: 2}))
        free = [("Access-Control-Allow-Origin", "*")] if query == "free" else []
        h.reply({"ttf": lambda f: f, "woff": woff, "woff2": woff2}[kind](plain), ctype="font/" + kind, headers=free)
        return True
    m = re.fullmatch(r"/chain/(\d+)\.css", path)         # n imports n - 1; the last one sets #chain
    if m:
        n = int(m.group(1))
        h.reply((f'@import "{n - 1}.css"; #chain{n} {{ width: {n}0px }}' if n else "#chain0 { width: 7px }").encode(), ctype="text/css")
        return True
    if path == "/twice.css":                             # two of the same, each with two of the same, ...
        n = int(query or 0)
        h.reply((f'@import "twice.css?{n - 1}"; @import "twice.css?{n - 1}"; ' if n else "").encode() + b"#twice { width: 33px }", ctype="text/css")
        return True
