"""Cross-score VC4 Lab models against matched 250, 300 and dynamic captures.

Condition names identify requested settings. Verify the clock logs separately.
The optional pooled split fit reads only training.csv from each condition.
"""
import argparse
import csv
import json
import math
from collections import Counter
from pathlib import Path

import factor_model as factor
import qpu_compare as replay
import qpu_learn as learn

MODES = ("250", "300", "dynamic")
SPLIT = dict(factor.EXTRA, sparse_fills=64)
FEATURES = {"previous": set(learn.PRIOR), "refit": set(learn.PRIOR),
            "expanded": set(learn.PRIOR) | set(factor.EXTRA),
            "split": set(learn.PRIOR) | set(SPLIT)}


def load_model(d):
    model = json.loads((d/"model.json").read_text(encoding="utf8"))
    costs = model["costs"]
    if set(costs) != set(FEATURES):
        raise ValueError(f"{d}: expected four Lab models")
    for name, params in costs.items():
        if set(params) != FEATURES[name] or not all(math.isfinite(v) and v >= 0 for v in params.values()):
            raise ValueError(f"{d}: invalid {name} coefficients")
    return model


def capture(d):
    rows = learn.load(d/"validation/passes.csv")
    sim = factor.replay(d, "test")
    if len(sim) != len(rows):
        raise ValueError(f"{d}: incomplete capture")
    for r, p in zip(rows, sim):
        if any(r[k] != p[k] for k in replay.COLUMNS):
            raise ValueError(f"{d}: incompatible replay at {r['index']}")
        r.update({k: p[k] for k in factor.EXTRA})
    return rows


def signature(rows):
    # Only counter values may differ between runs.
    return [{k: v for k, v in r.items() if not k.endswith("_hw")} for r in rows]


def pooled(root, models):
    # The factor CSV has an empty sample number for the matched sweeps.
    train = []
    for mode, model in models.items():
        with (root/mode/"training.csv").open(encoding="utf8") as f:
            rows = [{k: v if k == "source" else int(v) for k, v in r.items() if k != "sample"}
                    for r in csv.DictReader(f)]
        sizes = Counter(r["source"] for r in rows)
        if not rows or sizes != model["samples"] or any(r[learn.Y] <= 0 for r in rows):
            raise ValueError(f"{mode}: incomplete training data")
        for r in rows:
            # Preserve the original total weight of three and penalty.
            r["weight"] = 3 / (len(models)*len(sizes)*sizes[r["source"]])
            train.append(factor.split_fills(r))
    return learn.regress(train, "ridge", .01, lambda r: r["weight"], SPLIT)


def evaluate(root, frozen=None):
    models = {mode: load_model(root/mode) for mode in MODES}
    costs = {mode: m["costs"] for mode, m in models.items()}
    if frozen is not None:
        costs["frozen"] = load_model(frozen)["costs"]
    if all((root/mode/"training.csv").is_file() for mode in MODES):
        costs["pooled"] = {"split": pooled(root, models)}

    scores, errors = [], []
    reference = None
    for test in MODES:
        rows = capture(root/test)
        inputs = signature(rows)
        if reference is not None and inputs != reference:
            raise ValueError(f"{test}: different avatar workload")
        reference = inputs
        for train, params in costs.items():
            passes, summary = factor.score(rows, params)
            scores.extend(dict(train=train, test=test, **r) for r in summary)
            errors.extend(dict(train=train, test=test, **r) for r in passes)

    if "pooled" in costs:
        (root/"pooled.json").write_text(json.dumps(costs["pooled"], indent=2)+"\n", encoding="utf8")
    replay.write(root/"scores.csv", scores)
    replay.write(root/"errors.csv", errors)
    return scores


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--frozen", type=Path, help="previous factor model directory")
    args = parser.parse_args()
    print("train test model app GL_WAPE_pct")
    for row in evaluate(args.directory, args.frozen):
        if row["gl"] and row["role"] == "all":
            print(row["train"], row["test"], row["model"], row["app"],
                  f"{row['learned_wape']:.3f}")
