"""Summarize rotated six.mjs runs. Each log holds exactly six fresh VMs."""
from pathlib import Path
from statistics import median
import sys
import csv

routes = "ping edit num field method f i u".split()
columns = ["open_us", *routes, *("http_"+r for r in routes[:5]),
           "resident_B", "direct_peak_B", "final_B", "peak_B"]
groups = {k: [] for k in "ABCDEF"}
orders = []
for filename in sys.argv[1:]:
    s = Path(filename).read_text()
    lines = [row.split() for row in s.splitlines() if row.startswith("SIX ")]
    order = "".join(r[1] for r in lines)
    assert sorted(order) == sorted(groups) and "six-ok "+order in s
    orders.append(order)
    for _, variant, *data in lines:
        v = list(map(float, data))
        assert len(v) == 22 and v[14] == v[21] == 0 and v[15] == v[17]
        assert 0 < v[15] <= v[16] <= v[20] and 0 < v[19] <= v[20]
        groups[variant].append(v[:14]+v[15:17]+v[19:21])
assert orders and len(orders)%6 == 0
for position in zip(*orders):
    assert sorted(position) == sorted("ABCDEF"*(len(orders)//6))
out = csv.writer(sys.stdout, lineterminator="\n")
out.writerow(["variant","runs",*columns])
for key, rows in groups.items():
    out.writerow([key,len(rows),*map(median,zip(*rows))])
