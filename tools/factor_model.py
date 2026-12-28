"""Refit Lab models on matched sweeps. No application records in fit()."""
import argparse
import csv
import json
from collections import Counter
from pathlib import Path
from statistics import mean

import lab_model as lab
import qpu_learn as learn
from qpu_compare import write

AXES = ("locality", "branch", "placement")
STRIDES = (96, 128, 192, 256, 384, 504, 512, 520, 640, 768, 896, 1024)
EXTRA = dict(branches=16, cells=32, textured_fills=64)
Y = learn.Y


def read(path):
    with path.open(encoding="utf8") as f:
        return [{k: v if k == "source" else int(v) for k, v in row.items()}
                for row in csv.DictReader(f)]


def attach(rows, cells):
    if len(rows) != len(cells):
        raise ValueError("incomplete footprint")
    for i, (r, c) in enumerate(zip(rows, cells)):
        if r["index"] != i or any(r[k] != c[k] for k in ("index", "groups", "words")):
            raise ValueError(f"footprint mismatch {i}")
        r["cells"] = c["cells"]
        r["textured_fills"] = r["icache_misses"] if r["lookups"] else 0
    return rows


def replay(d, name):
    return attach(read(d/(name+".csv")), read(d/(name+"-cells.csv")))


def sample(name, measured, p):
    # Never copy measured counters into features.
    return dict(source=name, words=measured["words"], qpu_fragment_cycles_hw=measured["qpu_fragment_cycles"],
                qpu_valid_cycles=p["qpu_valid_cycles"], **{k: p[k] for k in learn.PRIOR},
                **{k: p.get(k, 0) for k in EXTRA})


def matched(states, factors, sims):
    if len(states) != 64 or len(factors) != 160 or len(sims) != 160:
        raise ValueError("incomplete sweep")
    rows = []
    for i, s in enumerate(states):
        if (s["i"], s["state"], s["w"], s["h"]) != (i, min(i, 63-i), 128, 128):
            raise ValueError("state mismatch")
        rows.append(sample("state", s, lab.straight(s)))
    for i, (r, p) in enumerate(zip(factors, sims)):
        rep, j = divmod(i, 40)
        idx = 19-j//2 if rep%2 else j//2
        axis = min(2, idx//4)
        level = idx-4*axis
        if (r["i"], r["axis"], r["level"], r["rep"], r["stride"], r["tex"]) != (
                i, axis, level, rep, STRIDES[level] if axis == 2 else 0, 8 if axis == 0 else 0):
            raise ValueError(f"factor mismatch {i}")
        if (p["width"], p["height"], p["lookups"], p["words"]) != (
                (96, 256)[i%2], (64, 128)[i%2], r["tex"], r["words"]):
            raise ValueError(f"program mismatch {i}")
        rows.append(sample(AXES[axis], r, p))
    if any(r[Y] <= 0 for r in rows):
        raise ValueError("missing fragment cycles")
    return rows


def split_fills(r):
    # A jump over padding leaves a sparse working set. Direct mapping
    # can overpredict collisions when live code fits in the model cache.
    # Compare executed words per group with the static program size.
    sparse = (r["words"] > 512 and r[learn.VALID] <= 4*512*r["groups"]
              and 2*r[learn.VALID] < 4*r["words"]*r["groups"])
    return dict(r, sparse_fills=r["icache_misses"] if sparse else 0,
                icache_misses=0 if sparse else r["icache_misses"])


def fit(d, base):
    states = lab.parse(d/"state.txt", "statecase")
    factors = lab.parse(d/"factor.txt", "factor")
    for path, suffix in (("state", "statesweep done=64 rc=0"), ("factor", "qfactor done=160 rc=0")):
        if not (d/(path+".txt")).read_text(encoding="utf8").rstrip().endswith(suffix):
            raise ValueError("missing completion record")
    sims = replay(d, "factor")
    new = matched(states, factors, sims)
    train = read(base/"training.csv")
    if Counter(r["source"] for r in train) != dict(fullscreen=20, random=6000, extended=120):
        raise ValueError("incomplete original training")
    extended = iter(replay(d, "long"))
    fx = iter(read(base/"fx.csv"))
    for r in train:
        if r["source"] == "extended":
            p = next(extended)
            if any(r[k] != p[k] for k in (*learn.PRIOR, "words", "qpu_valid_cycles")):
                raise ValueError("original replay mismatch")
            r.update({k: p[k] for k in EXTRA})
        else:
            # One texture request per textured FX group. No coordinate trace.
            textured = r["source"] == "random" and next(fx)["tex"]
            r.update(branches=0, cells=r["groups"] if textured else 0,
                     textured_fills=r["icache_misses"] if textured else 0)
    train.extend(new)
    sizes = Counter(r["source"] for r in train)

    def weight(r):
        return 3 / (len(sizes)*sizes[r["source"]])

    costs = dict(previous=json.loads((base/"model.json").read_text())["costs"],
                 refit=learn.regress(train, "ridge", .01, weight),
                 expanded=learn.regress(train, "ridge", .01, weight, EXTRA))
    costs["split"] = learn.regress([split_fills(r) for r in train], "ridge", .01, weight,
                                    dict(EXTRA, sparse_fills=64))
    write(d/"training.csv", train)
    write(d/"effects.csv", effects(states, factors, sims))
    return dict(samples=sizes, costs=costs)


def effects(states, factors, sims):
    result = []
    for bit, name in enumerate(("blend", "fog", "alpha", "mask", "zwrite")):
        for value in range(2):
            subset = [r for r in states if (r["state"] >> bit) & 1 == value]
            result.append(effect(name, value, subset, [lab.straight(r) for r in subset]))
    for axis, name in enumerate(AXES):
        levels = STRIDES if axis == 2 else (0, 1, 4, 16) if axis == 0 else range(4)
        for level, value in enumerate(levels):
            ids = [r["i"] for r in factors if r["axis"] == axis and r["level"] == level]
            result.append(effect(name, value, [factors[i] for i in ids], [sims[i] for i in ids]))
    return result


def effect(name, value, rows, preds):
    result = dict(axis=name, value=value, n=len(rows))
    for k in ("qpu_fragment_cycles", "qpu_valid_cycles", "icache_misses",
              "qpu_tmu_wait_cycles", "tmu_misses", "qpu_scoreboard_wait_cycles"):
        result[k] = mean(r[k]/p["groups"] for r, p in zip(rows, preds))
    for k in ("cells", "branches", "icache_misses"):
        result["sim_"+k] = mean(p.get(k, 0)/p["groups"] for p in preds)
    return result

def score(rows, costs):
    if Counter((r["app"], r["gl"]) for r in rows if r["frame"]) != {
            (app, gl): n for app, n in (("cat", 18), ("fox", 138)) for gl in (0, 1)}:
        raise ValueError("incomplete validation capture")
    errors, scores = [], []
    for name, model in costs.items():
        sample_rows = []
        for r in rows:
            if not r["frame"]:
                continue
            x = split_fills(r) if "sparse_fills" in model else r
            predicted = r[learn.VALID] + round(sum(x[k]*v for k, v in model.items()))
            sample_rows.append(dict(app=r["app"], gl=r["gl"], role=r["role"], index=r["index"],
                                    actual=r[Y], raw=r["qpu_fragment_cycles"], learned=predicted))
        errors.extend(dict(model=name, **r) for r in sample_rows)
        scores.extend(dict(model=name, **r) for r in lab.summary(sample_rows))
    return errors, scores


def evaluate(d, base):
    model = fit(d, base)
    (d/"model.json").write_text(json.dumps(model, indent=2)+"\n", encoding="utf8")
    for label, directory in (("prior", base), ("fresh", d)):
        rows = learn.load(directory/"validation/passes.csv")
        simulated = replay(d, "test")
        if len(rows) != len(simulated):
            raise ValueError("different test captures")
        for r, p in zip(rows, simulated):
            if any(r[k] != v for k, v in p.items() if k not in ("cells", "textured_fills")):
                raise ValueError("incompatible test replay")
            r.update({k: p[k] for k in EXTRA})
        errors, scores = score(rows, model["costs"])
        write(d/(label+"-errors.csv"), errors)
        write(d/(label+"-scores.csv"), scores)
        for s in scores:
            if s["gl"] and s["role"] == "all":
                print(label, s["app"], s["model"], round(s["learned_wape"], 3))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("base", type=Path)
    args = parser.parse_args()
    evaluate(args.directory, args.base)
