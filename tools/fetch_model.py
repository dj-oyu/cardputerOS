"""Validate slice fetch hypotheses against held-out issue draws and GL passes."""
import argparse
import json
from pathlib import Path
from statistics import median

import cache_model as cm
import clock_scores as clocks
import factor_model as factor
import issue_model
import issue_sweep
import lab_model
import miss_model as mm
import qpu_compare

MODELS = ("leader", "single", "pair", "four", "stagger")


def attach(rows, directory, names):
    issue_model.attach(rows, directory, names)
    fetch = sum((factor.read(directory/(n+"-fetch.csv")) for n in names), [])
    if len(fetch) != len(rows):
        raise ValueError("missing fetch rows")
    for r, f in zip(rows, fetch):
        if any(r[k] != f[k] for k in ("index", "groups", "words")):
            raise ValueError("incompatible fetch trace")
        r.update(f)


def proxy(row, model):
    # Convert total exposed QPU wait into equivalent synchronized fills.
    # Keep raw predicted misses separate for comparison with event 21.
    if model == "leader":
        return dict(row, predicted_misses=row["i4"])
    k = MODELS.index(model)-1
    return dict(row, i4=row[f"wait{k}"]/80, predicted_misses=row[f"fill{k}"])


def predict(r, costs):
    return r["qpu_valid_cycles"] + round(sum(r[k]*v for k, v in costs.items()))


def blend_weight(first, second, target):
    # Least squares in relative cycle units, constrained to the two end points.
    if not target or len(first) != len(target) or len(second) != len(target) or min(target) <= 0:
        raise ValueError("invalid calibration pairs")
    delta = [(b-a)/y for a, b, y in zip(first, second, target)]
    norm = sum(x*x for x in delta)
    if not norm:
        return 0.0
    return min(1.0, max(0.0, sum(x*(1-a/y) for x, a, y in zip(delta, first, target))/norm))


def centered_paths(draws, calibration):
    # Compare relative differences within the equal-work path sweep. A fixed
    # offset shared by all six levels gives no information about parallelism.
    y = [x[factor.Y] for x in draws]
    ids = [i for i, x in enumerate(draws) if x["axis"] == 1]
    mean = lambda values: sum(values[i] for i in ids)/len(ids)
    scale = mean(y)
    def center(values):
        offset = mean(values)
        return [scale + values[i] - offset for i in ids]
    return blend_weight(center(calibration["single"]), center(calibration["pair"]), center(y))


def train(root, traces, directory, sweep):
    frozen = json.loads((traces/"miss-models.json").read_text(encoding="utf8"))
    names = ("long", "factor")
    new = cm.traces(sweep, "issue")
    attach(new, directory, ("issue",))
    fits, validation = {}, []
    for mode in clocks.MODES:
        d = root/mode
        rows = cm.calibration(d, traces)
        mm.attach(rows, sum((factor.read(traces/(n+"-lines.csv")) for n in names), []))
        attach(rows, directory, names)
        choice = frozen[mode]["miss"]
        extra = issue_sweep.capture(sweep, mode, new)
        obs = lab_model.parse(sweep/mode/"issue.txt", "issue")
        fits[mode] = {}
        calibration = {}
        for model in MODELS:
            lab = [proxy(r, model) for r in rows]
            draws = []
            for r, o in zip(extra, obs):
                x = proxy(r, model)
                x.update(icache_misses=x["i4"], actual_misses=o[cm.IC], axis=o["axis"], level=o["level"])
                draws.append(x)
            # No 256-wide issue samples participate in regression.
            costs = cm.train(d, lab, choice, True, issue_model.FEATURES,
                             [x for x in draws if x["width"] == 96])
            fits[mode][model] = costs
            for x in draws:
                x["prediction"] = predict(x, costs)
            calibration[model] = [x["prediction"] for x in draws if x["width"] == 96]
            for axis, name in enumerate(issue_sweep.AXES):
                for level, value in enumerate(issue_sweep.LEVELS[axis]):
                    group = [x for x in draws if x["width"] == 256 and x["axis"] == axis
                             and x["level"] == level]
                    stats = {k: median(x[k] for x in group) for k in
                             ("actual_misses", "predicted_misses", "prediction", factor.Y)}
                    validation.append(dict(mode=mode, model=model, axis=name, value=value, **stats))
        weight = centered_paths([x for x in draws if x["width"] == 96], calibration)
        fits[mode]["blend"] = {"pair_weight": weight}
        single = [x for x in validation if x["mode"] == mode and x["model"] == "single"]
        pair = [x for x in validation if x["mode"] == mode and x["model"] == "pair"]
        for a, b in zip(single, pair):
            validation.append(dict(a, model="blend", **{k: a[k]+weight*(b[k]-a[k])
                                   for k in ("prediction", "predicted_misses")}))
    qpu_compare.write(directory/"validation.csv", validation)
    (directory/"fits.json").write_text(json.dumps(fits, indent=2)+"\n", encoding="utf8")
    return fits, frozen


def evaluate(root, traces, directory, sweep, fresh=None):
    fits, frozen = train(root, traces, directory, sweep)
    p = cm.traces(traces, "test")
    mm.attach(p, factor.read(traces/"test-lines.csv"))
    attach(p, directory, ("test",))
    runs = [(m, root/m, m) for m in clocks.MODES]
    if fresh:
        runs.append(("fresh", fresh, "dynamic"))
    scores = []
    for mode, d, fit in runs:
        rows = mm.measured(d, p)
        for model, costs in fits[fit].items():
            if model == "blend":
                changed = []
                for r in rows:
                    a, b = [cm.transform(proxy(r, k), frozen[fit]["miss"], True) for k in ("single", "pair")]
                    w = costs["pair_weight"]
                    low, high = predict(a, fits[fit]["single"]), predict(b, fits[fit]["pair"])
                    changed.append(dict(a, residual=low+w*(high-low)-a["qpu_valid_cycles"],
                                        predicted_misses=(1-w)*a["predicted_misses"]+w*b["predicted_misses"]))
                costs = {"residual": 1}
            else:
                changed = [cm.transform(proxy(r, model), frozen[fit]["miss"], True) for r in rows]
            _, summary = factor.score(changed, {model: costs})
            for r in summary:
                if not r["gl"]:
                    continue
                group = [x for x in changed if x["frame"] and x["gl"] and x["app"] == r["app"]
                         and r["role"] in ("all", x["role"])]
                scores.append(dict(mode=mode, **r, miss_wape=mm.errors(group, "predicted_misses", cm.IC+"_hw")))
    qpu_compare.write(directory/"scores.csv", scores)
    return scores


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("clocks", "traces", "directory", "sweep"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--fresh", type=Path)
    args = parser.parse_args()
    for r in evaluate(args.clocks, args.traces, args.directory, args.sweep, args.fresh):
        if r["role"] == "all":
            print(r["mode"], r["app"], r["model"], round(r["learned_wape"], 3), round(r["miss_wape"], 3))
