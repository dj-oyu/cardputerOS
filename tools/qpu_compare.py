"""Pair QRP1 or QRP2 predictions with the forward or reverse qreplay batch."""
import argparse
import csv
import json
from collections import defaultdict
from pathlib import Path

import v3d_stalls

EVENTS = ("qpu_valid_cycles", "tmu_quads", "icache_misses", "qpu_tmu_wait_cycles",
          "qpu_scoreboard_wait_cycles", "qpu_fragment_cycles")
COLUMNS = ("index program width height target vertices words lookups groups dual branches".split()
           + list(EVENTS[:-1]))
FEATURES = ("groups", "icache_misses", "qpu_tmu_wait_cycles", "qpu_scoreboard_wait_cycles")


def fit(rows):
    """Fit global costs on direct frame zero only. No program or role keys."""
    train = [r for r in rows if not r["gl"] and not r["frame"]]
    if not train:
        raise ValueError("empty calibration set")
    scales = {}
    for k in FEATURES[1:]:
        predicted = sum(r[k] for r in train)
        scales[k] = sum(r[k+"_hw"] for r in train) / predicted if predicted else 1.0
    # Fit nonnegative extra fragment costs, giving equal weight to relative
    # error per pass. Correlated counters need not contribute additively.
    matrix, target = [], []
    for r in train:
        actual = r["qpu_fragment_cycles_hw"]
        if actual <= 0:
            raise ValueError("zero fragment cycles in calibration")
        matrix.append([r[k] / actual for k in FEATURES])
        target.append(1 - r["qpu_valid_cycles"] / actual)
    costs = [0.0] * len(FEATURES)
    for _ in range(100):
        for j in range(len(costs)):
            norm = sum(x[j]**2 for x in matrix)
            if not norm:
                continue
            residual = sum(x[j]*(y-sum(x[i]*c for i,c in enumerate(costs) if i != j))
                           for x,y in zip(matrix, target))
            costs[j] = max(0.0, residual / norm)
    return dict(scales=scales, costs=dict(zip(FEATURES, costs)), samples=len(train))


def estimate(row, model):
    # Consume only simulator columns. Costs are per raw feature, not
    # per scaled event. Preserve raw predictions in the original CSV.
    result = {"qpu_fragment_cycles": row["qpu_valid_cycles"] +
              round(sum(row[k]*model["costs"][k] for k in FEATURES))}
    for k in FEATURES[1:]:
        result[k] = round(row[k]*model["scales"][k])
    return result


def pair(log, predictions):
    # The shell reports both backends together after completing one full
    # sequence on each. Reconstruct actual submission order for the batch.
    commands = [line.split("   [status")[0] for line in log.read_text(encoding="utf-8").splitlines()
                if line.startswith(("$ catbench ", "$ foxbench ", "$ qreplay "))]
    commands = ["$ qreplay start" if cmd == "$ qreplay textures" else cmd for cmd in commands]
    reverse = commands == ["$ qreplay start", "$ catbench reverse stalls",
                           "$ foxbench all reverse stalls", "$ qreplay dump"]
    if not reverse and commands != ["$ qreplay start", "$ catbench scene stalls",
                                     "$ foxbench all stalls", "$ qreplay dump"]:
        raise ValueError("expected one qreplay or qreplay_reverse batch")
    rows = [(k, role, dict(zip(v3d_stalls.EVENTS, values)))
            for k, role, values in v3d_stalls.parse(log) if k[-1] == "render" and role != "mesh"]
    rows.sort(key=lambda row: (row[0][0], row[0][1], row[0][3] ^ reverse, row[0][2], row[0][4]))
    if len(rows) != len(predictions) or not rows:
        raise ValueError(f"expected {len(rows)} passes, got {len(predictions)}")
    result = []
    for index, ((key, role, counts), pred) in enumerate(zip(rows, predictions)):
        app, start, frame, gl, order, shader, dst, _ = key
        if set(pred) != set(COLUMNS) or pred["target"] not in ("0", "1"):
            raise ValueError("expected qpu_replay output")
        if int(pred["index"]) != index or bool(int(pred["target"])) != (bool(dst) if app == "fox" else role == "steam"):
            raise ValueError(f"pass order mismatch at {key}")
        row = dict(app=app, start=start, frame=frame, gl=gl, order=order, shader=shader, role=role)
        row.update({name: int(x) for name, x in pred.items()})
        row["qpu_fragment_cycles"] = (row["qpu_valid_cycles"] + 64*row["icache_misses"] +
                                      row["qpu_tmu_wait_cycles"] + row["qpu_scoreboard_wait_cycles"] +
                                      64*row["groups"])
        for metric in EVENTS:
            row[metric + "_hw"] = counts[metric]
        result.append(row)
    return result


def summarize(rows):
    groups = defaultdict(list)
    for r in rows:
        if not r["frame"]:
            continue
        for role in [r["role"], "all"]:
            groups[r["app"], r["gl"], role].append(r)
    for (app, gl, role), group in sorted(groups.items()):
        summary = dict(app=app, gl=gl, role=role, passes=len(group))
        for k in EVENTS:
            actual = sum(r[k+"_hw"] for r in group)
            predicted = sum(r[k] for r in group)
            absolute = sum(abs(r[k]-r[k+"_hw"]) for r in group)
            summary[k] = predicted
            summary[k+"_hw"] = actual
            summary[k+"_wape"] = round(100*absolute/actual, 3) if actual else ""
        yield summary


def write(path, rows):
    with path.open("w", newline="", encoding="utf-8") as f:
        writer = csv.DictWriter(f, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("predictions", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--fit", action="store_true", help="save model.json from direct frame zero")
    mode.add_argument("--model", type=Path, help="apply coefficients from a separate run")
    args = parser.parse_args()
    with args.predictions.open(encoding="utf-8") as f:
        pairs = pair(args.log, list(csv.DictReader(f)))
    args.out.mkdir(parents=True, exist_ok=True)
    write(args.out/"passes.csv", pairs)
    write(args.out/"summary.csv", list(summarize(pairs)))
    print(f"{len(pairs)} fullscreen passes matched, frame zero excluded from summary")
    if args.fit:
        model = fit(pairs)
        # Diagnostic cross-validation only. Withhold every program in a
        # role, including any other uses under a different pass name.
        model["without"] = {}
        for role in sorted({r["role"] for r in pairs if r["frame"]}):
            held = {r["program"] for r in pairs if r["role"] == role}
            rest = [r for r in pairs if r["program"] not in held]
            if any(not r["gl"] and not r["frame"] for r in rest):
                model["without"][role] = fit(rest)
        (args.out/"model.json").write_text(json.dumps(model, indent=2)+"\n", encoding="utf-8")
    if args.model:
        model = json.loads(args.model.read_text(encoding="utf-8"))
        adjusted = [{**r, **estimate(r, model)} for r in pairs]
        write(args.out/"adjusted.csv", adjusted)
        write(args.out/"adjusted_summary.csv", list(summarize(adjusted)))
        withheld = [{**r, **estimate(r, model["without"][r["role"]])}
                    for r in pairs if r["frame"] and r["role"] in model.get("without", {})]
        if withheld:
            write(args.out/"withheld_summary.csv", list(summarize(withheld)))
