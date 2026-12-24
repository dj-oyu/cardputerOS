#!/usr/bin/env python3
"""Build user apps: programs on the SD card that are not part of the kernel.

  python3 tools/buildapp.py -B build/me examples/hello     # -> build/me/apps/hello.app
  python3 tools/buildapp.py -B build/me ~/src/myapp        # any directory with an app.json
  python3 tools/buildapp.py -B build/me                    # every app in userapps/
  python3 tools/buildapp.py --list -B build/me             # the symbols an app may use

-B is a kernel build (tools/build.py): the app is checked against the symbols
that kernel offers.  Installing: tools/czterm.py install FILE.app, or copy the
file into /apps on the SD card.

app.json (all keys optional):
  { "version": "1.0",
    "sources": ["../../third_party/x/x.c"],   besides the directory's own .c / .cpp / .S
    "include": ["../../third_party/x"],       relative to the app's directory
    "cflags":  ["-DFOO=1"],                   C and C++
    "cxxflags": ["-Wno-x"] }                  C++ only
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import appsdk  # noqa: E402


def build_all(dirs, bdir, jobs, outdir=None):
    """Build the apps; prints one line each.  Returns the number of failures."""
    failed = 0
    for d in dirs:
        try:
            path, _, out = appsdk.build_app(d, bdir, jobs, outdir)
            sys.stdout.write(out)
            print(f"OK {path} ({os.path.getsize(path)} bytes)")
        except appsdk.AppError as e:
            failed += 1
            print(f"\n==== APP FAILED: {d} ====\n{e}")
    return failed


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("dirs", nargs="*", help="app directories (default: all of userapps/)")
    ap.add_argument("-B", "--build-dir", default=os.environ.get("CZ_BUILD", "build/default"))
    ap.add_argument("-o", "--out", help="output directory (default <build-dir>/apps, which mkimage.py puts on the card)")
    ap.add_argument("-j", "--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--list", action="store_true", help="print the kernel symbols an app may use")
    a = ap.parse_args()
    dirs, bdir = [os.path.abspath(d) for d in a.dirs], os.path.abspath(a.build_dir)
    out = os.path.abspath(a.out) if a.out else None
    os.chdir(appsdk.ROOT)
    bdir = os.path.relpath(bdir, appsdk.ROOT)
    if a.list:
        with open(os.path.join(bdir, "app_exports.txt")) as f:
            sys.stdout.write(f.read())
        return 0
    return 1 if build_all(dirs or appsdk.user_apps(), bdir, a.jobs, out) else 0


if __name__ == "__main__":
    sys.exit(main())
