"""Compare two v3d_stalls.py raw.csv files with matching replay order.

Pass a run directory containing analysis/raw.csv, or a raw.csv path.
Set numbers must have the same meaning on both sides (same log order).
Each pair is a single submission phase. Wait counters are cycles, not
elapsed time. Ratios pool counts. MAD is the unscaled median absolute
deviation of per-pair changes. Set totals show run-to-run consistency.
"""
import argparse
import csv
from collections import defaultdict
from pathlib import Path
from statistics import median


IDENTITY = "app gl phase state s role set j i shader dst".split()
COUNTERS = {
    "valid": "qpu_valid_cycles", "quads": "tmu_quads", "misses": "tmu_misses",
    "icache_misses": "icache_misses", "sb": "qpu_scoreboard_wait_cycles",
    "tmu": "qpu_tmu_wait_cycles",
}


def read(path):
    if path.is_dir():
        path = path / "analysis" / "raw.csv"
    records = {}
    with path.open(newline="", encoding="utf-8") as stream:
        for row in csv.DictReader(stream):
            key = tuple(row[k] for k in IDENTITY)
            if key in records:
                raise ValueError(f"{path}: duplicate submission {key}")
            values = {name: int(row[k]) for name, k in COUNTERS.items()}
            if any(not 0 <= v <= 0xffffffff for v in values.values()):
                raise ValueError(f"{path}: invalid counter at {key}")
            records[key] = values
    if not records:
        raise ValueError(f"{path}: empty input")
    return records


def ratio(n, d):
    return round(n / d, 6) if d else ""


def summarize(group, pairs):
    result = dict(zip(IDENTITY[:6], group))
    result["pairs"] = len(pairs)
    result["sets"] = len({s for s, _, _ in pairs})
    for side, column in (("before", 1), ("after", 2)):
        counts = {k: sum(p[column][k] for p in pairs) for k in COUNTERS}
        for k, n in counts.items():
            result[f"{k}_{side}"] = n
        for k in ("sb", "tmu"):
            result[f"{k}_per100_valid_{side}"] = ratio(100 * counts[k], counts["valid"])
        result[f"tmu_per_quad_{side}"] = ratio(counts["tmu"], counts["quads"])
    for k in ("sb", "tmu"):
        deltas = [b[k] - a[k] for _, a, b in pairs]
        by_set = defaultdict(int)
        for (s, _, _), change in zip(pairs, deltas):
            by_set[s] += change
        mid = median(deltas)
        result[f"{k}_delta"] = sum(deltas)
        result[f"{k}_delta_pct"] = ratio(100 * sum(deltas), result[f"{k}_before"])
        result[f"{k}_median_delta"] = mid
        result[f"{k}_mad_delta"] = median(abs(v - mid) for v in deltas)
        result[f"{k}_pairs_up"] = sum(v > 0 for v in deltas)
        result[f"{k}_pairs_down"] = sum(v < 0 for v in deltas)
        result[f"{k}_set_delta_min"] = min(by_set.values())
        result[f"{k}_set_delta_max"] = max(by_set.values())
    return result


def compare(before, after):
    a, b = read(before), read(after)
    mismatch = a.keys() ^ b.keys()
    if mismatch:
        raise ValueError(f"{len(mismatch)} unmatched submissions, e.g. {min(mismatch)}")
    groups = defaultdict(list)
    for key, row in a.items():
        root, start, role, run = key[:4], key[4], key[5], key[6]
        for suffix in ((start, role), ("all", role), ("all", "all")):
            groups[root + suffix].append((run, row, b[key]))
    return [summarize(group, groups[group]) for group in sorted(groups)]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("--out", type=Path, required=True, help="output CSV")
    args = parser.parse_args()
    try:
        rows = compare(args.before, args.after)
        args.out.parent.mkdir(exist_ok=True, parents=True)
        with args.out.open("w", newline="", encoding="utf-8") as stream:
            writer = csv.DictWriter(stream, fieldnames=rows[0])
            writer.writeheader()
            writer.writerows(rows)
    except (OSError, ValueError, KeyError, TypeError) as exc:
        parser.error(str(exc))
