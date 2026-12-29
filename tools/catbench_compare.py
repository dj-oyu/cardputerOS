"""Produce a repeated czterm batch or compare two completed ZClaw cat runs."""
import argparse
import csv
from pathlib import Path
import re
from statistics import median

TRIPLET = """catbench
@expect catbench stage=0
catbench scene
@expect catbench scene stage=0
catbench reverse
@expect catbench scene stage=0
"""
SKINS = (0, 1, 2, 5, 9)
FACE = re.compile(r"cat skin=(\d+) j=(-?\d+) vertices=(\d+) direct=(\d+) gl=(\d+) "
                  r"prep=\d+/\d+ lit=(\d+) diff=(\d+) bad=(\d+)")
SCENE = re.compile(r"scene j=(\d+) direct=(\d+) gl=(\d+) diff=(\d+)")


def read(path):
    text = path.read_text(encoding="utf8")
    if "== PASS:" not in text or "  FAIL" in text:
        raise ValueError(f"{path}: batch not successful")
    faces = [tuple(map(int, m)) for m in FACE.findall(text)]
    scenes = [tuple(map(int, m)) for m in SCENE.findall(text)]
    sets = len(scenes) // 20
    if (sets < 2 or len(scenes) != sets * 20 or len(faces) != sets * 50 or
            text.count("  | catbench scene stage=0") != sets * 2 or
            text.count("  | catbench stage=0") != sets):
        raise ValueError(f"{path}: incomplete run")
    groups = {f"skin{s}": [] for s in SKINS}
    groups.update(scene=[], reverse=[], composite=[])
    for i, (s, j, vertices, direct, gl, lit, diff, bad) in enumerate(faces):
        if (s, j) != (SKINS[(i // 10) % 5], i % 10 - 1) or not vertices or not lit:
            raise ValueError(f"{path}: unexpected face sample {i}")
        if i >= 50 and j >= 0:
            groups[f"skin{s}"].append((direct, gl, diff, bad))
    for i, (j, direct, gl, diff) in enumerate(scenes):
        if j != i % 10:
            raise ValueError(f"{path}: unexpected composite sample {i}")
        if i >= 20 and j:
            sample = (direct, gl, diff, 0)
            groups["reverse" if (i // 10) % 2 else "scene"].append(sample)
            groups["composite"].append(sample)
    return groups


def metrics(rows):
    direct, gl, diff, bad = zip(*rows)
    return dict(direct_us=median(direct), gl_us=median(gl),
                gl_over_direct=round(median(g / d for d, g in zip(direct, gl)), 5),
                max_diff=max(diff), sum_diff=sum(diff), sum_bad=sum(bad))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    cmd = ap.add_subparsers(dest="cmd", required=True)
    emit = cmd.add_parser("batch")
    emit.add_argument("file", type=Path)
    compare = cmd.add_parser("compare")
    compare.add_argument("before", type=Path)
    compare.add_argument("after", type=Path)
    compare.add_argument("--csv", type=Path, required=True)
    a = ap.parse_args()
    if a.cmd == "batch":
        batch = "# Prime both caches. Exclude this first triplet in timing comparisons.\n"
        a.file.write_bytes((batch + "version\nshcache pack-on\n" + TRIPLET * 13 + "shcache stats\n").encode())
        return
    if a.csv.resolve() in (a.before.resolve(), a.after.resolve()):
        ap.error("CSV must differ from input logs")
    results = []
    before, after = read(a.before), read(a.after)
    for name, rows in before.items():
        if len(rows) != len(after[name]):
            ap.error("run lengths differ")
        b, c = metrics(rows), metrics(after[name])
        change = round(100 * (c["gl_us"] / b["gl_us"] - 1), 2)
        result = dict(case=name, samples=len(rows), gl_change_pct=change)
        for prefix, values in (("before_", b), ("after_", c)):
            result.update({prefix + k: v for k, v in values.items()})
        results.append(result)
        print(name, b["gl_us"], "->", c["gl_us"], "us", f"{change:+.2f}%")
    with a.csv.open("w", newline="", encoding="utf8") as f:
        writer = csv.DictWriter(f, fieldnames=list(results[0]))
        writer.writeheader()
        writer.writerows(results)


if __name__ == "__main__":
    main()
