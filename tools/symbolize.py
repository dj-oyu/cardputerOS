#!/usr/bin/env python3
"""Annotate kernel addresses (e.g. the `fn 0x...` and `last 0x...` columns of
`wakeups`) with function names from the kernel ELF of the same build.

  python3 tools/symbolize.py build/hwlogs/run2/kernel8.elf build/hwlogs/run2/hwcheck.txt
  python3 tools/symbolize.py build/default/kernel8.elf 0x118a70 0x121d60
"""
import bisect
import os
import re
import subprocess
import sys

NM = os.environ.get("NM", "aarch64-elf-nm")


def load_syms(elf):
    out = subprocess.run([NM, "-n", elf], capture_output=True, text=True, check=True).stdout
    addrs, names = [], []
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[1] in "tTwW":
            addrs.append(int(parts[0], 16))
            names.append(parts[2])
    return addrs, names


def lookup(syms, a):
    addrs, names = syms
    i = bisect.bisect_right(addrs, a) - 1
    if i < 0:
        return "?"
    off = a - addrs[i]
    return names[i] + (f"+0x{off:x}" if off else "")


def main():
    if len(sys.argv) < 3:
        print(__doc__.strip())
        return 2
    syms = load_syms(sys.argv[1])
    args = sys.argv[2:]
    if all(re.fullmatch(r"(0x)?[0-9a-fA-F]+", a) for a in args):
        for a in args:
            print(f"{a} {lookup(syms, int(a, 16))}")
        return 0
    pat = re.compile(r"\b(?:fn|last) (0x[0-9a-fA-F]+)")
    for path in args:
        with open(path, errors="replace") as f:
            for line in f:
                m = pat.search(line)
                if m:
                    line = line.rstrip("\n") + f"   <{lookup(syms, int(m.group(1), 16))}>\n"
                sys.stdout.write(line)
    return 0


if __name__ == "__main__":
    sys.exit(main())
