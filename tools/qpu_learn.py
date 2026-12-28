"""Compare small VC4 cost models using qpu_compare.py's raw passes.csv."""
import argparse
import csv
import json
from collections import defaultdict
from pathlib import Path

import qpu_compare as replay

Y = "qpu_fragment_cycles_hw"
VALID = "qpu_valid_cycles"
# Unit scales from the issue model. Shrink towards its uncalibrated costs.
PRIOR = dict(groups=64, icache_misses=64, qpu_tmu_wait_cycles=1, qpu_scoreboard_wait_cycles=1)
MODELS = ("baseline", "ridge", "conditional", "selected")


def load(path):
    with path.open(encoding="utf-8") as f:
        rows = [{k: v if k in ("app", "role") else int(v) for k, v in row.items()}
                for row in csv.DictReader(f)]
    if not rows or any(r[Y] <= 0 or r[VALID] <= 0 or r["groups"] <= 0 for r in rows):
        raise ValueError("expected nonempty raw passes with positive cycle and group counts")
    return rows


def features(row, conditional):
    x = {k: row[k] for k in PRIOR}
    if conditional:
        # Separate instruction refill cost when texture traffic competes
        # for memory. Distinguish exposed FIFO latency from total traffic.
        x["textured_fills"] = row["icache_misses"] if row["lookups"] else 0
        x["tmu_vectors"] = row["tmu_quads"] / 16
    return x


def fit(rows, kind, penalty=0.01):
    train = [r for r in rows if not r["gl"] and not r["frame"]]
    if not train:
        raise ValueError("no direct frame-zero calibration passes")
    if kind == "selected":
        family, strength = select(train)
        return fit(train, family, strength)
    if kind == "baseline":
        return replay.fit(train)["costs"]
    if kind not in MODELS or penalty <= 0:
        raise ValueError("unknown model or invalid regularization")
    return regress(train, kind, penalty)


def regress(train, kind, penalty, weight=None, extra=None):
    scale = dict(PRIOR)
    if kind == "conditional":
        scale.update(textured_fills=64, tmu_vectors=84)
    if extra:
        scale.update(extra)
    # Relative residuals are dimensionless. Each weight moves in units
    # of a plausible cycle cost, without favouring large integer features.
    xs, ys = [], []
    for r in train:
        x = features(r, kind == "conditional")
        if extra:
            x.update({k: r[k] for k in extra})
        factor = weight(r)**0.5 if weight else 1.0
        xs.append([factor*v*scale[k]/r[Y] for k, v in x.items()])
        ys.append(factor*(1-r[VALID]/r[Y]))
    prior = [float(k in PRIOR) for k in scale]
    weights = prior.copy()
    cols = list(zip(*xs))
    gram = [[sum(a*b for a,b in zip(x,z)) for z in cols] for x in cols]
    rhs = [sum(a*b for a,b in zip(col,ys)) for col in cols]
    for _ in range(500):
        change = 0
        for j, row in enumerate(gram):
            residual = rhs[j]-sum(a*b for i,(a,b) in enumerate(zip(row,weights)) if i != j)
            w = max(0, (residual+penalty*prior[j])/(row[j]+penalty))
            change = max(change, abs(weights[j]-w))
            weights[j] = w
        if change < 1e-9:
            break
    return {k: w*scale[k] for k,w in zip(scale,weights)}


def predict(r, costs):
    x = features(r, "textured_fills" in costs)
    return r[VALID] + round(sum(v*costs[k] for k,v in x.items()))


def select(train):
    """Nested validation. Score each unique training program equally."""
    programs = sorted({r["program"] for r in train})
    if len(programs) < 2:
        return "ridge", 1.0

    def score(candidate):
        total = 0
        for program in programs:
            subset = [r for r in train if r["program"] != program]
            validation = [r for r in train if r["program"] == program]
            costs = fit(subset, *candidate)
            total += sum(abs(predict(r,costs)/r[Y]-1) for r in validation)/len(validation)
        return total

    choices = [(m,p) for m in ("ridge","conditional") for p in (0.001,0.01,0.1,1.0,10.0)]
    return min(choices, key=score)


def evaluate(train, test, split):
    # Program IDs are local to the capture. Resolve exclusions within the
    # training capture, not by comparing numeric IDs across files.
    key = "role" if split == "role" else "app"
    steady = [r for r in test if r["gl"] and r["frame"]]
    for label in sorted({r[key] for r in steady}):
        excluded = {r["program"] for r in train if r[key] == label}
        rest = [r for r in train if r["program"] not in excluded]
        for kind in MODELS:
            costs = fit(rest, kind)
            for r in steady:
                if r[key] == label:
                    yield dict(split=split, model=kind, app=r["app"], role=r["role"],
                               index=r["index"], actual=r[Y], predicted=predict(r, costs))


def spread(rows):
    """How different can counters be for identical model inputs?"""
    groups = defaultdict(list)
    for r in rows:
        if r["gl"] and r["frame"]:
            key = (r["role"], r["program"], r[VALID], r["dual"], r["branches"],
                   *features(r, True).values())
            groups[key].append(r)
    for key, group in groups.items():
        if len(group) < 2:
            continue
        for event in replay.EVENTS:
            values = [r[event+"_hw"] for r in group]
            yield dict(role=key[0], program=key[1], first_index=group[0]["index"],
                       event=event, passes=len(values), low=min(values), high=max(values))


def summary(results):
    groups = defaultdict(list)
    for r in results:
        for app,role in [(r["app"],r["role"]), (r["app"],"all"), ("all","all")]:
            groups[r["split"],r["model"],app,role].append(r)
    for (split,kind,app,role), rows in sorted(groups.items()):
        actual = sum(r["actual"] for r in rows)
        error = sum(abs(r["predicted"]-r["actual"]) for r in rows)
        yield dict(split=split, model=kind, app=app, role=role, passes=len(rows),
                   actual=actual, predicted=sum(r["predicted"] for r in rows),
                   wape=round(100*error/actual, 3))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("forward", type=Path)
    parser.add_argument("reverse", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    if args.forward.resolve() == args.reverse.resolve():
        parser.error("provide separate calibration and evaluation captures")
    train, test = load(args.forward), load(args.reverse)
    results = [r for split in ("role", "app") for r in evaluate(train,test,split)]
    args.out.mkdir(parents=True, exist_ok=True)
    replay.write(args.out/"errors.csv",results)
    replay.write(args.out/"summary.csv",list(summary(results)))
    ranges = list(spread(test))
    if ranges:
        replay.write(args.out/"spread.csv",ranges)
    models = {k: fit(train,k) for k in MODELS}
    models["selection"] = select([r for r in train if not r["gl"] and not r["frame"]])
    (args.out/"costs.json").write_text(json.dumps(models,indent=2)+"\n",encoding="utf-8")
