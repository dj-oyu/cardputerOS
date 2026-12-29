"""Convert czterm batch --out logs from webgltest sweep to per-sample and summary CSVs."""
import argparse
import csv
import re
from pathlib import Path
from statistics import median


def parse(log):
    samples = {}
    key = None
    complete = False
    for line in log.read_text(encoding="utf-8").splitlines():
        body = line.removeprefix("  | ").strip()
        if body.startswith("sweep w="):
            fields = {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", body)}
            key = tuple(fields[k] for k in "w h side strips calls alu tex dirty fs".split())
            if fields["bad"] or fields["draws"] != 10 * fields["calls"] or key in samples:
                raise ValueError(f"{log}: invalid pixels, native count or repeated case: {body}")
            samples[key] = {}
        elif body.startswith("samples "):
            _, path, timer, *values = body.split()
            if len(values) != 9 or key is None or (path, timer) in samples[key]:
                raise ValueError(f"{log}: malformed timing row: {body}")
            samples[key][path, timer] = [int(v) for v in values]
        elif body.startswith("sweep hardware cases="):
            complete = body == f"sweep hardware cases={len(samples)} failed=0"
    if not complete or not samples:
        raise ValueError(f"{log}: failed or incomplete hardware sweep")
    for key, results in samples.items():
        paths = ["cpu", "hybrid", "native"]
        if key[3] == 1 and not any(key[5:7]):
            paths.append("fill")
        if set(results) != {(p, t) for p in paths for t in ("draw", "total")}:
            raise ValueError(f"{log}: missing timing rows: {key}")
    return samples


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("logs", type=Path, nargs="+", help="one log.txt per sweep")
    ap.add_argument("--out", type=Path, required=True)
    args = ap.parse_args()
    runs = [parse(log) for log in args.logs]
    if any(run.keys() != runs[0].keys() for run in runs):
        raise ValueError("case sets or shader lengths changed between runs")
    args.out.mkdir(exist_ok=True, parents=True)
    with (args.out / "samples.csv").open("w", newline="") as raw, \
            (args.out / "summary.csv").open("w", newline="") as summary:
        rw, sw = csv.writer(raw), csv.writer(summary)
        hdr = "width height covered_pixels vertices calls vec3_mul_add samplers dirty fs_words path".split()
        rw.writerow(hdr + ["set", "sample", "draw_us", "total_us"])
        sw.writerow(hdr + ["timer", "median_us", "set_min_us", "set_max_us", "p10_us", "p90_us"])
        for key, cases in runs[0].items():
            w, h, side, strips, *params = key
            for path in sorted({p for p, t in cases}):
                row = [w, h, side*side or w*h, strips*6, *params, path]
                for n, run in enumerate(runs, 1):
                    results = run[key]
                    for j, values in enumerate(zip(results[path, "draw"], results[path, "total"]), 1):
                        rw.writerow(row + [n, j, *values])
                for timer in ("draw", "total"):
                    data = [run[key][path, timer] for run in runs]
                    mids = [median(v) for v in data]
                    ordered = sorted(t for vs in data for t in vs)
                    cut = len(ordered) // 10
                    sw.writerow(row + [timer, median(mids), min(mids), max(mids),
                                       ordered[cut], ordered[-cut-1]])


if __name__ == "__main__":
    main()
