#!/usr/bin/env python3
"""Vendor stb_image.h (third_party/stb_image): the JPEG and PNG decoder of lib/image.

  python3 tools/stb_image.py update   download the pinned stb_image.h (SHA-256
                                      checked) into tools/cache/stb/, apply our
                                      patch and write third_party/stb_image/
  python3 tools/stb_image.py check    verify third_party/stb_image against the
                                      pin + patch (no changes)

stb_image (https://github.com/nothings/stb, Sean Barrett) is public domain or
MIT, the same licence as the stb_vorbis we already use.  Only JPEG, PNG, BMP and
GIF are compiled (lib/image/image.c sets the STBI_ONLY_* macros).

The patch (third_party/stb_image/PATCHES.md) only adds yield points: the
kernel's threads are cooperative and the decoder runs while music plays, so
every row loop calls STBI_YIELD() (defined by lib/image to give up the CPU
every few milliseconds; ((void)0) when not defined) and the deflate loop calls
it every 8192 symbols.  Nothing from the download is executed: the file is
read as text and patched with regular expressions, each of which must match
the expected number of times.
"""
import argparse
import hashlib
import os
import re
import sys
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
COMMIT = "21866938dc8288aec83f31bb02e655a0d3847cd7"          # nothings/stb master, stb_image v2.34
SHA256 = "dfc2aadda6295f67f677587773f25e5bf8c8ad427ed0db7c518525c91e72e020"
URL = f"https://raw.githubusercontent.com/nothings/stb/{COMMIT}/stb_image.h"
CACHE = os.path.join(ROOT, "tools", "cache", "stb", f"stb_image-{COMMIT[:7]}.h")
OUT = os.path.join(ROOT, "third_party", "stb_image")

HEADER = f"""// CardputerOS: stb_image.h from nothings/stb@{COMMIT[:12]} with yield points
// added by tools/stb_image.py (see PATCHES.md).  Do not edit: re-run the tool.
"""

YIELD_DEF = """
// CardputerOS patch: cooperative yield points (tools/stb_image.py)
#ifndef STBI_YIELD
#define STBI_YIELD() ((void)0)
#endif
static unsigned stbi__yield_count;
"""


def fetch():
    if not os.path.exists(CACHE):
        os.makedirs(os.path.dirname(CACHE), exist_ok=True)
        print(f"download {URL}")
        with urllib.request.urlopen(URL, timeout=60) as r:
            data = r.read()
        tmp = CACHE + ".part"
        with open(tmp, "wb") as f:
            f.write(data)
        os.replace(tmp, CACHE)
    data = open(CACHE, "rb").read()
    got = hashlib.sha256(data).hexdigest()
    if got != SHA256:
        sys.exit(f"stb_image.py: {CACHE}: SHA-256 {got}, expected {SHA256}")
    return data.decode("utf-8")


def sub(pattern, repl, s, count, what):
    out, n = re.subn(pattern, repl, s, flags=re.M)
    if n != count:
        sys.exit(f"stb_image.py: patch '{what}' matched {n} times, expected {count}")
    return out


def patch(src):
    s = src
    # 1. the macro, right after the implementation's own includes
    s = sub(r"^(#ifdef STB_IMAGE_IMPLEMENTATION\n)", r"\1" + YIELD_DEF.replace("\\", "\\\\"), s, 1,
            "STBI_YIELD definition")
    # 2. every row loop of the JPEG/PNG decoders and the format conversion
    s = sub(r"^([ \t]*for \(j=0; j < (?:h|z->img_mcu_y|z->s->img_y|y|\(int\) y); \+\+j\) \{)$",
            r"\1 STBI_YIELD();", s, 10, "row loops")
    # 3. the inflate symbol loop (a deflate block can be megabytes long)
    s = sub(r"^(static int stbi__parse_huffman_block\(stbi__zbuf \*a\)\n\{\n   char \*zout = a->zout;\n"
            r"   for\(;;\) \{)$",
            r"\1\n      if ((++stbi__yield_count & 8191) == 0) STBI_YIELD();", s, 1, "inflate loop")
    return HEADER + s


def licence(src):
    i = src.index("This software is available under 2 licenses")
    j = src.rindex("*/")
    return src[i:j].rstrip() + "\n"


PATCHES_MD = f"""# Changes to stb_image.h

stb_image.h is nothings/stb@{COMMIT[:12]} (stb_image v2.34) with these changes, made by
tools/stb_image.py (`update` writes them, `check` verifies them; do not edit the file by hand):

1. A `STBI_YIELD()` macro after `#ifdef STB_IMAGE_IMPLEMENTATION` (`((void)0)` unless the
   includer defines it; lib/image/image.c makes it give up the CPU every few milliseconds).
2. `STBI_YIELD();` at the start of the 10 row loops of the JPEG and PNG decoders and of the
   format conversion.
3. A call every 8192 symbols in the inflate loop (`stbi__parse_huffman_block`).

Why: the kernel's threads are cooperative and cover art is decoded while music plays.
"""


def outputs():
    src = fetch()
    return {"stb_image.h": patch(src), "LICENSE": licence(src), "PATCHES.md": PATCHES_MD}


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("cmd", choices=["update", "check"])
    a = ap.parse_args()
    files = outputs()
    if a.cmd == "update":
        os.makedirs(OUT, exist_ok=True)
        for name, text in files.items():
            with open(os.path.join(OUT, name), "w") as f:
                f.write(text)
        print(f"OK third_party/stb_image ({len(files)} files, stb@{COMMIT[:7]})")
        return
    bad = 0
    for name, text in files.items():
        p = os.path.join(OUT, name)
        if not os.path.exists(p) or open(p).read() != text:
            print(f"DIFFERS {p}")
            bad += 1
    if bad:
        sys.exit(1)
    print("OK third_party/stb_image matches the pin")


if __name__ == "__main__":
    main()
