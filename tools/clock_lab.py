"""Validate benchclock observations and fit one clock_lab.czb capture."""
import argparse
import csv
import json
import re
import shutil
from collections import Counter
from pathlib import Path

import factor_model as factor
import lab_model as lab
import qpu_compare as replay
import v3d_stalls
import qpu_trace

# Only CT1 draws are bracketed. Standalone SRQ jobs have no CT1 phase.
PHASES = (("geometry", 104), ("long", 120), ("random", 6000),
          ("state", 64), ("factors", 160), ("cat", 60), ("fox", 382))


def verify(rows, mode, phases=PHASES):
    if len(rows) != sum(n for _, n in phases):
        raise ValueError(f"unexpected clock sample count {len(rows)}")
    target = int(mode)*1000000 if mode != "dynamic" else None
    offset, last = 0, -1
    result = []
    for name, n in phases:
        rates = []
        changes = 0
        for i in range(offset, offset+n):
            r = rows[i]
            if r["i"] != i or r["t"] <= last or min(r["pre"], r["post"]) <= 0:
                raise ValueError(f"invalid clock record {i}")
            if not i%64 and (not r["arm"] or abs(r["core"]-250000000) > 2000000):
                raise ValueError(f"unexpected auxiliary clock at {i}")
            last = r["t"]
            rates.extend((r["pre"], r["post"]))
            changes += abs(r["pre"]-r["post"]) > 4000000
        counts = Counter(250 if abs(x-250000000) <= 2000000 else
                         300 if abs(x-300000000) <= 2000000 else 0 for x in rates)
        result.append(dict(phase=name, draws=n, low=counts[250], high=counts[300],
                           other=counts[0], changes=changes, min_hz=min(rates), max_hz=max(rates),
                           render_us=sum(r["us"] for r in rows[offset:offset+n])))
        offset += n
    if target and any(abs(r[k]-target) > 2000000 for r in rows for k in ("pre", "post")):
        raise ValueError(f"unstable {mode} MHz capture: {result}")
    return result


def process(d, reference):
    mode = d.name
    if mode not in ("250", "300", "dynamic"):
        raise ValueError("expected a mode directory")
    request = (d/"request/log.txt").read_text(encoding="utf8")
    log = d/"log.txt"
    text = log.read_text(encoding="utf8")
    expected = 0 if mode == "dynamic" else int(mode)*1000000
    if f"benchclock target={expected} " not in request or any("== PASS:" not in s for s in (request, text)):
        raise ValueError("failed request or batch")
    flags = re.findall(r"flags=([0-9a-fA-F]+) temp_mc=", request+text)
    if len(flags) < 5 or any(int(f, 16) & 15 for f in flags):
        raise ValueError("missing or throttled clock snapshot")
    path = d/"clock.txt"
    rows = lab.parse(path, "qclock")
    if not path.read_text().rstrip().endswith(f"qclocklog done={len(rows)} dropped=0 errors=0"):
        raise ValueError("incomplete clock log")
    summary = verify(rows, mode)
    replay.write(d/"frequencies.csv", summary)
    print(mode, summary[-2:])
    if not qpu_trace.equivalent((d/"qreplay.bin").read_bytes(), (reference/"test.bin").read_bytes()):
        raise ValueError("different avatar capture, replay it before comparing")
    for name in ("factor", "long", "test"):
        for suffix in (".csv", "-cells.csv"):
            shutil.copyfile(reference/(name+suffix), d/(name+suffix))
    with (d/"test.csv").open(encoding="utf8") as f:
        passes = replay.pair(log, list(csv.DictReader(f)))
    (d/"validation").mkdir(exist_ok=True)
    replay.write(d/"validation/passes.csv", passes)
    # Reconstruct submission order including the mesh passes omitted by QRP1.
    actual = [key for key, _, _ in v3d_stalls.parse(log) if key[-1] == "render"]
    actual.sort(key=lambda k: (k[0], k[1], 1-k[3], k[2], k[4]))
    if Counter(k[0] for k in actual) != dict(PHASES[-2:]):
        raise ValueError("unexpected avatar draw count")
    clocks = [dict(app=k[0], start=k[1], frame=k[2], gl=k[3], order=k[4], shader=k[5], **r)
              for k, r in zip(actual, rows[-len(actual):])]
    replay.write(d/"avatar-clocks.csv", clocks)
    fullscreen = [r for r in clocks if r["app"] != "cat" or r["order"]]
    fields = ("app", "start", "frame", "gl", "order", "shader")
    if len(fullscreen) != len(passes) or any(
            any(r[k] != p[k] for k in fields) for r, p in zip(fullscreen, passes)):
        raise ValueError("clock and replay orders differ")
    timings = []
    for app in ("cat", "fox"):
        for gl in (0, 1):
            selected = [(r, p) for r, p in zip(fullscreen, passes)
                        if r["app"] == app and r["gl"] == gl and r["frame"]]
            rates = [r[k] for r, _ in selected for k in ("pre", "post")]
            timings.append(dict(app=app, gl=gl, draws=len(selected),
                                low=sum(abs(v-250000000) <= 2000000 for v in rates),
                                high=sum(abs(v-300000000) <= 2000000 for v in rates),
                                render_us=sum(r["us"] for r, _ in selected),
                                cycles=sum(p["qpu_fragment_cycles_hw"] for _, p in selected)))
    replay.write(d/"steady.csv", timings)

    base = d/"baseline"
    base.mkdir(exist_ok=True)
    v, q, long = [lab.parse(d/(s+".txt"), s) for s in ("vsweep", "qsweep", "qtrain")]
    fx = lab.parse(d/"fxlab.txt", "fxsample")
    if not (d/"fxlab.txt").read_text().rstrip().endswith("fxsweep start=0 count=6000 rc=0"):
        raise ValueError("incomplete FX sweep")
    train, old = lab.calibrate(v, q, fx, long, factor.read(d/"long.csv"))
    replay.write(base/"training.csv", train)
    replay.write(base/"fx.csv", fx)
    (base/"model.json").write_text(json.dumps(old, indent=2)+"\n", encoding="utf8")
    model = factor.fit(d, base)
    (d/"model.json").write_text(json.dumps(model, indent=2)+"\n", encoding="utf8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("reference", type=Path)
    args = parser.parse_args()
    process(args.directory, args.reference)
