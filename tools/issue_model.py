"""Compare dynamic operand and fetch features on frozen TMU models."""
import argparse
import json
from pathlib import Path

import cache_model as cm
import clock_scores as clocks
import factor_model as factor
import miss_model as mm
import issue_sweep
import qpu_compare as replay

FEATURES = dict(jumps=16, sfu=4, raw2=4, acc1=4, serial=16)


def attach(rows, directory, names):
    data = sum((factor.read(directory/(n+"-issue.csv")) for n in names), [])
    if len(data) != len(rows):
        raise ValueError("missing issue trace")
    for r, p in zip(rows, data):
        if any(r[k] != p[k] for k in ("index", "words", "groups")) or p["r4_early"] > p["sfu"]:
            raise ValueError("incompatible issue trace")
        r.update(p)


def evaluate(root, traces, directory, fresh, sweep=None):
    frozen = json.loads((traces/"miss-models.json").read_text(encoding="utf8"))
    models, scores = {}, []
    for mode in clocks.MODES:
        rows = cm.calibration(root/mode, traces)
        names = ("long", "factor")
        mm.attach(rows, sum((factor.read(traces/(n+"-lines.csv")) for n in names), []))
        attach(rows, directory, names)
        choice = frozen[mode]["miss"]
        variants = dict(base={}, operands={k: v for k, v in FEATURES.items() if k != "serial"},
                        fetch={"serial": 16}, combined=FEATURES)
        models[mode] = {label: cm.train(root/mode, rows, choice, True, extra)
                        for label, extra in variants.items()}
        if sweep:
            new = cm.traces(sweep, "issue")
            attach(new, sweep, ("issue",))
            supplemental = issue_sweep.capture(sweep, mode, new)
            for label, extra in (("extra", {}), ("matched", FEATURES), ("paths", dict(FEATURES, r4_early=4, divergent=16))):
                models[mode][label] = cm.train(root/mode, rows, choice, True, extra, supplemental)
        if models[mode]["base"] != choice["costs"]:
            raise ValueError("different baseline fit")
    (directory/"fits.json").write_text(json.dumps(models, indent=2)+"\n", encoding="utf8")
    p = cm.traces(traces, "test")
    mm.attach(p, factor.read(traces/"test-lines.csv"))
    attach(p, directory, ("test",))
    runs = [(m, root/m, m) for m in clocks.MODES]
    if fresh:
        runs.append(("fresh", fresh, "dynamic"))
    for mode, d, fit in runs:
        rows = [cm.transform(r, frozen[fit]["miss"], True) for r in mm.measured(d, p)]
        _, summary = factor.score(rows, models[fit])
        for r in summary:
            if not r["gl"]:
                continue
            group = [x for x in rows if x["frame"] and x["gl"] and x["app"] == r["app"]
                     and r["role"] in ("all", x["role"])]
            totals = {k: sum(x[k] for x in group) for k in
                      (*FEATURES, "r4_early", "divergent", "i4", "icache_misses_hw", "branches")}
            valid = sum(x["qpu_valid_cycles_hw"] for x in group)
            scores.append(dict(mode=mode, **r, **totals, effective_ipc=valid/(4*r["cycles"]),
                               valid_wape=mm.errors(group, "qpu_valid_cycles", "qpu_valid_cycles_hw")))
    replay.write(directory/"scores.csv", scores)
    return scores


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("clocks", "traces", "directory"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--fresh", type=Path)
    parser.add_argument("--sweep", type=Path)
    args = parser.parse_args()
    for r in evaluate(args.clocks, args.traces, args.directory, args.fresh, args.sweep):
        if r["role"] == "all":
            print(r["mode"], r["app"], r["model"], round(r["learned_wape"], 3))
