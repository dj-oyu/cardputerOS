"""Fit VC4 cycle costs from diagnostic lab runs. Only lab rows enter calibration."""
import argparse
import csv
import json
from functools import lru_cache
from collections import Counter
from pathlib import Path
from statistics import median

import qpu_learn
import v3d_stalls
from qpu_compare import write

FULL = {"rings", "plasma", "checker", "julia", "lens"}


def parse(path, tag):
    rows = []
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.removeprefix("  | ").strip()
        if not line.startswith(tag+" ") or line.startswith((tag+" done=", tag+" cases=")):
            continue
        row = dict(pair.split("=", 1) for pair in line.split()[1: ])
        if "counts" in row:
            values = list(map(int, row.pop("counts").split(",")))
            if len(values) != len(v3d_stalls.EVENTS) or not all(0 <= n < 2**32 for n in values):
                raise ValueError("invalid counters")
            row.update(zip(v3d_stalls.EVENTS, values))
        rows.append({k: v if k == "name" else int(v) for k, v in row.items()})
    return rows


@lru_cache(maxsize=16)
def groups(w, h):
    # The same diagonal and 2x2 helper quad coverage as qpu_replay.c.
    n = 0
    for ty in range(0, h, 64):
        for tx in range(0, w, 64):
            a = b = 0
            for y in range(ty, min(ty+64, h), 2):
                for x in range(tx, min(tx+64, w), 2):
                    a += (2*x+1)*h < (2*y+3)*w
                    b += (2*x+3)*h >= (2*y+1)*w
            n += (a+3)//4 + (b+3)//4
    return n


def straight(r):
    # No loops or branches in the lab's five FX shaders or random corpus.
    g = groups(r["w"], r["h"])
    words = r["words"]
    tex = r.get("tex", 0)
    return dict(groups=g, qpu_valid_cycles=4*g*words, icache_misses=3*((words+7)//8),
                qpu_tmu_wait_cycles=g*tex*max(0, 84-4*r.get("gap", 0)),
                qpu_scoreboard_wait_cycles=4*g*max(0, r.get("tail", 6)-6), lookups=tex, tmu_quads=16*g*tex)


def validate(v, q, fx, long):
    if len(v) != 104 or len({r["name"] for r in v}) != 26 or not FULL <= {r["name"] for r in v}:
        raise ValueError("incomplete V3D sweep")
    if len(q) != 120 or len({r["name"] for r in q}) != 30:
        raise ValueError("incomplete compute sweep")
    for rows, keys, expected in [(v, ("w", "h", "frame"), {(w, h, f) for w, h in [(320, 170), (160, 85)] for f in (0, 288)}),
                                 (q, ("pattern", "pad"), {(s, p) for s in (0, 2) for p in (0, 32)})]:
        for name in {r["name"] for r in rows}:
            if {tuple(r[k] for k in keys) for r in rows if r["name"] == name} != expected:
                raise ValueError(f"incomplete grid for {name}")
    for rows, count in [(fx, 6000), (long, 120)]:
        if sorted(r["i"] for r in rows) != list(range(count)):
            raise ValueError(f"expected {count} distinct cases")
    if any(r["valid"] != 4*r["words"] for r in q):
        raise ValueError("unexpected valid cycles in compute sweep")
    if any(r["qpu_fragment_cycles"] <= 0 for r in fx + long + [r for r in v if r["name"] in FULL]):
        raise ValueError("missing fragment counters")


def calibrate(v, q, fx, extended, simulated):
    validate(v, q, fx, extended)
    if len(simulated) != len(extended):
        raise ValueError("missing replay")
    base = {(r["name"], r["pattern"]): r["valid"] for r in q if not r["pad"]}
    issue = median((r["valid"] - base[r["name"], r["pattern"]])/r["pad"]
                   for r in q if r["pad"])
    if issue != 4:
        raise ValueError(f"unexpected cycles per instruction {issue}")
    train = []

    def add(source, row, pred):
        train.append(dict(source=source, sample=len(train), words=row["words"],
                          **{k: pred[k] for k in qpu_learn.PRIOR},
                          qpu_valid_cycles=pred["qpu_valid_cycles"],
                          qpu_fragment_cycles_hw=row["qpu_fragment_cycles"]))

    for row in v:
        if row["name"] in FULL:
            add("fullscreen", row, straight(row))
    for row in fx:
        add("random", row, straight(row))
    for row, pred in zip(extended, simulated):
        i = row["i"]
        if (i, row["words"], row["tex"], (96, 256)[i%2], (64, 128)[i%2]) != tuple(
                pred[k] for k in ("index", "words", "lookups", "width", "height")):
            raise ValueError(f"replay mismatch at {i}")
        add("extended", row, pred)
    sizes = Counter(r["source"] for r in train)
    costs = qpu_learn.regress(train, "ridge", 0.01, lambda r: 1/sizes[r["source"]])
    return train, dict(costs=costs, samples=sizes, issue=issue,
                       launch_us_median=median(r["launch_us"] for r in q),
                       errstat=Counter(r["err"] for r in fx))


def evaluate(rows, costs):
    for r in rows:
        if r["frame"]:
            yield dict(app=r["app"], gl=r["gl"], role=r["role"], index=r["index"],
                       actual=r[qpu_learn.Y], raw=r["qpu_fragment_cycles"],
                       learned=qpu_learn.predict(r, costs))


def summary(rows):
    for gl, app in sorted({(r["gl"], r["app"]) for r in rows}):
        subset = [r for r in rows if r["app"] == app and r["gl"] == gl]
        for role in ["all"] + sorted({r["role"] for r in subset}):
            part = [r for r in subset if role == "all" or r["role"] == role]
            total = sum(r["actual"] for r in part)
            result = dict(app=app, gl=gl, role=role, n=len(part), cycles=total)
            for k in ("raw", "learned"):
                result[k+"_wape"] = 100*sum(abs(r[k]-r["actual"]) for r in part)/total
                result[k+"_bias"] = 100*(sum(r[k] for r in part)/total-1)
            yield result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    d = parser.parse_args().directory
    lab = d/"lab_sweep/log.txt"
    v, q, extended = [parse(lab, tag) for tag in ("vsweep", "qsweep", "qtrain")]
    fx_path = d/"fx_sweep/data.txt"
    if not fx_path.read_text(encoding="utf8").rstrip().endswith("fxsweep start=0 count=6000 rc=0"):
        raise ValueError("incomplete FX log")
    fx = parse(fx_path, "fxsample")
    with (d/"predicted.csv").open(encoding="utf8") as f:
        predictions = [{k: int(v) for k, v in r.items()} for r in csv.DictReader(f)]
    train, model = calibrate(v, q, fx, extended, predictions)
    for name, data in zip(("v3d", "compute", "extended", "fx", "training"), (v, q, extended, fx, train)):
        write(d/(name+".csv"), data)
    print(json.dumps(model))
    (d/"model.json").write_text(json.dumps(model, indent=2)+"\n", encoding="utf8")
    results = list(evaluate(qpu_learn.load(d/"validation/passes.csv"), model["costs"]))
    if Counter((r["app"], r["gl"]) for r in results) != {
            (app, gl): n for app, n in (("cat", 18), ("fox", 138)) for gl in (0, 1)}:
        raise ValueError("expected full cat and fox reverse validation capture")
    write(d/"errors.csv", results)
    write(d/"scores.csv", list(summary(results)))
