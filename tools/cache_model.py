"""Choose replay cache hypotheses on small lab targets, then score larger draws."""
import argparse
import csv
import json
from collections import Counter
from pathlib import Path

import clock_scores as clocks
import factor_model as factor
import lab_model as lab
import qpu_compare as replay
import qpu_learn as learn

IC = "icache_misses"
TM = "qpu_tmu_wait_cycles"
WAYS = ("i1", "i2", "i4", "i8")
SIZES = ("t16", "t32", "t64", "t128")


def traces(directory, name):
    sims = factor.replay(directory, name)
    candidates = factor.read(directory/(name+"-cache.csv"))
    if len(sims) != len(candidates):
        raise ValueError("missing cache trace")
    for i, (p, h) in enumerate(zip(sims, candidates)):
        if p["index"] != i or any(p[k] != h[k] for k in ("index", "groups", "words")):
            raise ValueError(f"misaligned cache trace at {i}")
        p.update(h)
    return sims


def calibration(d, directory):
    rows = []
    for name, tag in (("long", "qtrain"), ("factor", "factor")):
        sims = traces(directory, name)
        obs = lab.parse(d/(tag+".txt"), tag)
        if len(obs) != len(sims) or len(obs) != (120 if name == "long" else 160):
            raise ValueError("missing calibration rows")
        for i, (s, r) in enumerate(zip(sims, obs)):
            if r["i"] != i or s["words"] != r["words"] or s["width"] != (96, 256)[i%2]:
                raise ValueError("unexpected calibration order")
            rows.append(dict(s, source="extended" if name == "long" else factor.AXES[r["axis"]],
                             ic_hw=r[IC], tmu_hw=r[TM], misses_hw=r["tmu_misses"]))
    return rows


def fit_wait(rows, size):
    # Nonnegative least squares per group on exposed issue delay and
    # additional texture cell fills. Equal mean weight per experiment family.
    sizes = Counter(r["source"] for r in rows)
    xx = xy = yy = xz = yz = 0.0
    for r in rows:
        w = 1/(sizes[r["source"]]*r["groups"]**2)
        x, y, z = r[TM], r[size], r["tmu_hw"]
        xx += w*x*x
        xy += w*x*y
        yy += w*y*y
        xz += w*x*z
        yz += w*y*z
    a, b = 1, 0
    for _ in range(100):
        a = max(0, (xz-xy*b)/xx) if xx else 0
        b = max(0, (yz-xy*a)/yy) if yy else 0
    return a, b


def error(rows, target, estimate):
    counts = Counter(r["source"] for r in rows)
    return sum(abs(estimate(r)-r[target])/(r["groups"]*counts[r["source"]])
               for r in rows)/len(counts)


def select(rows):
    small = [r for r in rows if r["width"] == 96]
    textured = [r for r in small if r["lookups"]]
    cache = {k: error(small, "ic_hw", lambda r: r[k]) for k in WAYS}
    wait = {}
    for size in SIZES:
        a, b = fit_wait(textured, size)
        wait[size] = dict(issue=a, fill=b, mae=error(textured, "tmu_hw",
                                                    lambda r: a*r[TM]+b*r[size]))
    return dict(ways=min(cache, key=cache.get), size=min(wait, key=lambda k: wait[k]["mae"]),
                ic_mae=cache, wait=wait)


def transform(r, choice, texture):
    misses = r[choice["ways"]]
    change = {IC: misses, "textured_fills": misses if r["lookups"] else 0}
    if texture:
        size = choice["size"]
        p = choice["wait"][size]
        change[TM] = round(p["issue"]*r[TM]+p["fill"]*r[size])
    return dict(r, **change)


def validation(rows, choice):
    large = [r for r in rows if r["width"] == 256]
    out = []
    for name in sorted({r["source"] for r in large}):
        subset = [r for r in large if r["source"] == name]
        for target, key in (("ic_hw", IC), ("tmu_hw", TM)):
            if not any(r[target] for r in subset):
                continue
            out.append(dict(source=name, event=target, n=len(subset),
                            original=error(subset, target, lambda r: r[key]),
                            revised=error(subset, target, lambda r: transform(r, choice, True)[key])))
    return out


def train(d, measured, choice, texture, issue=None, supplemental=()):
    with (d/"training.csv").open(encoding="utf8") as f:
        train = [{k: v if k == "source" else int(v) for k, v in row.items() if k != "sample"}
                 for row in csv.DictReader(f)]
    if len(train) != 6364:
        raise ValueError("incomplete lab training")
    sims = iter(measured)
    for r in train:
        if r["source"] in ("fullscreen", "state", "random"):
            if issue:
                r.update(dict.fromkeys(issue, 0))
            continue  # no detailed trace for short FX draws
        p = next(sims)
        if any(p[k] != r[k] for k in ("source", "groups", "words", IC, TM, learn.VALID)):
            raise ValueError("different training program")
        x = transform(p, choice, texture)
        for k in (IC, TM, "textured_fills", *(issue or {})):
            r[k] = x[k]
    if next(sims, None) is not None:
        raise ValueError("unused lab predictions")
    train.extend(supplemental)
    counts = Counter(r["source"] for r in train)
    return learn.regress(train, "ridge", .01,
                         lambda r: 3/(len(counts)*counts[r["source"]]), {**factor.EXTRA, **(issue or {})})


def avatar_events(rows, mode, choice):
    for app in ("cat", "fox"):
        steady = [r for r in rows if r["gl"] and r["frame"] and r["app"] == app]
        for role in ["all"] + sorted({r["role"] for r in steady}):
            tests = [r for r in steady if role == "all" or r["role"] == role]
            for event in (IC, TM):
                total = sum(r[event+"_hw"] for r in tests)
                if not total:
                    continue
                result = dict(mode=mode, app=app, role=role, event=event, actual=total)
                for label, estimates in (("old", tests), ("new", [transform(r, choice, True) for r in tests])):
                    result[label+"_sum"] = sum(r[event] for r in estimates)
                    result[label+"_wape"] = 100*sum(abs(r[event]-r[event+"_hw"]) for r in estimates)/total
                yield result


def evaluate(root, directory, fresh=None):
    models, checks, scores = {}, [], []
    for mode in clocks.MODES:
        d = root/mode
        measured = calibration(d, directory)
        choice = select(measured)
        checks.extend(dict(mode=mode, **r) for r in validation(measured, choice))
        models[mode] = dict(choice=choice, instruction=train(d, measured, choice, False),
                            both=train(d, measured, choice, True))
    (directory/"models.json").write_text(json.dumps(models, indent=2)+"\n", encoding="utf8")
    replay.write(directory/"lab.csv", checks)

    # All three fits are frozen before reading any avatar targets.
    events = []
    predictions = traces(directory, "test")
    runs = [(mode, root/mode, model) for mode, model in models.items()]
    if fresh is not None:
        runs.append(("fresh", fresh, models["dynamic"]))
    for mode, d, model in runs:
        rows = clocks.capture(d)
        if len(rows) != len(predictions):
            raise ValueError("missing avatar traces")
        for r, p in zip(rows, predictions):
            if any(r[k] != p[k] for k in (*replay.COLUMNS, "cells")):
                raise ValueError("different avatar program")
            r.update(p)
        events.extend(avatar_events(rows, mode, model["choice"]))
        baseline = clocks.load_model(root/"dynamic" if mode == "fresh" else d)["costs"]
        _, summary = factor.score(rows, {k: baseline[k] for k in ("expanded", "split")})
        for variant in ("instruction", "both"):
            changed = [transform(r, model["choice"], variant == "both") for r in rows]
            _, extra = factor.score(changed, {variant: model[variant]})
            summary.extend(extra)
        scores.extend(dict(mode=mode, **r) for r in summary)
    replay.write(directory/"events.csv", events)
    replay.write(directory/"scores.csv", scores)
    return scores


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("clocks", type=Path)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--fresh", type=Path, help="score another capture with dynamic coefficients")
    args = parser.parse_args()
    for r in evaluate(args.clocks, args.directory, args.fresh):
        if r["gl"] and r["role"] == "all":
            print(r["mode"], r["app"], r["model"], round(r["learned_wape"], 3))
