#!/usr/bin/env python3
"""Generate the CardputerOS bitmap fonts (gui/gfx/fonts/font_*.c) from
permissively licensed BDF sources.

  cz_font_5x7   status bar   X11 misc-fixed 5x7            (public domain)
  cz_font_6x8   terminal     X11 misc-fixed 6x9, cropped to 8 rows (public domain)
                             + half-width katakana from Misaki Gothic (U+FF61-FF9F)
                             + procedurally drawn box drawing (U+2500-257F),
                             block elements (U+2580-259F), braille (U+2800-28FF)
                             and DEC scan lines (U+23BA-23BD) that tile the 6x8 cell
  cz_font_8x16  UI           ProggyClean 7x13 in a 7x16 cell (MIT, T. Grimmer): Latin-1
                             and the cp1252 punctuation (curly quotes, dashes, ellipsis,
                             bullet, euro), baseline 11 so capitals sit where Spleen's did;
                             macron vowels (Ā ā ... Ū ū) built from its acute letters.
                             The name is historical: the advance is 7 px.
  cz_font_spleen16  UI fallback  Spleen 8x16 beyond Latin-1 (BSD-2-Clause, F. Cambus):
                             Latin Extended, Greek, Cyrillic, arrows, box drawing, ...
  cz_font_ja12  CJK fallback X11 misc-fixed 12x13ja        (public domain)
                             kana, CJK symbols, fullwidth forms, JIS X 0208 level-1 kanji
  cz_font_misaki8  CJK fallback of cz_font_6x8 (terminal: a wide character takes two
                             6x8 cells): Misaki Gothic 8x8 (M+ style free licence,
                             Num Kadoma), the full-width glyphs: kana, symbols, fullwidth
                             forms, JIS X 0208 level-1 and level-2 kanji

Usage:
  python3 gui/gfx/tools/genfonts.py [--src DIR] [--out gui/gfx/fonts]

Sources are downloaded into --src (default build/fontsrc, git-ignored) on
first use and verified by SHA-256.  Output is deterministic.
"""
import argparse
import gzip
import hashlib
import os
import struct
import sys
import unicodedata
import urllib.request
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
XORG = "https://gitlab.freedesktop.org/xorg/font/misc-misc/-/raw/master/"
SPLEEN = "https://raw.githubusercontent.com/fcambus/spleen/master/"
PROGGY = "https://raw.githubusercontent.com/bluescan/proggyfonts/139ec08a38096161291792313ef5803fc4f0e37b/"
SOURCES = {
    "5x7.bdf": (XORG + "5x7.bdf", "57197fb80351bd95d00110eb710158706cca883f517bdf3c4db373332ef894ca"),
    "6x9.bdf": (XORG + "6x9.bdf", "ea08f02d4d5fd33616fadd55716f0303db98b8eb5be3ed025321b784f164ed1b"),
    "spleen-8x16.bdf": (SPLEEN + "spleen-8x16.bdf", "f74bbf03d508791629f3b0ba37926851a7c5cd78f4fc069e7a270447d82c48dd"),
    "12x13ja.bdf": (XORG + "12x13ja.bdf", "29f1edcfe319996a7c228bcb28f7445153fe16bcbcecd83fef8e8b946e2ee5ee"),
    "ProggyClean.pcf.gz": (PROGGY + "ProggyOriginal/ProggyClean.pcf.gz",
                           "5893e0b853d6dd1d9ee59636fbffbc5e6de77cb4ed1ad6cdedc45682cc70a4ea"),
    "misaki_bdf_2021-05-05.zip": ("https://littlelimit.net/arc/misaki/misaki_bdf_2021-05-05.zip",
                                  "a275f173cf5935890f84d3e65d05b1bf73028e4d4bf41cb3de0ef3b5ebe8e217"),
}


# ---------------------------------------------------------------- BDF ----
def fetch(src, name):
    url, sha = SOURCES[name]
    path = os.path.join(src, name)
    if not os.path.exists(path):
        os.makedirs(src, exist_ok=True)
        print(f"downloading {url}")
        with urllib.request.urlopen(url) as r:
            data = r.read()
        with open(path, "wb") as f:
            f.write(data)
    with open(path, "rb") as f:
        got = hashlib.sha256(f.read()).hexdigest()
    if got != sha:
        sys.exit(f"{path}: sha256 mismatch ({got})")
    return path


def parse_bdf(path):
    """Returns ({cp: (w, h, xoff, yoff, [[bit]*w]*h)}, ascent, descent)."""
    glyphs, asc, desc = {}, 0, 0
    with open(path, encoding="latin-1") as f:
        lines = f.read().splitlines()
    i, cur = 0, None
    while i < len(lines):
        ln = lines[i]
        if ln.startswith("FONT_ASCENT"):
            asc = int(ln.split()[1])
        elif ln.startswith("FONT_DESCENT"):
            desc = int(ln.split()[1])
        elif ln.startswith("STARTCHAR"):
            cur = {}
        elif cur is not None and ln.startswith("ENCODING"):
            cur["cp"] = int(ln.split()[1])
        elif cur is not None and ln.startswith("BBX"):
            cur["bbx"] = tuple(int(x) for x in ln.split()[1:5])
        elif cur is not None and ln.startswith("BITMAP"):
            w, h, xo, yo = cur["bbx"]
            rows = []
            i += 1
            while not lines[i].startswith("ENDCHAR"):
                hexs = lines[i].strip()
                v, n = int(hexs, 16), len(hexs) * 4
                rows.append([(v >> (n - 1 - x)) & 1 for x in range(w)])
                i += 1
            if cur.get("cp", -1) >= 0:
                glyphs[cur["cp"]] = (w, h, xo, yo, rows)
            cur = None
        i += 1
    return glyphs, asc, desc


# ---------------------------------------------------------------- PCF ----
def parse_pcf(path):
    """X11 PCF font (gzip or not) -> ({code: (w, h, xoff, yoff, rows)}, ascent,
    descent, FONT name), glyphs in parse_bdf's shape.  Codes are the font's own
    encoding (see the FONT name's charset)."""
    with open(path, "rb") as f:
        raw = f.read()
    if raw[:2] == b"\x1f\x8b":
        raw = gzip.decompress(raw)
    if raw[:4] != b"\x01fcp":
        sys.exit(f"{path}: not a PCF font")
    tables = {}
    for i in range(struct.unpack_from("<i", raw, 4)[0]):
        typ, _, _, off = struct.unpack_from("<iiii", raw, 8 + 16 * i)
        tables[typ] = off

    def table(typ):                       # -> (format, byte order, data start)
        fmt, = struct.unpack_from("<i", raw, tables[typ])
        return fmt, ">" if fmt & 4 else "<", tables[typ] + 4

    # properties: only FONT (the XLFD name, for the charset)
    fmt, e, p = table(1)
    nprops, = struct.unpack_from(e + "i", raw, p)
    p += 4
    props = [struct.unpack_from(e + "ibi", raw, p + 9 * i) for i in range(nprops)]
    p += 9 * nprops + ((4 - (nprops & 3)) & 3)
    ssize, = struct.unpack_from(e + "i", raw, p)
    strings = raw[p + 4:p + 4 + ssize]

    def cstr(o):
        return strings[o:strings.index(b"\0", o)].decode("latin-1")
    xlfd = next((cstr(v) for n, s, v in props if s and cstr(n) == "FONT"), "")
    # accelerators: font ascent / descent
    fmt, e, p = table(256 if 256 in tables else 2)
    asc, desc = struct.unpack_from(e + "ii", raw, p + 8)
    # metrics: (left bearing, right bearing, advance, ascent, descent)
    fmt, e, p = table(4)
    if fmt & 0x100:                       # compressed: 5 bytes, each + 0x80
        n, = struct.unpack_from(e + "h", raw, p)
        metrics = [tuple(b - 0x80 for b in raw[p + 2 + 5 * i:p + 7 + 5 * i]) for i in range(n)]
    else:
        n, = struct.unpack_from(e + "i", raw, p)
        metrics = [struct.unpack_from(e + "5h", raw, p + 4 + 12 * i) for i in range(n)]
    # bitmaps
    fmt, e, p = table(8)
    n, = struct.unpack_from(e + "i", raw, p)
    offs = struct.unpack_from(e + "%di" % n, raw, p + 4)
    p += 4 + 4 * n
    data = raw[p + 16:p + 16 + struct.unpack_from(e + "4i", raw, p)[fmt & 3]]
    pad, unit = 1 << (fmt & 3), 1 << ((fmt >> 4) & 3)
    msbit, msbyte = bool(fmt & 8), bool(fmt & 4)

    def glyph(i):
        lb, rb, _, a, d = metrics[i]
        w, h = rb - lb, a + d
        stride = ((w + 7) // 8 + pad - 1) // pad * pad
        rows = []
        for r in range(h):
            b = bytearray(data[offs[i] + r * stride:offs[i] + (r + 1) * stride])
            if msbit != msbyte and unit > 1:   # bytes of a scan unit are swapped
                for k in range(0, len(b), unit):
                    b[k:k + unit] = b[k:k + unit][::-1]
            rows.append([(b[x // 8] >> (7 - x % 8 if msbit else x % 8)) & 1 for x in range(w)])
        return (w, h, lb, -d, rows)
    # encodings
    fmt, e, p = table(32)
    min2, max2, min1, max1, _ = struct.unpack_from(e + "5h", raw, p)
    span = max2 - min2 + 1
    idx = struct.unpack_from(e + "%dH" % (span * (max1 - min1 + 1)), raw, p + 10)
    glyphs = {}
    for k, gi in enumerate(idx):
        if gi != 0xFFFF:
            glyphs[((k // span + min1) << 8) | (k % span + min2)] = glyph(gi)
    return glyphs, asc, desc, xlfd


def place(g, cw, ch, ascent):
    """Render a BDF glyph into a cw x ch cell whose baseline is `ascent` rows from the top."""
    cell = [[0] * cw for _ in range(ch)]
    if g is None:
        return cell
    w, h, xo, yo, rows = g
    for r in range(h):
        y = ascent - (yo + h) + r
        for c in range(w):
            x = xo + c
            if rows[r][c] and 0 <= x < cw and 0 <= y < ch:
                cell[y][x] = 1
    return cell


def empty(cw, ch):
    return [[0] * cw for _ in range(ch)]


# ------------------------------------------------ procedural glyphs -------
# Box drawing: (left, right, up, down) arm styles: 0 none, 1 light, 2 heavy, 3 double
BOX = {
    0x2500: (1, 1, 0, 0), 0x2501: (2, 2, 0, 0), 0x2502: (0, 0, 1, 1), 0x2503: (0, 0, 2, 2),
    0x250C: (0, 1, 0, 1), 0x250D: (0, 2, 0, 1), 0x250E: (0, 1, 0, 2), 0x250F: (0, 2, 0, 2),
    0x2510: (1, 0, 0, 1), 0x2511: (2, 0, 0, 1), 0x2512: (1, 0, 0, 2), 0x2513: (2, 0, 0, 2),
    0x2514: (0, 1, 1, 0), 0x2515: (0, 2, 1, 0), 0x2516: (0, 1, 2, 0), 0x2517: (0, 2, 2, 0),
    0x2518: (1, 0, 1, 0), 0x2519: (2, 0, 1, 0), 0x251A: (1, 0, 2, 0), 0x251B: (2, 0, 2, 0),
    0x251C: (0, 1, 1, 1), 0x251D: (0, 2, 1, 1), 0x251E: (0, 1, 2, 1), 0x251F: (0, 1, 1, 2),
    0x2520: (0, 1, 2, 2), 0x2521: (0, 2, 2, 1), 0x2522: (0, 2, 1, 2), 0x2523: (0, 2, 2, 2),
    0x2524: (1, 0, 1, 1), 0x2525: (2, 0, 1, 1), 0x2526: (1, 0, 2, 1), 0x2527: (1, 0, 1, 2),
    0x2528: (1, 0, 2, 2), 0x2529: (2, 0, 2, 1), 0x252A: (2, 0, 1, 2), 0x252B: (2, 0, 2, 2),
    0x252C: (1, 1, 0, 1), 0x252D: (2, 1, 0, 1), 0x252E: (1, 2, 0, 1), 0x252F: (2, 2, 0, 1),
    0x2530: (1, 1, 0, 2), 0x2531: (2, 1, 0, 2), 0x2532: (1, 2, 0, 2), 0x2533: (2, 2, 0, 2),
    0x2534: (1, 1, 1, 0), 0x2535: (2, 1, 1, 0), 0x2536: (1, 2, 1, 0), 0x2537: (2, 2, 1, 0),
    0x2538: (1, 1, 2, 0), 0x2539: (2, 1, 2, 0), 0x253A: (1, 2, 2, 0), 0x253B: (2, 2, 2, 0),
    0x253C: (1, 1, 1, 1), 0x253D: (2, 1, 1, 1), 0x253E: (1, 2, 1, 1), 0x253F: (2, 2, 1, 1),
    0x2540: (1, 1, 2, 1), 0x2541: (1, 1, 1, 2), 0x2542: (1, 1, 2, 2), 0x2543: (2, 1, 2, 1),
    0x2544: (1, 2, 2, 1), 0x2545: (2, 1, 1, 2), 0x2546: (1, 2, 1, 2), 0x2547: (2, 2, 2, 1),
    0x2548: (2, 2, 1, 2), 0x2549: (2, 1, 2, 2), 0x254A: (1, 2, 2, 2), 0x254B: (2, 2, 2, 2),
    0x2550: (3, 3, 0, 0), 0x2551: (0, 0, 3, 3), 0x2552: (0, 3, 0, 1), 0x2553: (0, 1, 0, 3),
    0x2554: (0, 3, 0, 3), 0x2555: (3, 0, 0, 1), 0x2556: (1, 0, 0, 3), 0x2557: (3, 0, 0, 3),
    0x2558: (0, 3, 1, 0), 0x2559: (0, 1, 3, 0), 0x255A: (0, 3, 3, 0), 0x255B: (3, 0, 1, 0),
    0x255C: (1, 0, 3, 0), 0x255D: (3, 0, 3, 0), 0x255E: (0, 3, 1, 1), 0x255F: (0, 1, 3, 3),
    0x2560: (0, 3, 3, 3), 0x2561: (3, 0, 1, 1), 0x2562: (1, 0, 3, 3), 0x2563: (3, 0, 3, 3),
    0x2564: (3, 3, 0, 1), 0x2565: (1, 1, 0, 3), 0x2566: (3, 3, 0, 3), 0x2567: (3, 3, 1, 0),
    0x2568: (1, 1, 3, 0), 0x2569: (3, 3, 3, 0), 0x256A: (3, 3, 1, 1), 0x256B: (1, 1, 3, 3),
    0x256C: (3, 3, 3, 3),
    0x2574: (1, 0, 0, 0), 0x2575: (0, 0, 1, 0), 0x2576: (0, 1, 0, 0), 0x2577: (0, 0, 0, 1),
    0x2578: (2, 0, 0, 0), 0x2579: (0, 0, 2, 0), 0x257A: (0, 2, 0, 0), 0x257B: (0, 0, 0, 2),
    0x257C: (1, 2, 0, 0), 0x257D: (0, 0, 1, 2), 0x257E: (2, 1, 0, 0), 0x257F: (0, 0, 2, 1),
}
# dashed lines: cp -> (horizontal?, heavy?, dashes)
DASH = {
    0x2504: (1, 0, 3), 0x2505: (1, 1, 3), 0x2506: (0, 0, 3), 0x2507: (0, 1, 3),
    0x2508: (1, 0, 4), 0x2509: (1, 1, 4), 0x250A: (0, 0, 4), 0x250B: (0, 1, 4),
    0x254C: (1, 0, 2), 0x254D: (1, 1, 2), 0x254E: (0, 0, 2), 0x254F: (0, 1, 2),
}


def box_glyph(cp, w, h):
    g = empty(w, h)
    cx, cy = (w - 1) // 2, (h - 1) // 2

    def px(x, y):
        if 0 <= x < w and 0 <= y < h:
            g[y][x] = 1

    def hseg(x0, x1, y):
        for x in range(min(x0, x1), max(x0, x1) + 1):
            px(x, y)

    def vseg(y0, y1, x):
        for y in range(min(y0, y1), max(y0, y1) + 1):
            px(x, y)

    if cp in DASH:
        horiz, heavy, n = DASH[cp]
        length = w if horiz else h
        period = length / n
        for i in range(length):
            on = (i % period) < period - max(1, round(period / 3)) if period >= 3 else (i % 2 == 0)
            if not on:
                continue
            for t in range(2 if heavy else 1):
                if horiz:
                    px(i, cy + t)
                else:
                    px(cx + t, i)
        return g
    if cp in (0x256D, 0x256E, 0x256F, 0x2570):   # rounded corners
        right = cp in (0x256D, 0x2570)
        down = cp in (0x256D, 0x256E)
        if right:
            hseg(cx + 1, w - 1, cy)
        else:
            hseg(0, cx - 1, cy)
        if down:
            vseg(cy + 1, h - 1, cx)
        else:
            vseg(0, cy - 1, cx)
        return g
    if cp in (0x2571, 0x2572, 0x2573):           # diagonals
        for y in range(h):
            x = round(y * (w - 1) / (h - 1))
            if cp in (0x2572, 0x2573):
                px(x, y)
            if cp in (0x2571, 0x2573):
                px(w - 1 - x, y)
        return g
    L, R, U, D = BOX[cp]
    vdbl = U == 3 or D == 3
    hdbl = L == 3 or R == 3
    # double arms: 3-px band with the middle line erased
    erase = set()
    if L == 3:
        x_in = cx + 1 if vdbl else cx
        for x in range(0, x_in + 1):
            for t in (-1, 0, 1):
                px(x, cy + t)
        for x in range(0, (cx if (vdbl or R == 3) else cx - 1) + 1):
            erase.add((x, cy))
    if R == 3:
        x_in = cx - 1 if vdbl else cx
        for x in range(x_in, w):
            for t in (-1, 0, 1):
                px(x, cy + t)
        for x in range((cx if (vdbl or L == 3) else cx + 1), w):
            erase.add((x, cy))
    if U == 3:
        y_in = cy + 1 if hdbl else cy
        for y in range(0, y_in + 1):
            for t in (-1, 0, 1):
                px(cx + t, y)
        for y in range(0, (cy if (hdbl or D == 3) else cy - 1) + 1):
            erase.add((cx, y))
    if D == 3:
        y_in = cy - 1 if hdbl else cy
        for y in range(y_in, h):
            for t in (-1, 0, 1):
                px(cx + t, y)
        for y in range((cy if (hdbl or U == 3) else cy + 1), h):
            erase.add((cx, y))
    for (x, y) in erase:
        if 0 <= x < w and 0 <= y < h:
            g[y][x] = 0
    # single (light / heavy) arms: start at the outer rail of a double crossing
    def thick(st):
        return 2 if st == 2 else 1
    through_h = L in (1, 2) and R in (1, 2)
    through_v = U in (1, 2) and D in (1, 2)
    if L in (1, 2):
        end = cx - 2 if (vdbl and not through_h) else cx
        if not vdbl and (U == 2 or D == 2):
            end = cx + 1
        for t in range(thick(L)):
            hseg(0, end, cy + t)
    if R in (1, 2):
        start = cx + 2 if (vdbl and not through_h) else cx
        for t in range(thick(R)):
            hseg(start, w - 1, cy + t)
    if U in (1, 2):
        end = cy - 2 if (hdbl and not through_v) else cy
        if not hdbl and (L == 2 or R == 2):
            end = cy + 1
        for t in range(thick(U)):
            vseg(0, end, cx + t)
    if D in (1, 2):
        start = cy + 2 if (hdbl and not through_v) else cy
        for t in range(thick(D)):
            vseg(start, h - 1, cx + t)
    return g


def block_glyph(cp, w, h):
    g = empty(w, h)

    def fill(x0, y0, x1, y1):
        for y in range(y0, y1):
            for x in range(x0, x1):
                g[y][x] = 1

    def eighth(n, k):
        return int(n * k / 8 + 0.5)
    hx, hy = w // 2, h // 2
    if cp == 0x2580:
        fill(0, 0, w, hy)
    elif 0x2581 <= cp <= 0x2588:
        k = cp - 0x2580
        fill(0, h - eighth(h, k), w, h)
    elif 0x2589 <= cp <= 0x258F:
        k = 0x2590 - cp
        fill(0, 0, eighth(w, k), h)
    elif cp == 0x2590:
        fill(hx, 0, w, h)
    elif cp in (0x2591, 0x2592, 0x2593):
        for y in range(h):
            for x in range(w):
                if cp == 0x2591:
                    on = x % 2 == 0 and y % 2 == 0
                elif cp == 0x2592:
                    on = (x + y) % 2 == 0
                else:
                    on = not (x % 2 == 1 and y % 2 == 1)
                g[y][x] = 1 if on else 0
    elif cp == 0x2594:
        fill(0, 0, w, eighth(h, 1))
    elif cp == 0x2595:
        fill(w - eighth(w, 1), 0, w, h)
    else:
        quads = {0x2596: "LL", 0x2597: "LR", 0x2598: "UL", 0x2599: "UL LL LR", 0x259A: "UL LR",
                 0x259B: "UL UR LL", 0x259C: "UL UR LR", 0x259D: "UR", 0x259E: "UR LL",
                 0x259F: "UR LL LR"}[cp]
        for q in quads.split():
            x0, x1 = (0, hx) if q[1] == "L" else (hx, w)
            y0, y1 = (0, hy) if q[0] == "U" else (hy, h)
            fill(x0, y0, x1, y1)
    return g


def braille_glyph(cp, w, h):
    g = empty(w, h)
    bits = cp - 0x2800
    cols = [w // 2 - 2, w // 2] if w <= 6 else [w // 2 - 2, w // 2 + 1]
    step = h // 4
    rows = [i * step + (step - 1) // 2 for i in range(4)]
    dots = [(0, 0), (0, 1), (0, 2), (1, 0), (1, 1), (1, 2), (0, 3), (1, 3)]
    for b, (c, r) in enumerate(dots):
        if bits & (1 << b):
            g[rows[r]][cols[c]] = 1
    return g


def scanline_glyph(cp, w, h):
    g = empty(w, h)
    y = {0x23BA: 0, 0x23BB: (h - 1) // 4, 0x23BC: h - 1 - (h - 1) // 4, 0x23BD: h - 1}[cp]
    for x in range(w):
        g[y][x] = 1
    return g


# ------------------------------------------------------- C emitter ---------
def pack(cell, w):
    out = []
    bpr = (w + 7) // 8
    for row in cell:
        v = 0
        for x, b in enumerate(row):
            if b:
                v |= 0x80 >> (x % 8) << (8 * (bpr - 1 - x // 8))
        for k in range(bpr):
            out.append((v >> (8 * (bpr - 1 - k))) & 0xFF)
    return out


def c_bytes(data, per_line):
    lines = []
    for i in range(0, len(data), per_line):
        lines.append("    " + ", ".join("0x%02x" % b for b in data[i:i + per_line]) + ",")
    return "\n".join(lines)


def emit(path, sym, name, w, h, ascent, first, last, dense, ext, license_note, fallback=None):
    """dense: {cp: cell} for first..last, ext: {cp: cell} sparse (BMP)."""
    gb = (w + 7) // 8 * h
    out = []
    out.append("/* Generated by gui/gfx/tools/genfonts.py -- do not edit. */")
    out.append("/* " + license_note + " */")
    out.append("#include <cz/gfx.h>\n")
    per_line = gb if gb <= 16 else (gb // 2 if gb % 2 == 0 and gb // 2 <= 16 else 16)
    dense_bytes = []
    for cp in range(first, last + 1):
        dense_bytes += pack(dense.get(cp) or empty(w, h), w)
    if dense_bytes:
        out.append(f"static const u8 {sym}_bits[{len(dense_bytes)}] = {{  /* U+{first:04X}..U+{last:04X} */")
        out.append(c_bytes(dense_bytes, per_line))
        out.append("};\n")
    ecps = sorted(c for c in ext if c < 0x10000 and not (first <= c <= last))
    if ecps:
        out.append(f"static const u16 {sym}_ext_cp[{len(ecps)}] = {{")
        for i in range(0, len(ecps), 12):
            out.append("    " + ", ".join("0x%04x" % c for c in ecps[i:i + 12]) + ",")
        out.append("};\n")
        eb = []
        for c in ecps:
            eb += pack(ext[c], w)
        out.append(f"static const u8 {sym}_ext_bits[{len(eb)}] = {{")
        out.append(c_bytes(eb, per_line))
        out.append("};\n")
    if fallback:
        out.append(f"extern const cz_font_t {fallback} __attribute__((weak));\n")
    out.append(f"const cz_font_t {sym} = {{")
    out.append(f'    .name = "{name}",')
    out.append(f"    .width = {w}, .height = {h}, .baseline = {ascent},")
    out.append(f"    .first = 0x{first:x}, .last = 0x{last:x},")
    out.append(f"    .bitmap = {sym}_bits," if dense_bytes else "    .bitmap = NULL,")
    out.append("    .glyph = NULL,")
    if ecps:
        out.append(f"    .ext_cp = {sym}_ext_cp,")
        out.append(f"    .ext_bitmap = {sym}_ext_bits,")
        out.append(f"    .ext_count = {len(ecps)},")
    if fallback:
        out.append(f"    .fallback = &{fallback},")
    out.append("};")
    with open(path, "w") as f:
        f.write("\n".join(out) + "\n")
    print(f"{path}: {max(0, last - first + 1)} dense + {len(ecps)} sparse glyphs, "
          f"{len(dense_bytes) + len(ecps) * (gb + 2)} bytes")


def want_ext(cp):
    """Sparse ranges worth carrying in the small fonts."""
    ranges = [(0x0100, 0x0180),   # Latin Extended-A
              (0x0218, 0x021C),   # Romanian comma letters
              (0x0370, 0x0400),   # Greek
              (0x0400, 0x0460),   # Cyrillic
              (0x2010, 0x2070),   # general punctuation
              (0x20A0, 0x20C0),   # currency
              (0x2100, 0x2200),   # letterlike, number forms, arrows
              (0x2200, 0x2300),   # math operators
              (0x2300, 0x2400),   # misc technical
              (0x2400, 0x2440),   # control pictures
              (0x25A0, 0x2600),   # geometric shapes
              (0x2600, 0x2700),   # misc symbols
              (0xFFFD, 0xFFFE)]
    return any(a <= cp < b for a, b in ranges)


def gen_5x7(src, out):
    gl, asc, desc = parse_bdf(fetch(src, "5x7.bdf"))
    w, h = 5, 7
    dense = {cp: place(gl.get(cp), w, h, asc) for cp in range(0x20, 0x100) if cp in gl}
    ext = {cp: place(g, w, h, asc) for cp, g in gl.items()
           if want_ext(cp) or 0x2500 <= cp < 0x25A0}
    emit(os.path.join(out, "font_5x7.c"), "cz_font_5x7", "misc-fixed-5x7", w, h, asc, 0x20, 0xFF,
         dense, ext, "X11 misc-fixed 5x7: \"Public domain font.  Share and enjoy.\"")


def crop_6x9(g):
    """6x9 (ascent 7) -> 6x8 (ascent 6): drop the (normally empty) top row;
    glyphs that use it (accented capitals) get their two top rows merged."""
    cell = place(g, 6, 9, 7)
    if any(cell[0]):
        if not any(cell[1]):                 # e.g. diaeresis: drop the gap row
            return [cell[0]] + cell[2:]
        merged = [a | b for a, b in zip(cell[0], cell[1])]
        return [merged] + cell[2:]
    return cell[1:]


def from_art(rows, w, h):
    g = empty(w, h)
    for y, r in enumerate(rows):
        for x, ch in enumerate(r):
            if ch == "#":
                g[y][x] = 1
    return g


# hand drawn 6x8 replacements where the cropped 6x9 glyph does not read well
ART_6X8 = {
    0x2264: ["....#.", "..##..", "##....", "..##..", "....#.", "......", "#####."],   # <=
    0x2265: ["#.....", ".##...", "...##.", ".##...", "#.....", "......", "#####."],   # >=
}


def gen_6x8(src, out):
    gl, asc, desc = parse_bdf(fetch(src, "6x9.bdf"))
    w, h = 6, 8
    dense = {cp: crop_6x9(gl[cp]) for cp in range(0x20, 0x100) if cp in gl}
    ext = {cp: crop_6x9(g) for cp, g in gl.items() if want_ext(cp)}
    for cp in range(0x2500, 0x2580):
        ext[cp] = box_glyph(cp, w, h)
    for cp in range(0x2580, 0x25A0):
        ext[cp] = block_glyph(cp, w, h)
    for cp in range(0x2800, 0x2900):
        ext[cp] = braille_glyph(cp, w, h)
    for cp in range(0x23BA, 0x23BE):
        ext[cp] = scanline_glyph(cp, w, h)
    for cp, art in ART_6X8.items():
        ext[cp] = from_art(art, w, h)
    # half-width katakana (U+FF61-FF9F): Misaki's 4x8 glyphs, one column in
    mgl, masc = misaki_glyphs(src)
    for cp in range(0xFF61, 0xFFA0):
        if cp in mgl:
            g = mgl[cp]
            ext[cp] = place((g[0], g[1], g[2] + 1, g[3], g[4]), w, h, masc)
    emit(os.path.join(out, "font_6x8.c"), "cz_font_6x8", "misc-fixed-6x8", w, h, 6, 0x20, 0xFF,
         dense, ext, "X11 misc-fixed 6x9 (cropped to 6x8): \"Public domain font.  Share and enjoy.\"; "
         "box drawing, block elements, braille and scan lines are generated; half-width katakana "
         "from Misaki Gothic (see gui/gfx/fonts/LICENSE-misaki.txt)", fallback="cz_font_misaki8")


def gen_8x16(src, out):
    """The UI font: ProggyClean, a 7x13 font (ascent 10), in a 7x16 cell with
    the baseline on row 11, so its 8-row capitals are centred where Spleen's
    10-row ones were (rows 3-10 vs 2-11) and the layouts keep their look.
    The ProggyClean file is labelled ISO 8859-1 but carries the Windows-1252
    punctuation in 0x80-0x9F: those go to their Unicode code points."""
    gl, pasc, _, xlfd = parse_pcf(fetch(src, "ProggyClean.pcf.gz"))
    if not xlfd.lower().endswith("iso8859-1"):
        sys.exit(f"ProggyClean: unexpected charset in {xlfd!r}")
    w, h, base = 7, 16, 11
    blank = lambda g: not any(any(r) for r in g[4])
    dense = {cp: place(gl[cp], w, h, base) for cp in range(0x20, 0x100)
             if cp in gl and not 0x7F <= cp < 0xA0}
    ext = {}
    for code in range(0x80, 0xA0):
        try:
            cp = ord(bytes([code]).decode("cp1252"))
        except UnicodeDecodeError:
            continue
        if code in gl and not blank(gl[code]):
            ext[cp] = place(gl[code], w, h, base)
    # Long vowels (romanised Japanese: Tōkyō): ProggyClean has none, so build
    # them its way: the acute letter (Á á ...; capitals already lowered a row
    # for the accent) with the accent replaced by a macron.
    for v in "AEIOUaeiou":
        cell = [r[:] for r in dense[ord(unicodedata.normalize("NFC", v + "\u0301"))]]
        top = 3 if v.isupper() else 4               # accent rows: 0..top
        for r in range(top + 1):
            cell[r] = [0] * w
        ink = [x for r in range(top + 1, h) for x in range(w) if cell[r][x]]
        x0, x1 = min(ink), max(ink)
        if x1 - x0 >= 4:
            x0, x1 = x0 + 1, x1 - 1
        elif x1 - x0 < 2:                           # i: 3 px, centred on the stem
            c = max(set(ink), key=ink.count)
            x0, x1 = c - 1, c + 1
        for x in range(x0, x1 + 1):
            cell[top - 1][x] = 1
        ext[ord(unicodedata.normalize("NFC", v + "\u0304"))] = cell
    emit(os.path.join(out, "font_8x16.c"), "cz_font_8x16", "proggyclean-7x16", w, h, base, 0x20, 0xFF,
         dense, ext, "ProggyClean, Copyright (c) 2004, 2005 Tristan Grimmer, MIT "
         "(see gui/gfx/fonts/LICENSE-proggy.txt)", fallback="cz_font_spleen16")
    # everything else from Spleen 8x16, drawn on the same baseline
    gl, asc, desc = parse_bdf(fetch(src, "spleen-8x16.bdf"))
    sw = 8
    more = {cp: place(g, sw, h, asc) for cp, g in gl.items()
            if 0x100 <= cp < 0x10000 and cp not in ext and not (0xE000 <= cp < 0xF900)}
    emit(os.path.join(out, "font_spleen16.c"), "cz_font_spleen16", "spleen-8x16", sw, h, asc, 1, 0,
         {}, more, "Spleen 8x16, Copyright (c) 2018-2026, Frederic Cambus, BSD-2-Clause "
         "(see gui/gfx/fonts/LICENSE-spleen.txt); glyphs beyond Latin-1, the fallback of "
         "cz_font_8x16", fallback="cz_font_ja12")


def is_jis_level1(cp):
    try:
        b = chr(cp).encode("euc_jp")
    except UnicodeEncodeError:
        return False
    return len(b) == 2 and 0xB0 <= b[0] <= 0xCF


def gen_ja12(src, out):
    gl, asc, desc = parse_bdf(fetch(src, "12x13ja.bdf"))
    w, h = 12, 13
    sel = {}
    for cp, g in gl.items():
        if (0x3000 <= cp < 0x3100          # CJK symbols, hiragana, katakana
                or 0xFF01 <= cp <= 0xFF5E   # fullwidth ASCII
                or 0xFFE0 <= cp <= 0xFFE6   # fullwidth signs
                or (0x4E00 <= cp < 0xA000 and is_jis_level1(cp))
                or cp in (0x3005, 0x30FC)):
            cell = place(g, w, h, asc)
            if any(any(r) for r in cell):
                sel[cp] = cell
    emit(os.path.join(out, "font_ja12.c"), "cz_font_ja12", "misc-fixed-12x13ja", w, h, asc, 1, 0,
         {}, sel, "X11 misc-fixed 12x13ja (JIS X 0208 glyphs by T. Maebashi, ISO 10646 by M. Kuhn): "
         "\"Public domain font.  Share and enjoy.\"; subset: kana, CJK symbols, fullwidth forms, "
         "JIS level-1 kanji")


def misaki_glyphs(src):
    """Misaki Gothic's BDF glyphs (from the pinned archive) and its ascent."""
    z = fetch(src, "misaki_bdf_2021-05-05.zip")
    bdf = os.path.join(src, "misaki_gothic.bdf")
    with zipfile.ZipFile(z) as zf:
        data = zf.read("misaki_gothic.bdf")
    with open(bdf, "wb") as f:
        f.write(data)
    gl, asc, desc = parse_bdf(bdf)
    return gl, asc


def gen_misaki8(src, out):
    """Misaki Gothic: an 8x8 Japanese font.  Only the full-width glyphs (East
    Asian Width W/F): they fill two 6x8 terminal cells.  The baseline is set to
    the 6x8 font's (6) so the glyph rows land on the cell rows unshifted."""
    gl, asc = misaki_glyphs(src)
    w, h = 8, 8
    sel = {}
    for cp, g in gl.items():
        if cp < 0x2E80 or cp >= 0x10000 or unicodedata.east_asian_width(chr(cp)) not in ("W", "F"):
            continue
        cell = place(g, w, h, asc)
        if any(any(r) for r in cell) or cp == 0x3000:      # (the ideographic space is blank)
            sel[cp] = cell
    emit(os.path.join(out, "font_misaki8.c"), "cz_font_misaki8", "misaki-gothic-8x8", w, h, 6, 1, 0,
         {}, sel, "Misaki Gothic 8x8, Num Kadoma (littlelimit.net): \"Unlimited permission is granted "
         "to use, copy, and distribute it, with or without modification, either commercially and "
         "noncommercially\" (see gui/gfx/fonts/LICENSE-misaki.txt); the full-width glyphs, the "
         "fallback of cz_font_6x8")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--src", default=os.path.join(ROOT, "build", "fontsrc"))
    ap.add_argument("--out", default=os.path.join(ROOT, "gui", "gfx", "fonts"))
    ap.add_argument("--preview", help="write a PNG preview of the procedural 6x8 glyphs")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    gen_5x7(a.src, a.out)
    gen_6x8(a.src, a.out)
    gen_8x16(a.src, a.out)
    gen_ja12(a.src, a.out)
    gen_misaki8(a.src, a.out)


if __name__ == "__main__":
    main()
