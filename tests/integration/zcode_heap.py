"""Check Rust allocator counters in a ZCODE_HEAP_PROFILE zcode_large.py log."""
import argparse
from pathlib import Path
import re
from statistics import median

parser = argparse.ArgumentParser()
parser.add_argument("log", type=Path)
parser.add_argument("--baseline", type=Path)
args = parser.parse_args()


def measurements(path):
    text = path.read_text(errors="replace")
    if "verified 1 MiB edit/save/reopen and oversized file protection" not in text:
        raise SystemExit(f"{path}: incomplete large document test")
    results = {}
    for label, count in (("cold", 3), ("redraw32", 3), ("open", 2), ("write", 2)):
        rows = re.findall(rf"zcode: heap {label} alloc=(\d+) free=(\d+) peak_delta=(\d+) "
                          r"live_delta=(-?\d+) us=(\d+)", text)
        # The third open rejects an oversized file before decoding.
        if len(rows) != (3 if label == "open" else count):
            raise SystemExit(f"{path}: missing or unexpected {label} samples")
        results[label] = [tuple(map(int, row)) for row in rows[:count]]
    print(f"{path.name}  max alloc/free  max peak bytes  median us")
    for label, samples in results.items():
        a, f, peak, _, us = zip(*samples)
        print(f"{label:10} {max(a):6}/{max(f):<6} {max(peak):16} {median(us):12.1f}")
    return results


if args.baseline:
    measurements(args.baseline)
current = measurements(args.log)
for alloc, free, peak, live, _ in current["redraw32"]:
    if any((alloc, free, peak, live)):
        raise SystemExit("warm redraws allocated or freed Rust memory")
for label in ("open", "write"):
    for _, _, peak, live, _ in current[label]:
        if peak - live > 64 * 1024 or (label == "write" and live != 0):
            raise SystemExit(f"{label}: excessive transient memory or retained write buffer")
