#!/usr/bin/env python3
"""Build the page renderer of the Web app (lib/web), a static library written in Blood.

  python3 tools/web_engine.py build            for the kernel -> build/web-engine/czweb.a
  python3 tools/build.py ... --web build/web-engine/czweb.a
  python3 tools/web_engine.py test             for this PC, and run tests/host/web on it

Linux x86-64 only (WSL works), with clang 18 or later, git and an aarch64 objcopy (CROSS, as for
tools/build.py).  About 2 GB of RAM and 15 s.

This is the one place where a downloaded program runs on the host (AGENTS.md rule 4): the Blood
compiler, a release with a pinned SHA-256.  The packages it compiles are those of blood-browser at a
pinned commit (git checks the contents against it) plus lib/web/blood.  Nothing of blood-browser runs
on the host, except the renderer itself in `test`.  Everything lands in tools/cache/web-engine
(--cache DIR: elsewhere, e.g. on WSL's own disk, which is much faster).
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tarfile
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BLOOD = "0.0.21"                       # the version blood-browser asks for
BLOOD_URL = f"https://github.com/anomalyco/blood/releases/download/v{BLOOD}/blood-{BLOOD}-linux-x86_64.tar.gz"
BLOOD_SHA256 = "d04da5052614a835d88a8b8f8e6a49d1a0351bdb8d20b0428f71d397247ab53c"
BROWSER_URL = "https://github.com/context-dot-dev/blood-browser"
BROWSER_COMMIT = "5be02c6983c6550d00ddf0f5f15f11f7e05e67ec"
# The library's heap goes through lib/web/posix.c: a limit, accounting, and a chance for other threads.
HEAP = ["malloc", "calloc", "realloc", "free", "posix_memalign"]


def run(cmd, **kw):
    r = subprocess.run(cmd, **kw)
    if r.returncode:
        sys.exit(f"failed ({r.returncode}): {' '.join(cmd)}")


def compiler(cache):
    dest = os.path.join(cache, f"blood-{BLOOD}")
    if os.path.exists(os.path.join(dest, "blood")):
        return dest
    tgz = os.path.join(cache, os.path.basename(BLOOD_URL))
    if not os.path.exists(tgz):
        print(f"downloading {BLOOD_URL}")
        with urllib.request.urlopen(BLOOD_URL, timeout=120) as r, open(tgz + ".part", "wb") as f:
            shutil.copyfileobj(r, f)
        os.replace(tgz + ".part", tgz)
    h = hashlib.sha256()
    with open(tgz, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    if h.hexdigest() != BLOOD_SHA256:
        os.remove(tgz)
        sys.exit(f"SHA-256 mismatch of {os.path.basename(tgz)}: got {h.hexdigest()}")
    tmp = dest + ".part"
    shutil.rmtree(tmp, ignore_errors=True)
    with tarfile.open(tgz) as t:
        t.extractall(tmp, filter="data")
    top = os.listdir(tmp)
    if "blood" not in top and len(top) == 1:
        tmp = os.path.join(tmp, top[0])
    os.replace(tmp, dest)
    return dest


def browser(cache):
    """The sources, exactly as in the pinned commit."""
    src = os.path.join(cache, "blood-browser")
    git = ["git", "-c", "core.hooksPath=/dev/null", "-c", "core.autocrlf=false", "-C", src]
    if not os.path.isdir(os.path.join(src, ".git")):
        os.makedirs(src, exist_ok=True)
        run(git + ["init", "-q"])
    have = subprocess.run(git + ["cat-file", "-e", BROWSER_COMMIT + "^{commit}"], stderr=subprocess.DEVNULL)
    if have.returncode:
        run(git + ["fetch", "-q", "--depth", "1", BROWSER_URL, BROWSER_COMMIT])
    run(git + ["checkout", "-q", "--force", BROWSER_COMMIT])
    run(git + ["clean", "-qfdx", "pkg"])
    shutil.copytree(os.path.join(ROOT, "lib", "web", "blood"), os.path.join(src, "pkg", "czweb"))
    # Not its built-in font (SIL OFL): lib/web/font.c makes one of the kernel's.
    with open(os.path.join(src, "pkg", "fonts", "fallback_data.blood"), "w") as f:
        f.write('namespace fonts\n\npriv const LAST_RESORT: [u8; 1] = b"\\x00"\n')
    return src


def build(cache, target, out):
    tc, src = compiler(cache), browser(cache)
    clang = next((c for c in ("clang-18", "clang-19", "clang-20", "clang") if shutil.which(c)), None)
    if not clang:
        sys.exit("clang not found (18 or later)")
    home = os.path.join(cache, "home")
    os.makedirs(home, exist_ok=True)
    env = {"HOME": home, "PATH": f"{tc}:/usr/local/bin:/usr/bin:/bin", "BLOOD_CC": shutil.which(clang)}
    if target.startswith("aarch64"):
        env["BLOOD_CPU"] = "generic"       # Cortex-A53: nothing beyond Armv8.0
    os.makedirs(os.path.dirname(out), exist_ok=True)
    run([os.path.join(tc, "blood"), "pkg", "fetch"], cwd=src, env=env)       # checks package.lock
    run([os.path.join(tc, "blood"), "build", "czweb", "--emit", "staticlib", "--release", "--target", target,
         "--emit-header", out[:-2] + "_lib.h", "-o", out], cwd=src, env=env)
    return clang


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=["build", "test"])
    ap.add_argument("--cache", default=os.path.join(ROOT, "tools", "cache", "web-engine"))
    ap.add_argument("-o", "--out", default=os.path.join(ROOT, "build", "web-engine"), help="output directory")
    a = ap.parse_args()
    if sys.platform != "linux" or os.uname().machine != "x86_64":
        sys.exit("needs Linux on x86-64 (on Windows: WSL)")
    cache, out = os.path.abspath(a.cache), os.path.abspath(a.out)
    os.makedirs(cache, exist_ok=True)
    if a.cmd == "build":
        lib = os.path.join(out, "czweb.a")
        build(cache, "aarch64-unknown-linux-musl", lib)
        objcopy = os.environ.get("CROSS", "aarch64-elf-") + "objcopy"
        run([objcopy] + [x for s in HEAP for x in ("--redefine-sym", f"{s}=cz_web_{s}")] + [lib])
        print(f"OK {lib} ({os.path.getsize(lib) >> 20} MiB); link it with tools/build.py --web {os.path.relpath(lib)}")
        return
    d = os.path.join(out, "host")
    os.makedirs(d, exist_ok=True)
    clang = next((c for c in ("clang-18", "clang-19", "clang-20", "clang") if shutil.which(c)), "clang")
    exe = os.path.join(d, "cookies_test")           # needs nothing of Blood, so it goes first
    run([clang, "-std=gnu11", "-g", "-O1", "-Wall", "-Wextra", "-Werror", "-DCZ_WEB", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
         "-I", os.path.join(ROOT, "include"), os.path.join(ROOT, "tests", "host", "web", "cookies_test.c"), os.path.join(ROOT, "lib", "web", "cookies.c"), "-o", exe])
    run([exe])
    lib = os.path.join(d, "czweb.a")
    clang = build(cache, "x86_64-unknown-linux-gnu", lib)
    here = os.path.join(ROOT, "tests", "host", "web")
    exe = os.path.join(d, "session_test")
    objs = []
    fonts = [f"gui/gfx/fonts/font_{n}.c" for n in ("6x8", "8x16", "misaki8", "spleen16", "ja12")]
    for c in ["lib/web/font.c", "gui/gfx/text.c", "lib/libc/utf8.c"] + fonts:
        objs.append(os.path.join(d, os.path.basename(c)[:-2] + ".o"))
        run([clang, "-std=gnu11", "-g", "-O1", "-Wall", "-ffunction-sections", "-fsanitize=undefined",
             "-fsanitize-trap=undefined", "-I", os.path.join(ROOT, "include"), "-c", os.path.join(ROOT, c), "-o", objs[-1]])
    # Of text.c only the search for a glyph is used; the rest would need the drawing code.
    run([clang, "-g", "-O1", "-Wall", "-Werror", "-I", d, os.path.join(here, "session_test.c")] + objs +
        [lib, "-Wl,--gc-sections", "-lm", "-lpthread", "-ldl", "-o", exe])
    run([exe, os.path.join(here, "site"), os.path.join(d, "")])


if __name__ == "__main__":
    main()
