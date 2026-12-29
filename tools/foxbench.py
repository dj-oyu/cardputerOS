"""Compare Spring River Oracle/GL pairs from czterm batch --out logs.

Each log contains one foxbench invocation. All times are microseconds. For
each start, frame zero (cold) includes lazy compilation but not VM setup.
The other five frames (steady) are pooled across logs. Pass medians are
grouped by execution index, shader slot and logical target, since diffusion
runs at 24 Hz on the 30 Hz timeline. Gaps are not counted as zero-cost draws.
"""
import argparse
import csv
import re
from collections import defaultdict
from pathlib import Path
from statistics import median

STARTS = {167, 302, 603, 845, 1122, 1240, 1264, 1320, 1375, 1389, 1410, 1566, 1717}
FRAME = re.compile(r"fox s=(\d+) j=(\d+) draw=(\d+)/(\d+) copy=(\d+)/(\d+) "
                   r"hash=([\da-fA-F]+)/([\da-fA-F]+) diff=(\d+) bad=(\d+) passes=(\d+)/(\d+)")
PASS = re.compile(r"foxpass s=(\d+) j=(\d+) i=(\d+) shader=(\d+) dst=(\d+) "
                  r"us=(\d+)/(\d+) bin=(\d+)/(\d+) render=(\d+)/(\d+)")


def parse(log):
    frames, stages, closed = {}, defaultdict(list), set()
    complete = False
    full = False
    for line in log.read_text(encoding="utf-8").splitlines():
        if line.startswith("$ foxbench all"):
            full = True
        row = line.removeprefix("  | ").strip()
        if not row.startswith(("fox ", "foxpass ", "foxbench ")):
            continue
        fail = ValueError(f"{log}: invalid, mismatched or repeated measurement: {row}")
        if complete:
            raise fail
        if m := FRAME.fullmatch(row):
            start, j, a, b, c, d = map(int, m.groups()[:6])
            h, g = (int(x, 16) for x in m.groups()[6:8])
            diff, bad, n, count = map(int, m.groups()[8:])
            if (h != g or diff or bad or not 1 <= n <= 16 or n != count or
                    (start, j) in frames or start in closed or j >= 6):
                raise fail
            frames[start, j] = (n, h, a, b, c, d)
        elif m := PASS.fullmatch(row):
            start, j, i, shader, dst, *times = map(int, m.groups())
            key = start, j
            if (key not in frames or start in closed or len(stages[key]) != i or
                    not 1 <= shader <= 8 or dst > 5 or (dst == 0) != (i == frames[key][0]-1)):
                raise fail
            stages[key].append((i, shader, dst, *times))
        elif m := re.fullmatch(r"foxbench start=(\d+) stage=0", row):
            start = int(m[1])
            if start in closed or any((start, j) not in frames or
                                      len(stages[start, j]) != frames[start, j][0] for j in range(6)):
                raise fail
            closed.add(start)
        elif row == "foxbench failed=0":
            complete = True
        else:
            raise fail
    if not complete or not closed or len(frames) != 6*len(closed) or (full and closed != STARTS):
        raise ValueError(f"{log}: incomplete sweep")
    return frames, stages


def role(start, shader, dst):
    # spring.c creates picture first, then stamp, field and the two sheets.
    if dst == 0:
        return "fade" if 1386 <= start < 1393 else "present"
    if dst == 1:
        if 1200 <= start < 1373:
            return "mirror"
        return "wake" if 1373 <= start < 1393 else "landscape"
    if dst in (2, 3):
        return "stamp" if dst == 2 else "field"
    if shader == 1:
        return "diffusion"
    return "dark" if 1314 <= start < 1386 or (1386 <= start < 1393 and shader == 4) else "landscape"


def summary(out, name, keys, metrics, samples):
    with (out / f"{name}.csv").open("w", newline="") as f:
        writer = csv.writer(f)
        writer.writerow([*keys, "samples"] +
                        [col for m in metrics for col in (f"{m}_ref_us", f"{m}_gl_us", f"{m}_gl_over_ref")])
        for key, rows in sorted(samples.items()):
            mids = list(map(median, zip(*rows)))
            result = [*key, len(rows)]
            for a, b in zip(mids[::2], mids[1::2]):
                result.extend((a, b, round(b / a, 5) if a else ""))
            writer.writerow(result)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("logs", nargs="+", type=Path)
    ap.add_argument("--out", required=True, type=Path)
    args = ap.parse_args()
    runs = [parse(path) for path in args.logs]
    if len({p.resolve() for p in args.logs}) != len(runs):
        ap.error("duplicate log")
    for frames, stages in runs[1:]:
        if frames.keys() != runs[0][0].keys() or any(
                frames[k][:2] != runs[0][0][k][:2] or
                [p[:3] for p in stages[k]] != [p[:3] for p in runs[0][1][k]] for k in frames):
            ap.error("pass schedule, reference image or frame set changed between runs")
    out = args.out
    out.mkdir(exist_ok=True, parents=True)
    by_frame, by_pass = defaultdict(list), defaultdict(list)
    key = ["start_s", "phase"]
    fields = ["order", "shader", "dst", "role"]
    with (out / "frames.csv").open("w", newline="") as raw, (out / "passes.csv").open("w", newline="") as parts:
        fw, pw = csv.writer(raw), csv.writer(parts)
        hdr = ["set", *key, "frame"]
        fw.writerow(hdr + "passes hash draw_ref_us draw_gl_us copy_ref_us copy_gl_us total_ref_us total_gl_us".split())
        pw.writerow(hdr + fields + "pass_ref_us pass_gl_us bin_ref_us bin_gl_us render_ref_us render_gl_us".split())
        for run, (frames, stages) in enumerate(runs, 1):
            for (s, j), (n, h, a, b, c, d) in frames.items():
                phase = "steady" if j else "cold"
                row = [run, s, phase, j]
                values = [a, b, c, d, a+c, b+d]
                fw.writerow([*row, n, f"{h:08x}", *values])
                by_frame[s, phase].append(values)
                for i, shader, dst, *times in stages[s, j]:
                    ident = i, shader, dst, role(s, shader, dst)
                    pw.writerow([*row, *ident, *times])
                    by_pass[(s, phase, *ident)].append(times)
    summary(out, "scenes", key, ["draw", "copy", "total"], by_frame)
    summary(out, "stages", key+fields, ["pass", "bin", "render"], by_pass)
    print(f"{len(runs)} sets, {len(by_frame)//2} starts, "
          f"{sum(map(len, by_frame.values()))} matching frames, {sum(map(len, by_pass.values()))} pass pairs")


if __name__ == "__main__":
    main()
