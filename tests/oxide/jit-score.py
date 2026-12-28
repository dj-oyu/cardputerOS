"""Compare init.mjs --score batches. Never mix icount and wall-clock logs."""
import math
import re
import sys
from pathlib import Path
from statistics import geometric_mean, median


def samples(paths):
    rows = []
    for path in paths:
        log = Path(path).read_text(errors="replace")
        entries = re.findall(r"^INITBENCH F (.+)$", log, re.M)
        code = re.findall(r"^oxide JIT built=.*? bytes=(\d+) ", log, re.M)
        if ("init-ok" not in log or len(entries) != 3 or len(code) != 3
                or log.count(" live=0") != 3 or log.count("INITBENCH ") != 3):
            raise ValueError(f"{path}: expected three complete full-hint runs")
        for data, size in zip(entries, code):
            row = [*map(float, data.split()), int(size)]
            if len(row) != 7 or not all(math.isfinite(v) and v > 0 for v in row):
                raise ValueError(f"{path}: invalid sample")
            rows.append(row)
    return list(map(median, zip(*rows)))


args = sys.argv[1:]
if not args or len(args) % 2:
    sys.exit("usage: jit-score.py before1 after1 [before2 after2 ...]")
before, after = samples(args[::2]), samples(args[1::2])
for key, a, b in zip("ping edit method mixed resident_B peak_B jit_B".split(), before, after):
    print(f"{key:10} {a:.4f} -> {b:.4f}  {(b/a-1)*100:+.2f}%")
# Keep the mixed workload separate to avoid double-counting the three routes.
print("score (baseline 100): %.2f" % (100 * geometric_mean(a/b for a, b in zip(before[:3], after[:3]))))
