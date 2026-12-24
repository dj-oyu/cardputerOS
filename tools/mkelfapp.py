#!/usr/bin/env python3
"""Build an ELF app for /sd/apps from C sources, against this tree (stdlib only).
Outside the tree, use the SDK instead (tools/mksdk.py, sdk/README.md).

The app is compiled with the kernel's headers and flags (tools/build.py), but
position independent (-fPIC) and linked as a shared object: the kernel's ELF
app loader (services/elf) binds it to libcz (lib/libcz), the library that apps
run with, when the app starts.  One of the sources declares the app with CZ_ELF_APP
(include/cz/elfapp.h; docs/modules/elf.md).

Usage:
  python3 tools/mkelfapp.py -o myapp.elf myapp.c [more.c ...]
  python3 tools/mkelfapp.py -B build/default -o myapp.elf myapp.c   # check the symbols it uses
                                                                  # against that kernel's exports
Options:
  -o FILE      output (default: <first source>.elf next to it)
  -B DIR       a kernel build directory: its exports.txt lists what the app may use
               (default build/default; the check is skipped when there is none)
  -I DIR       extra include directory (repeatable; apps/about for the appkit is always there)
  -D NAME[=V]  extra define (repeatable)
  --no-check   do not check the symbols against a kernel build

Then copy it to the card: czterm.py put FILE /sd/apps/FILE (USB console), scp,
the USB drive mode, or a card reader.  The launcher picks it up the next time
it shows (or `elf scan`).
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("sources", nargs="+")
    ap.add_argument("-o", "--output")
    ap.add_argument("-B", "--build-dir", default="build/default")
    ap.add_argument("-I", dest="include", action="append", default=[])
    ap.add_argument("-D", dest="define", action="append", default=[])
    ap.add_argument("--no-check", action="store_true")
    args = ap.parse_args()

    srcs = [os.path.abspath(s) for s in args.sources]
    for s in srcs:
        if not os.path.exists(s):
            sys.exit(f"mkelfapp: {s}: no such file")
    out = os.path.abspath(args.output or os.path.splitext(srcs[0])[0] + ".elf")
    name = os.path.splitext(os.path.basename(out))[0]
    bdir = os.path.join(build.ROOT, args.build_dir) if not os.path.isabs(args.build_dir) else args.build_dir
    exported = None
    exp = os.path.join(bdir, "exports.txt")
    if not args.no_check and os.path.exists(exp):
        with open(exp) as f:
            exported = {line.strip() for line in f if line.strip()}
    objdir = os.path.join(build.ROOT, "build", "mkelfapp", name)
    os.makedirs(objdir, exist_ok=True)

    incs = ["-I" + os.path.join(build.ROOT, "include"), "-I" + os.path.join(build.ROOT, "include", "libc"),
            "-I" + os.path.join(build.ROOT, "apps", "about"), "-isystem", build.gcc_include()]
    incs += ["-I" + os.path.abspath(d) for d in args.include]
    flags = build.APP_CFLAGS + incs + ["-D" + d for d in args.define]
    objs = []
    for s in srcs:
        obj = os.path.join(objdir, os.path.basename(s) + ".o")
        r = build.sh([build.CC] + flags + ["-c", s, "-o", obj])
        if r.stdout.strip():
            sys.stdout.write(r.stdout)
        if r.returncode != 0:
            sys.exit(f"mkelfapp: {os.path.basename(s)} does not compile")
        objs.append(obj)
    err = build.link_elfapp(objs, out, exported)
    if err:
        sys.exit("mkelfapp: " + err.rstrip())
    note = "" if exported is not None else " (symbols not checked: no kernel build with exports.txt)"
    print(f"OK {out} ({os.path.getsize(out)} bytes){note}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
