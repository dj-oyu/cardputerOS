"""Summarize catbench scene and foxbench stall logs (one of each at most per file).

raw.csv has one sample per phase of each GPU submission. summary.csv pools
matching passes, roles.csv combines starts by role and totals.csv pools by
app, backend, phase and cold/steady.
All event columns are sums. Ratios use sums, with blank fields for undefined
ratios. QPU waits per 100 valid instruction cycles are independent indicators,
not shares of wall time. TMU quads and misses have different units.
"""
import argparse
import csv
import re
from collections import defaultdict
from pathlib import Path

import foxbench

# VideoCore IV AG100-R table 82, IDs 14..29, in drivers/vc/profile.c order.
EVENTS = ("qpu_vertex_coord_cycles qpu_fragment_cycles qpu_valid_cycles "
          "qpu_tmu_wait_cycles qpu_scoreboard_wait_cycles qpu_varying_wait_cycles "
          "icache_hits icache_misses uniform_hits uniform_misses tmu_quads "
          "tmu_misses vdw_wait_cycles vcd_wait_cycles l2_hits l2_misses").split()
RATIOS = ("tmu_per100_valid scoreboard_per100_valid varying_per100_valid "
          "icache_miss_pct uniform_miss_pct l2_miss_pct "
          "valid_per100_shading icache_misses_per1000_valid").split()
STALL = re.compile(r"stall app=(cat|fox) s=(\d+) j=(\d+) gl=([01]) i=(\d+) "
                   r"shader=(\d+) dst=(\d+) phase=(bin|render) counts=(\d+(?:,\d+){15})")
SCENE = re.compile(r"scene j=(\d+) direct=\d+ gl=\d+ diff=\d+ passes=(\d+)/(\d+)")


def parse(log):
    records, scenes = {}, {}
    cat_ok = fox = False
    for line in log.read_text(encoding="utf-8").splitlines():
        row = line.removeprefix("  | ").strip()
        if row.startswith(("fox ", "foxpass ", "foxbench ")):
            fox = True
        if not row.startswith(("stall ", "scene ", "catbench scene ")):
            continue
        if row == "catbench scene stage=0" and not cat_ok:
            cat_ok = True
            continue
        if m := SCENE.fullmatch(row):
            j, a, b = map(int, m.groups())
            if j not in scenes and 2 <= a <= 5 and 2 <= b <= 5:
                scenes[j] = a, b
                continue
        if m := STALL.fullmatch(row):
            app, *fields, phase, counts = m.groups()
            key = (app, *map(int, fields), phase)
            values = tuple(map(int, counts.split(",")))
            if key not in records and max(values) <= 0xffffffff:
                records[key] = values
                continue
        raise ValueError(f"{log}: invalid or duplicate row {row}")

    expected = {}

    def expect(app, s, j, gl, i, shader, dst, role):
        for phase in ("bin", "render"):
            expected[app, s, j, gl, i, shader, dst, phase] = role

    if fox:
        _, stages = foxbench.parse(log)
        for (s, j), passes in stages.items():
            for i, shader, dst, *_ in passes:
                for gl in (0, 1):
                    expect("fox", s, j, gl, i, shader, dst, foxbench.role(s, shader, dst))
    if cat_ok or scenes:
        if not cat_ok or scenes.keys() != set(range(10)):
            raise ValueError(f"{log}: incomplete cat scene")
        for j, paths in scenes.items():
            for gl, n in enumerate(paths):
                for i in range(n):
                    role = "mesh" if i == 0 else "room" if i == n-1 else "steam"
                    expect("cat", 2, j, gl, i, i, 0, role)
    mismatch = expected.keys() ^ records.keys()
    if mismatch:
        raise ValueError(f"{log}: {len(mismatch)} missing or unexpected samples, e.g. {min(mismatch)}")
    if not records or not any(map(any, records.values())):
        raise ValueError(f"{log}: empty or all-zero counters")
    return [(key, expected[key], values) for key, values in sorted(records.items())]


def ratios(values):
    def percent(num, den):
        return round(100 * num / den, 6) if den else ""

    return ([percent(values[i], values[2]) for i in (3, 4, 5)] +
            [percent(values[i+1], values[i] + values[i+1]) for i in (6, 8, 14)] +
            [percent(values[2], values[0] + values[1]), percent(10 * values[7], values[2])])


def summarize(path, keys, groups):
    with path.open("w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(keys + ["samples"] + EVENTS + RATIOS)
        for key, samples in sorted(groups.items()):
            sums = list(map(sum, zip(*samples)))
            writer.writerow([*key, len(samples), *sums, *ratios(sums)])


def report(logs, out):
    if len({p.resolve() for p in logs}) != len(logs):
        raise ValueError("duplicate log")
    runs = [parse(p) for p in logs]
    out.mkdir(parents=True, exist_ok=True)
    groups, roles, totals = defaultdict(list), defaultdict(list), defaultdict(list)
    base = ["app", "gl", "phase", "state"]
    keys = base + ["s", "shader", "dst", "role"]
    with (out / "raw.csv").open("w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(["set", "j", "i"] + keys + EVENTS)
        for run, rows in enumerate(runs, 1):
            for (app, s, j, gl, i, shader, dst, phase), role, values in rows:
                common = app, gl, phase, "steady" if j else "cold"
                key = (*common, s, shader, dst, role)
                writer.writerow([run, j, i, *key, *values])
                # Cat shader IDs are submit indices. Feedback may take 0..3 passes.
                groups[common + (s, shader if app == "fox" else "", dst, role)].append(values)
                roles[common + (role,)].append(values)
                totals[common].append(values)
    summarize(out / "summary.csv", keys, groups)
    summarize(out / "roles.csv", base + ["role"], roles)
    summarize(out / "totals.csv", base, totals)
    print(f"{len(logs)} logs, {sum(map(len, runs))//2} submissions, {len(groups)} groups")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", nargs="+", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    try:
        report(args.logs, args.out)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
