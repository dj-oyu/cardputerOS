#!/usr/bin/env python3
"""Vendor the FreeType subset that gui/font builds (third_party/freetype).

  python3 tools/freetype.py update     download the pinned release (SHA-256
                                       checked) into tools/cache/freetype/ and
                                       copy the subset into third_party/freetype/
  python3 tools/freetype.py check      verify third_party/freetype against the
                                       pinned tarball (no changes)

Only data is read from the tarball: nothing from it is executed or
configured (no Makefile, no configure, no CMake).  The build options live in
gui/font/port/cz_ftoption.h and cz_ftmodule.h (TrueType + CFF, smooth
rasteriser, no zlib/bzip2/png/brotli/harfbuzz).

Subset: include/, the base layer, sfnt, truetype, cff, psaux, pshinter,
psnames and smooth, plus LICENSE.TXT and docs/FTL.TXT (the FreeType
Licence, BSD style: the project may use it, AGENTS.md rule 3).
"""
import argparse
import hashlib
import json
import os
import shutil
import sys
import tarfile
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VERSION = "2.13.3"
URL = f"https://download.savannah.gnu.org/releases/freetype/freetype-{VERSION}.tar.xz"
# Pinned 2026-12-21.  The listed source directories were also compared file by
# file with the GitHub tag archive (freetype/freetype VER-2-13-3): identical.
SHA256 = "0550350666d427c74daeb85d5ac7bb353acba5f76956395995311a9c6f063289"
CACHE = os.path.join(ROOT, "tools", "cache", "freetype", f"freetype-{VERSION}.tar.xz")
DEST = os.path.join(ROOT, "third_party", "freetype")
PREFIX = f"freetype-{VERSION}/"
SRC_DIRS = ["base", "sfnt", "truetype", "cff", "psaux", "pshinter", "psnames", "smooth"]
FILES = ["LICENSE.TXT", "docs/FTL.TXT", "README", "include/ft2build.h"]


def fetch():
    if os.path.exists(CACHE) and sha(CACHE) == SHA256:
        return CACHE
    os.makedirs(os.path.dirname(CACHE), exist_ok=True)
    tmp = CACHE + ".part"
    print(f"downloading {URL}")
    with urllib.request.urlopen(URL, timeout=120) as r, open(tmp, "wb") as f:
        shutil.copyfileobj(r, f)
    got = sha(tmp)
    if got != SHA256:
        os.remove(tmp)
        sys.exit(f"SHA-256 mismatch: got {got}, want {SHA256}")
    os.replace(tmp, CACHE)
    return CACHE


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def wanted(name):
    """repo-relative destination for a tarball member, or None"""
    if not name.startswith(PREFIX):
        return None
    rel = name[len(PREFIX):]
    if rel in FILES:
        return rel
    if rel.startswith("include/freetype/") and rel.endswith(".h"):
        return rel
    parts = rel.split("/")
    if len(parts) == 3 and parts[0] == "src" and parts[1] in SRC_DIRS and parts[2].endswith((".c", ".h")):
        return rel
    return None


def members(path):
    """(rel, bytes) of the subset, read as data"""
    out = {}
    with tarfile.open(path, "r:xz") as t:
        for m in t.getmembers():
            if not m.isfile():
                continue
            rel = wanted(m.name)
            if rel is None or ".." in rel.split("/"):
                continue
            out[rel] = t.extractfile(m).read()
    return out


def update():
    files = members(fetch())
    if os.path.isdir(DEST):
        for d in ("include", "src", "docs"):
            shutil.rmtree(os.path.join(DEST, d), ignore_errors=True)
    for rel, data in sorted(files.items()):
        p = os.path.join(DEST, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)
    pin = {"version": VERSION, "url": URL, "sha256": SHA256, "src": SRC_DIRS, "files": len(files)}
    with open(os.path.join(DEST, "CARDPUTER.json"), "w") as f:
        json.dump(pin, f, indent=2)
        f.write("\n")
    print(f"third_party/freetype: {len(files)} files of FreeType {VERSION}")


def check():
    files = members(fetch())
    bad = 0
    for rel, data in sorted(files.items()):
        p = os.path.join(DEST, rel)
        if not os.path.exists(p) or open(p, "rb").read() != data:
            print(f"differs: {rel}")
            bad += 1
    print(f"{len(files)} files, {bad} differ")
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=["update", "check"])
    a = ap.parse_args()
    if a.cmd == "update":
        update()
        return 0
    return check()


if __name__ == "__main__":
    sys.exit(main())
