"""Select TMU geometry by event 25, then predict wait and fragment cycles."""
import argparse
import json
from pathlib import Path

import cache_model as cm
import clock_scores as clocks
import factor_model as factor
import line_model as lines
import qpu_compare as replay
import v3d_stalls

GRID = lines.GRID + tuple(f"{k}w{w}" for w in (1, 2, 8) for k in lines.GRID)
HW = "misses_hw"


def attach(rows, fills):
    lines.attach(rows, fills)
    for r, p in zip(rows, fills):
        r.update({k: p[k] for k in GRID})


def measured(d, predictions):
    rows = clocks.capture(d)
    log = d/"log.txt"
    if not log.exists():
        log = d/"test/log.txt"
    counters = {key[:-2]: (role, dict(zip(v3d_stalls.EVENTS, values)))
                for key, role, values in v3d_stalls.parse(log)
                if key[-1] == "render" and role != "mesh"}
    if len(rows) != len(predictions) or len(counters) != len(rows):
        raise ValueError("incomplete validation set")
    for r, p in zip(rows, predictions):
        key = tuple(r[k] for k in ("app", "start", "frame", "gl", "order", "shader"))
        role, hw = counters.pop(key)
        if (role != r["role"] or any(hw[k] != r[k+"_hw"] for k in replay.EVENTS)
                or any(r[k] != p[k] for k in (*replay.COLUMNS, "cells"))):
            raise ValueError("different validation capture")
        r.update(p, misses_hw=hw["tmu_misses"], l2_misses_hw=hw["l2_misses"], l2_hits_hw=hw["l2_hits"])
    return rows


def calibrate(rows):
    small, large = ([r for r in rows if r["width"] == w and r["lookups"]] for w in (96, 256))
    if not small or not large or not any(r[HW] for r in small):
        raise ValueError("missing textured lab counters")
    fit = {k: cm.error(small, HW, lambda r: r[k]) for k in GRID}
    winner = min(fit, key=fit.get)
    sweep = [dict(key=k, fit=fit[k], validation=cm.error(large, HW, lambda r: r[k]),
                  selected=k == winner) for k in GRID]
    # Keep the previous four-way wait fit as a control. The measured input
    # is diagnostic only and is excluded from both geometry searches.
    choices = {}
    for k in (*lines.GRID, winner, HW):
        a, b = cm.fit_wait(small, k)
        choices[k] = dict(ways="i4", size=k, wait={k: dict(issue=a, fill=b)},
                          fit=cm.error(small, "tmu_hw", lambda r: a*r[cm.TM]+b*r[k]))
    wait = min(lines.GRID, key=lambda k: choices[k]["fit"])
    result = {}
    for label, k in (("wait", wait), ("miss", winner), ("diagnostic", HW)):
        choice = dict(choices[k])
        choice["validation"] = cm.error(large, "tmu_hw", lambda r: cm.transform(r, choice, True)[cm.TM])
        result[label] = choice
    return result, sweep


def errors(rows, key, actual):
    total = sum(r[actual] for r in rows)
    absolute = sum(abs(r[key]-r[actual]) for r in rows)
    return 100*absolute/total if total else None


def evaluate(root, directory, fresh=None):
    models, sweep, scores = {}, [], []
    fills = sum((factor.read(directory/(name+"-lines.csv")) for name in ("long", "factor")), [])
    for mode in clocks.MODES:
        rows = cm.calibration(root/mode, directory)
        attach(rows, fills)
        choices, ranking = calibrate(rows)
        sweep.extend(dict(mode=mode, **r) for r in ranking)
        for choice in choices.values():
            choice["costs"] = cm.train(root/mode, rows, choice, True)
        models[mode] = choices
    replay.write(directory/"geometry.csv", sweep)
    (directory/"miss-models.json").write_text(json.dumps(models, indent=2)+"\n", encoding="utf8")

    predictions = cm.traces(directory, "test")
    attach(predictions, factor.read(directory/"test-lines.csv"))
    runs = [(mode, root/mode, model) for mode, model in models.items()]
    if fresh:
        runs.append(("fresh", fresh, models["dynamic"]))
    for mode, d, model in runs:
        rows = measured(d, predictions)
        raw = {x["index"]: x[cm.TM] for x in rows}
        issue = model["diagnostic"]["wait"][HW]["issue"]
        for label, choice in model.items():
            key = choice["size"]
            changed = [cm.transform(r, choice, True) for r in rows]
            _, summary = factor.score(changed, {label: choice["costs"]})
            for r in summary:
                if not r["gl"]:
                    continue
                group = [x for x in changed if x["frame"] and x["gl"] and x["app"] == r["app"]
                         and r["role"] in ("all", x["role"])]
                actual = sum(x[HW] for x in group)
                # Signed residual after subtracting the fitted issue term.
                # Negative values indicate the issue model alone overshoots.
                residual = sum(x[cm.TM+"_hw"] - issue*raw[x["index"]] for x in group)
                scores.append(dict(mode=mode, **r, key=key, actual=actual,
                                   residual_per_miss=residual/actual if actual else None,
                                   fills=sum(x[key] for x in group) if key != HW else None,
                                   miss_wape=errors(group, key, HW) if key != HW else None,
                                   wait_wape=errors(group, cm.TM, cm.TM+"_hw")))
    replay.write(directory/"miss-scores.csv", scores)
    return scores


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("clocks", type=Path)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--fresh", type=Path)
    args = parser.parse_args()
    for r in evaluate(args.clocks, args.directory, args.fresh):
        if r["role"] == "all":
            print(r["mode"], r["app"], r["model"], r["key"],
                  *(round(r[k], 3) if r[k] is not None else "-" for k in
                    ("miss_wape", "wait_wape", "learned_wape")))
