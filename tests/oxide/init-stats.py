"""Compare matched batches of init.mjs. Pass icount and normal logs separately."""
from pathlib import Path
from statistics import median
import re
import sys

rows = []
for path in sys.argv[1:]:
    log = Path(path).read_text(errors="replace")
    assert "init-ok" in log
    samples = re.findall(r"^INITBENCH ([FGH]) (.+)$", log, re.M)
    assert "".join(v for v, _ in samples) == "FHGGHFGFHHFGHGFFGH"
    assert log.count(" live=0") == len(samples)
    rows.extend((v, list(map(float, values.split()))) for v, values in samples)
assert rows
for i, label in enumerate(["ping", "edit", "method", "mixed", "resident", "peak"]):
    before, fields, after = ([values[i] for v, values in rows if v == flag] for flag in "FGH")
    x, y, z = map(median, (before, fields, after))
    print(f"{label:10} {x:.3f} -> {y:.3f} -> {z:.3f}  {(z/x-1)*100:+.3f}%  "
          f"lower in {sum(b<a for a,b in zip(before,after))}/{len(before)} pairs")
