"""Texture-free instruction footprint checks and held-out L2 evaluation."""
import argparse
from pathlib import Path
from statistics import median

import clock_lab
import clock_scores
import factor_model
import l2_model
import lab_model
import qpu_compare

SIZES = (1920, 2040, 2048, 2056, 2112, 2232, 2408, 2560, 2918, 3248, 3584, 4096)
PATHS = ("straight", "fixed", "alternate")
COUNT = len(SIZES)*len(PATHS)*2*4


def validate(i, p, r):
    rep, j = divmod(i, COUNT//4)
    case = (COUNT//4-1-j if rep%2 else j)//2
    words, path = SIZES[case//3], case%3
    issued = words - (words//32*8+8 if path else 0)
    w, h = ((96, 64), (256, 128))[i%2]
    if ((r["i"], r["case"], r["rep"], r["words"], r["path"]) != (i, case, rep, words, path)
            or (p["index"], p["program"], p["words"], p["width"], p["height"]) != (i, case, words, w, h)
            or p["lookups"] or p["texture_reads"] or r["tmu_misses"] or r["tmu_quads"]
            or r["qpu_tmu_wait_cycles"] or p["branches"] != (2*p["groups"] if path else 0)
            or p["qpu_valid_cycles"] != 4*issued*p["groups"]
            or p["qpu_valid_cycles"] != r["qpu_valid_cycles"] or not r["qpu_fragment_cycles"]):
        raise ValueError(f"invalid fetch trial {i}")


def capture(root, mode):
    d = root/mode
    if (d/"qreplay.bin").read_bytes() != (root/"250/qreplay.bin").read_bytes():
        raise ValueError("different replay")
    for name, marker in (("fetch", f"qfetch done={COUNT} rc=0"),
                         ("clock", f"qclocklog done={COUNT} dropped=0 errors=0")):
        if not (d/(name+".txt")).read_text().rstrip().endswith(marker):
            raise ValueError(f"incomplete {name} capture")
    times = lab_model.parse(d/"clock.txt", "qclock")
    qpu_compare.write(d/"frequencies.csv", clock_lab.verify(times, mode, [("fetch", COUNT)]))
    obs = lab_model.parse(d/"fetch.txt", "fetch")
    sim = factor_model.read(root/"fetch.csv")
    if any(len(x) != COUNT for x in (obs, sim)):
        raise ValueError("missing trials")
    l2_model.attach(sim, root, ("fetch",), check_code=False)
    for i, (p, r, t) in enumerate(zip(sim, obs, times)):
        validate(i, p, r)
        p.update(path=PATHS[r["path"]], render_us=t["us"], **{k+"_hw": v for k,v in r.items()})
    return sim, l2_model.accounting(obs, mode)


def evaluate(root):
    ranking, checks, winners, paths = [], [], {}, []
    for mode in clock_scores.MODES:
        rows, check = capture(root, mode)
        checks.append(check)
        k, scores = l2_model.rank(rows)
        ranking.extend(dict(mode=mode, **x) for x in scores)
        path_rows(rows, root, "fetch")
        selected, table = select_paths(rows)
        paths.extend(dict(mode=mode, **x) for x in table)
        winners[mode] = selected
        effects = []
        for r in rows[:COUNT//4]:
            key = ("width", "words", "path")
            group = [x for x in rows if all(x[f] == r[f] for f in key)]
            stats = {f: median(x[f] for x in group) for f in ("qpu_fragment_cycles_hw", "render_us",
                     "icache_misses_hw", "uniform_misses_hw", "l2_misses_hw", "qpu_valid_cycles_hw")}
            effects.append(dict(**{f:r[f] for f in key}, **stats, old=l2_model.misses(r, 10),
                                serial=l2_model.misses(r, k), predicted=r[selected]))
        qpu_compare.write(root/mode/"effects.csv", effects)
    qpu_compare.write(root/"geometry.csv", ranking)
    qpu_compare.write(root/"paths.csv", paths)
    qpu_compare.write(root/"accounting.csv", checks)
    return winners



def path_rows(rows, root, name):
    traces = factor_model.read(root/(name+"-paths.csv"))
    if len(rows) != len(traces):
        raise ValueError("incomplete instruction paths")
    for r, p in zip(rows, traces):
        if any(r[k] != p[k] for k in ("index", "groups", "words", "lookups")):
            raise ValueError("different instruction paths")
        r.update(p)


def select_paths(rows):
    def score(k, width):
        group = [r for r in rows if r["width"] == width]
        return 100*sum(abs(r[k]-r["l2_misses_hw"]) for r in group)/sum(r["l2_misses_hw"] for r in group)
    fit = {f"ways{w}":score(f"ways{w}", 96) for w in (1, 2, 4, 8)}
    best = min(fit, key=fit.get)
    return best, [dict(key=k, fit=v, validation=score(k, 256), selected=k == best) for k,v in fit.items()]

def avatars(root, build, winners):
    """Apply the new estimate only to texture-free passes. Freeze cycle costs."""
    import json
    import cache_model as cm
    import fetch_model
    import miss_model as mm
    import overlap_model

    traces = build/"misses"
    captures = build/"overlap2"
    costs = json.loads((build/"l2/fits.json").read_text())
    choices = json.loads((traces/"miss-models.json").read_text())
    test = cm.traces(traces, "test")
    mm.attach(test, factor_model.read(traces/"test-lines.csv"))
    fetch_model.attach(test, captures/"fetch", ("test",))
    l2_model.attach(test, build/"l2", ("test",))
    path_rows(test, root, "test")
    scores, passes = [], []
    for mode in (*clock_scores.MODES, "fresh"):
        fit = "dynamic" if mode == "fresh" else mode
        d = captures/"fresh" if mode == "fresh" else build/"clocks"/mode
        raw = mm.measured(d, test)
        for label in ("previous", "merged"):
            rows = []
            for r in raw:
                x = l2_model.features(overlap_model.proxy(r, True), 10)
                if label == "merged" and not r["lookups"]:
                    x["l2"] = r[winners[fit]]
                rows.append(cm.transform(x, choices[fit]["miss"], True))
            _, summary = factor_model.score(rows, {label: costs[fit]["evictions"]})
            for r in summary:
                if not r["gl"]:
                    continue
                group = [x for x in rows if x["gl"] and x["frame"] and x["app"] == r["app"]
                         and r["role"] in ("all", x["role"])]
                scores.append(dict(mode=mode, **r, l2_wape=mm.errors(group, "l2", "l2_misses_hw"),
                                   actual=sum(x["l2_misses_hw"] for x in group),
                                   predicted=sum(x["l2"] for x in group)))
            for x in rows:
                if x["gl"] and x["frame"] and not x["lookups"]:
                    passes.append(dict(mode=mode, model=label, start=x["start"], frame=x["frame"],
                                       role=x["role"], words=x["words"], actual=x["l2_misses_hw"],
                                       predicted=x["l2"]))
    qpu_compare.write(root/"scores.csv", scores)
    qpu_compare.write(root/"passes.csv", passes)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("--build", type=Path, help="also score existing app captures")
    args = parser.parse_args()
    selected = evaluate(args.root)
    print(selected)
    if args.build:
        avatars(args.root, args.build, selected)
