#!/usr/bin/env python3
"""Where core 0 was: counts the samples of a kernel with -D CZ_SAMPLE (kernel/core/sample.c).

  python3 tools/sample.py build/<task>/kernel8.elf samples.txt [THREAD [REGEX=NAME ...]]

Without THREAD: samples per thread, and the functions of each.  Each REGEX=NAME puts the functions it matches under one name.
"""
import collections
import re
import sys

from symbolize import load_syms, lookup


def main():
    if len(sys.argv) < 3:
        print(__doc__.strip())
        return 2
    syms = load_syms(sys.argv[1])
    only = sys.argv[3] if len(sys.argv) > 3 else None
    names = [a.rsplit("=", 1) for a in sys.argv[4:]]
    count = collections.defaultdict(collections.Counter)
    with open(sys.argv[2]) as f:
        for line in f:
            pc, _lr, thread = line.rstrip("\n").split(" ", 2)
            fn = lookup(syms, int(pc, 16)).split("+0x")[0]
            count[thread][next((n for r, n in names if re.search(r, fn)), fn)] += 1
    for thread, fns in sorted(count.items(), key=lambda x: -x[1].total()):
        if only and thread != only:
            continue
        print(f"{thread}: {fns.total()}")
        for fn, n in fns.most_common(60 if only else 8):
            print(f"  {n:6} {100 * n / fns.total():5.1f} %  {fn}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
