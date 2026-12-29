"""Sweep TMU line width and capacity independently on QRP2 replays."""
import argparse
import json
from pathlib import Path

import cache_model as cm
import clock_scores as clocks
import factor_model as factor
import qpu_compare as replay

GRID = tuple(f"b{b}k{k}" for b in (32, 64, 128, 256) for k in (4, 8, 16, 32))
CONTROLS = ("rowmajor", "merged", "fixed128", "nearest")


def attach(rows, fills):
    if len(rows) != len(fills):
        raise ValueError("missing line sweep")
    for r, p in zip(rows, fills):
        if any(r[k] != p[k] for k in ("index", "groups", "words")) or r["t128"] != p["b64k8"]:
            raise ValueError("line sweep differs from reference replay")
        r.update({k: p[k] for k in GRID + CONTROLS})


def legacy(rows, directory, names):
    traces = sum((cm.traces(directory, name) for name in names), [])
    if len(rows) != len(traces):
        raise ValueError("missing normalized traces")
    for r, p in zip(rows, traces):
        if any(r[k] != p[k] for k in (*replay.COLUMNS, "cells", "index", "i4")):
            raise ValueError("different normalized program")
        r.update(uv64=p["t64"], uv128=p["t128"])


def calibrate(rows):
    small, large = ([r for r in rows if r["width"] == w and r["lookups"]] for w in (96, 256))
    choices = {}
    for key in GRID + CONTROLS + (("uv64", "uv128") if "uv64" in rows[0] else ()):
        a, b = cm.fit_wait(small, key)
        choices[key] = dict(ways="i4", size=key, wait={key: dict(issue=a, fill=b)},
                            fit=cm.error(small, "tmu_hw", lambda r: a*r[cm.TM]+b*r[key]))
    winner = min(GRID, key=lambda k: choices[k]["fit"])
    for key, choice in choices.items():
        choice["selected"] = key == winner
        choice["validation"] = cm.error(large, "tmu_hw", lambda r: cm.transform(r, choice, True)[cm.TM])
    return choices


def evaluate(root, directory, fresh=None, normalized=None):
    fills = sum((factor.read(directory/(name+"-lines.csv")) for name in ("long", "factor")), [])
    models = {}
    for mode in clocks.MODES:
        rows = cm.calibration(root/mode, directory)
        attach(rows, fills)
        if normalized:
            legacy(rows, normalized, ("long", "factor"))
        models[mode] = calibrate(rows)
        for choice in models[mode].values():
            choice["costs"] = cm.train(root/mode, rows, choice, True)
    (directory/"models.json").write_text(json.dumps(models, indent=2)+"\n", encoding="utf8")

    predictions = cm.traces(directory, "test")
    attach(predictions, factor.read(directory/"test-lines.csv"))
    if normalized:
        legacy(predictions, normalized, ("test",))
    runs = [(mode, root/mode, model) for mode, model in models.items()]
    if fresh is not None:
        runs.append(("fresh", fresh, models["dynamic"]))
    scores = []
    for mode, d, model in runs:
        rows = clocks.capture(d)
        if len(rows) != len(predictions):
            raise ValueError("missing avatar traces")
        for r, p in zip(rows, predictions):
            if any(r[k] != p[k] for k in (*replay.COLUMNS, "cells")):
                raise ValueError("different avatar program")
            r.update(p)
        for key, choice in model.items():
            changed = [cm.transform(r, choice, True) for r in rows]
            _, summary = factor.score(changed, {key: choice["costs"]})
            events = {(e["app"], e["role"]): e for e in cm.avatar_events(rows, mode, choice)
                      if e["event"] == cm.TM}
            for r in summary:
                if r["gl"]:
                    event = events.get((r["app"], r["role"]), {})
                    scores.append(dict(mode=mode, **r, selected=choice["selected"],
                                       fit=choice["fit"], validation=choice["validation"],
                                       tmu_wape=event.get("new_wape")))
    replay.write(directory/"scores.csv", scores)
    return scores


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("clocks", type=Path)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--fresh", type=Path)
    parser.add_argument("--normalized", type=Path)
    args = parser.parse_args()
    for r in evaluate(args.clocks, args.directory, args.fresh, args.normalized):
        if r["role"] == "all" and (r["selected"] or r["model"] == "b64k8"):
            print(r["mode"], r["app"], r["model"], round(r["tmu_wape"], 3), round(r["learned_wape"], 3))
