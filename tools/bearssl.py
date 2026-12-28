#!/usr/bin/env python3
"""Vendor BearSSL (third_party/bearssl): the TLS library of net/tls.

  python3 tools/bearssl.py update     download the pinned snapshot (SHA-256
                                      checked) into tools/cache/bearssl/ and copy
                                      the subset into third_party/bearssl/
  python3 tools/bearssl.py check      verify third_party/bearssl against the
                                      pinned snapshot (no changes)

BearSSL (https://bearssl.org, MIT licence, Thomas Pornin) is a small TLS 1.0-1.2
implementation without dynamic allocation, written for constrained systems:
constant-time code, X.509 path validation, RSA, ECDSA, ECDHE, AES-GCM,
ChaCha20-Poly1305.  Why not Mbed TLS: it is Apache-2.0, which AGENTS.md rule 3
does not allow.

The pin is a commit of the master branch, not the 0.6 release (2018): master
has fixes for the RSA-PSS verification, two P-256 carry bugs, a private key
decoding overflow and the handling of invalid incoming records (2026-04).
The tarball is gitweb's snapshot of that commit (byte-identical between
downloads; checked twice when pinned).

Only data is read from the tarball: nothing from it is executed or
configured (no Makefile, no T0 compiler: the generated .c files of the T0
code are part of the tree).  Our configuration is net/tls/port/ (config
macros on the compiler command line: net/tls/module.json).

Subset: inc/*.h, src/**/*.c and *.h, LICENSE.txt, README.txt.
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
COMMIT = "7bea48e5e850ab4cafbe68d3765cdaba13a86d6f"   # master, 2026-04-06
URL = f"https://www.bearssl.org/gitweb/?p=BearSSL;a=snapshot;h={COMMIT};sf=tgz"
SHA256 = "ed397832b1613582737d9c1ce01c1af74ad6a9e9c52a341e24433987cda0f372"   # pinned 2026-12-22
CACHE = os.path.join(ROOT, "tools", "cache", "bearssl", f"bearssl-{COMMIT[:12]}.tar.gz")
DEST = os.path.join(ROOT, "third_party", "bearssl")
PIN = os.path.join(DEST, "CARDPUTER.json")
PREFIX = f"BearSSL-{COMMIT[:7]}/"
FILES = ["LICENSE.txt", "README.txt"]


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
    if rel.startswith("inc/") and rel.endswith(".h") and rel.count("/") == 1:
        return rel
    if rel.startswith("src/") and rel.endswith((".c", ".h")):
        return rel
    return None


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
    pin = {"upstream": "https://www.bearssl.org/gitweb/?p=BearSSL", "commit": COMMIT, "archive": URL,
           "archive_sha256": SHA256, "tree_sha256": tree_hash(files), "files": len(files)}
    with open(PIN, "w") as f:
        json.dump(pin, f, indent=2)
        f.write("\n")
    print(f"third_party/bearssl: {len(files)} files from {COMMIT[:12]}")


def cmd_check(_):
    want = members(fetch())
    have = current()
    bad = sorted(set(want) ^ set(have)) + sorted(k for k in want if k in have and want[k] != have[k])
    for k in bad:
        print(f"differs: {k}")
    if bad:
        sys.exit(1)
    print(f"third_party/bearssl matches {COMMIT[:12]} ({len(want)} files)")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("update").set_defaults(fn=cmd_update)
    sub.add_parser("check").set_defaults(fn=cmd_check)
    a = ap.parse_args()
    a.fn(a)


if __name__ == "__main__":
    main()
