"""Match qoverlap trials and isolate fetch delay during outstanding TMU reads."""
import argparse
import json
from pathlib import Path
from statistics import median

import cache_model as cm
import clock_lab
import clock_scores as clocks
import factor_model as factor
import fetch_model as fetch
import issue_model
import issue_sweep
import lab_model
import l2_model
import miss_model as mm
import qpu_compare as replay
import qpu_align


def verify_programs(data):
    programs = {}
    for i, (inputs, code) in enumerate(qpu_align.records(data)):
        rep, j = divmod(i, 48)
        case = (47-j if rep%2 else j)//2
        if code:
            programs[inputs[4]] = code
        words = programs[inputs[4]]
        submits = [pc for pc, w in enumerate(words) if w >> 60 != 14 and
                   ((w >> 38 & 63) == 56 or (w >> 32 & 63) == 56)]
        loads = [pc for pc, w in enumerate(words) if w >> 60 == 10]
        if (inputs[4] != case or len(submits) != 8 or len(loads) != 8 or
                any(b-a-1 != (2, 14, 38)[case//2%3] for a,b in zip(submits, loads))):
            raise ValueError(f"wrong TMU issue schedule at {i}")
    if len(programs) != 24:
        raise ValueError("missing overlap programs")


def proxy(r, split):
    x = fetch.proxy(r, "stagger")
    if not 0 <= r["concurrent3"] <= r["wait3"] or (not r["lookups"] and r["concurrent3"]):
        raise ValueError("invalid concurrent fetch count")
    if split:
        x["overlap"] = r["concurrent3"]/80
        x["i4"] -= x["overlap"]
    return x


def pressure(r, choice):
    # Smooth approximation to the smaller traffic stream. No HW counters.
    i, t = r["fill3"], r[choice["size"]] if r["lookups"] else 0
    return dict(r, shared=i*t/(i+t) if i+t else 0)


def capture(directory, mode, rows):
    d = directory/mode
    verify_programs((d/"qreplay.bin").read_bytes())
    if (d/"qreplay.bin").read_bytes() != (directory/"250/qreplay.bin").read_bytes():
        raise ValueError("different capture")
    for name, marker in (("overlap", "qoverlap done=192 rc=0"),
                         ("clock", "qclocklog done=192 dropped=0 errors=0")):
        if not (d/(name+".txt")).read_text().rstrip().endswith(marker):
            raise ValueError("incomplete measurement")
    times = lab_model.parse(d/"clock.txt", "qclock")
    replay.write(d/"frequencies.csv", clock_lab.verify(times, mode, [("overlap", 192)]))
    obs = lab_model.parse(d/"overlap.txt", "overlap")
    if len(obs) != 192 or len(rows) != 192:
        raise ValueError("incomplete trial")
    draws = []
    for i, (p, r, t) in enumerate(zip(rows, obs, times)):
        rep, j = divmod(i, 48)
        case = (47-j if rep%2 else j)//2
        words = (480, 512, 544, 1024)[case//6]
        stride = 16*(case%2)
        gap = (2, 14, 38)[case//2%3]
        if ((r["i"], r["rep"], r["case"], r["words"], r["stride"], r["gap"]) !=
                (i, rep, case, words, stride, gap) or p["width"] != (96, 256)[i%2]
                or p["words"] != words or p["lookups"] != 8 or not r["qpu_fragment_cycles"]):
            raise ValueError(f"bad overlap row {i}")
        draws.append(dict(p, source="overlap", gap=gap, stride=stride, render_us=t["us"],
                          **{k+"_hw": r[k] for k in ("qpu_fragment_cycles", "qpu_valid_cycles",
                             "tmu_quads", "tmu_misses", cm.IC, cm.TM, "l2_misses", "l2_hits")}))
    effects = []
    for row in draws[:48]:
        keys = ("width", "words", "stride", "gap")
        group = [r for r in draws if all(r[k] == row[k] for k in keys)]
        metrics = [k for k in row if k.endswith("_hw")] + ["render_us", "concurrent3", "wait3"]
        effects.append(dict(**{k: row[k] for k in keys}, **{k: median(r[k] for r in group) for k in metrics}))
    replay.write(d/"effects.csv", effects)
    return draws

def evaluate(root, traces, fetch_dir, sweep, directory, fresh=None, l2=None):
    frozen = json.loads((traces/"miss-models.json").read_text(encoding="utf8"))
    names = ("long", "factor")
    issue = cm.traces(sweep, "issue")
    fetch.attach(issue, fetch_dir, ("issue",))
    new = cm.traces(directory, "overlap")
    mm.attach(new, factor.read(directory/"overlap-lines.csv"))
    fetch.attach(new, directory, ("overlap",))
    out = l2 or directory
    if l2:
        l2_model.attach(issue, l2, ("issue",))
        l2_model.attach(new, l2, ("overlap",))
    fits, validation, winners, ranking = {}, [], {}, []
    for mode in clocks.MODES:
        rows = cm.calibration(root/mode, traces)
        mm.attach(rows, sum((factor.read(traces/(n+"-lines.csv")) for n in names), []))
        fetch.attach(rows, fetch_dir, names)
        choice = frozen[mode]["miss"]
        previous = issue_sweep.capture(sweep, mode, issue)
        measured = capture(directory, mode, new)
        fits[mode] = {}
        labels = ["base", "augmented", "split", "traffic", "both"]
        if l2:
            l2_model.attach(rows, l2, names)
            winners[mode], checks = l2_model.rank(measured)
            ranking.extend(dict(mode=mode, **r) for r in checks)
            labels.extend(("l2", "evictions"))
        for label in labels:
            split = label in ("split", "both", "l2", "evictions")
            traffic = label in ("traffic", "both")

            def prepare(r):
                x = proxy(r, split)
                if l2:
                    x = l2_model.features(x, winners[mode])
                return pressure(x, choice) if traffic else x

            extra = dict(issue_model.FEATURES)
            if split:
                extra["overlap"] = 64
            if label in ("l2", "evictions"):
                extra["l2"] = 64
            if label == "evictions":
                extra["displaced"] = 64
            if traffic:
                extra["shared"] = 64
            lab = [prepare(r) for r in rows]
            # The issue sweep has no TMU inputs.
            prior = [cm.transform(prepare(r), choice, False) for r in previous if r["width"] == 96]
            draws = [cm.transform(prepare(r), choice, True) for r in measured]
            if label != "base":
                prior.extend(r for r in draws if r["width"] == 96)
            costs = cm.train(root/mode, lab, choice, True, extra, prior)
            fits[mode][label] = costs
            for x in draws:
                if x["width"] == 256:
                    validation.append(dict(mode=mode, model=label, index=x["index"], words=x["words"],
                                           stride=x["stride"], gap=x["gap"], actual=x[factor.Y],
                                           prediction=fetch.predict(x, costs)))
    if l2:
        replay.write(out/"geometry.csv", ranking)
    replay.write(out/"validation.csv", validation)
    (out/"fits.json").write_text(json.dumps(fits, indent=2)+"\n", encoding="utf8")

    test = cm.traces(traces, "test")
    mm.attach(test, factor.read(traces/"test-lines.csv"))
    fetch.attach(test, fetch_dir, ("test",))
    if l2:
        l2_model.attach(test, l2, ("test",))
    runs = [(mode, root/mode, mode) for mode in clocks.MODES]
    if fresh:
        runs.append(("fresh", fresh, "dynamic"))
    if l2:
        replay.write(out/"accounting.csv", l2_model.audit(runs, directory))
    scores = []
    for mode, d, fit in runs:
        rows = mm.measured(d, test)
        if l2:
            rows = [l2_model.features(x, winners[fit]) for x in rows]
        for label, costs in fits[fit].items():
            choice = frozen[fit]["miss"]
            changed = [cm.transform(pressure(proxy(r, label in ("split", "both", "l2", "evictions")), choice),
                                    choice, True) for r in rows]
            _, summary = factor.score(changed, {label: costs})
            for r in summary:
                if r["gl"]:
                    group = [x for x in changed if x["frame"] and x["gl"] and x["app"] == r["app"]
                             and r["role"] in ("all", x["role"])]
                    if l2:
                        r.update(l2_wape=mm.errors(group, "l2", "l2_misses_hw"),
                                 hw_misses=sum(x["l2_misses_hw"] for x in group),
                                 misses=sum(x["l2"] for x in group),
                                 cross_evictions=sum(x["displaced"] for x in group))
                    scores.append(dict(mode=mode, **r, pending=sum(x["concurrent3"] for x in group),
                                       fetch_wait=sum(x["wait3"] for x in group)))
    replay.write(out/"scores.csv", scores)
    return scores


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("clocks", "traces", "fetch", "sweep", "directory"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--fresh", type=Path)
    parser.add_argument("--l2", type=Path)
    args = parser.parse_args()
    for r in evaluate(args.clocks, args.traces, args.fetch, args.sweep, args.directory, args.fresh, args.l2):
        if r["role"] in ("all", "mirror"):
            print(r["mode"], r["app"], r["role"], r["model"], round(r["learned_wape"], 3))
