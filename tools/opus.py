#!/usr/bin/env python3
"""Vendor libopus (third_party/opus): the Opus decoder of lib/codecs.

  python3 tools/opus.py update     download the pinned release (SHA-256
                                   checked) into tools/cache/opus/ and copy the
                                   subset into third_party/opus/
  python3 tools/opus.py check      verify third_party/opus against the pinned
                                   release (no changes)

libopus (https://opus-codec.org, BSD 3-clause licence, Xiph.Org, Skype,
Microsoft, Broadcom and the other authors in AUTHORS) is the reference
implementation of the Opus codec (RFC 6716).  Only the decoder is compiled
(lib/opus/module.json): SILK in fixed point, CELT in floating point, no DNN
(deep PLC, DRED, OSCE) and no encoder.  The patent licences of the Opus
contributors are listed at https://opus-codec.org/license/ (royalty free).

The pin is the 1.5.2 release tarball; its SHA-256 matches the one published
in the release notes and in xiph's SHA256SUMS.txt.

Only data is read from the tarball: nothing from it is executed or
configured (no configure, no Makefile, no CMake).  Our configuration is the
macros on the compiler command line (lib/opus/module.json), so there is no
config.h.

Subset: include/*.h, celt/*.c *.h, silk/*.c *.h (not the float/, fixed/, x86/,
arm/ or mips/ optimisations: the decoder uses the generic C), src/*.c *.h,
COPYING, AUTHORS, README.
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
VERSION = "1.5.2"
URL = f"https://downloads.xiph.org/releases/opus/opus-{VERSION}.tar.gz"
SHA256 = "65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1"   # release notes, pinned 2026-12-22
CACHE = os.path.join(ROOT, "tools", "cache", "opus", f"opus-{VERSION}.tar.gz")
DEST = os.path.join(ROOT, "third_party", "opus")
PIN = os.path.join(DEST, "CARDPUTER.json")
PREFIX = f"opus-{VERSION}/"
FILES = ["COPYING", "AUTHORS", "README"]
DIRS = ["include", "celt", "silk", "src"]
SKIP = {"celt/opus_custom_demo.c", "src/opus_demo.c", "src/opus_compare.c", "src/repacketizer_demo.c"}


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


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


def wanted(name):
    """repo-relative destination for a tarball member, or None"""
    if not name.startswith(PREFIX):
        return None
    rel = name[len(PREFIX):]
    if rel in FILES:
        return rel
    if rel in SKIP or rel.count("/") != 1 or not rel.endswith((".c", ".h")):
        return None
    return rel if rel.split("/")[0] in DIRS else None


def members(path):
    out = {}
    with tarfile.open(path, "r:gz") as t:
        for m in t.getmembers():
            if not m.isfile():
                continue
            rel = wanted(m.name)
            if rel is None:
                continue
            if ".." in rel.split("/") or rel.startswith("/"):
                sys.exit(f"bad path in the tarball: {m.name}")
            out[rel] = t.extractfile(m).read()
    return out


def current():
    out = {}
    for d, _, files in os.walk(DEST):
        for f in files:
            p = os.path.join(d, f)
            rel = os.path.relpath(p, DEST)
            if rel == "CARDPUTER.json":
                continue
            with open(p, "rb") as fh:
                out[rel] = fh.read()
    return out


def tree_hash(files):
    h = hashlib.sha256()
    for rel in sorted(files):
        h.update(rel.encode() + b"\0" + hashlib.sha256(files[rel]).digest())
    return h.hexdigest()


def cmd_update(_):
    files = members(fetch())
    if os.path.isdir(DEST):
        shutil.rmtree(DEST)
    for rel, data in files.items():
        p = os.path.join(DEST, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)
    pin = {"upstream": "https://opus-codec.org", "version": VERSION, "archive": URL,
           "archive_sha256": SHA256, "tree_sha256": tree_hash(files), "files": len(files)}
    with open(PIN, "w") as f:
        json.dump(pin, f, indent=2)
        f.write("\n")
    print(f"third_party/opus: {len(files)} files from opus-{VERSION}")


def cmd_check(_):
    want = members(fetch())
    have = current()
    bad = sorted(set(want) ^ set(have)) + sorted(k for k in want if k in have and want[k] != have[k])
    for k in bad:
        print(f"differs: {k}")
    if bad:
        sys.exit(1)
    print(f"third_party/opus matches opus-{VERSION} ({len(want)} files)")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("update").set_defaults(fn=cmd_update)
    sub.add_parser("check").set_defaults(fn=cmd_check)
    a = ap.parse_args()
    a.fn(a)


if __name__ == "__main__":
    main()
