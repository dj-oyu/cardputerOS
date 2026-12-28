"""Summarize zcode-capacity.mjs policy and headroom experiments."""
import csv
from pathlib import Path
import re
from statistics import median, quantiles
import sys


def sessions(path, order, sweep=False):
    text = Path(path).read_text()
    assert "capacity-ok" in text
    runs = text.split("CAP ")[1:]
    expected = [(k, n) for n in ((600,) if sweep else (60, 600)) for k in order]
    assert len(runs) == len(expected)
    for part, key in zip(runs, expected):
        k, n, us, a, b, live, peak, count = map(int, part.splitlines()[0].split())
        extra = ()
        if sweep:
            allowance, added, total = map(int, part.splitlines()[1].split()[1:])
            assert k in (1, 3) and (k == 3 or allowance == 0)
            k = allowance if k == 3 else None
            extra = added, total / n
        assert (k, n) == key and 0 < live <= peak and us > 0
        assert re.search(r"oxide end peak=\d+ live=0\b", part)
        events = [tuple(map(int, x.split())) for x in re.findall("^EV (.*)", part, re.M)]
        assert len(events) == count < 1024
        yield key, (us, a, b, live, peak, *extra), events


def sweep_stats(detail, *logs):
    row = [0, 1, 7, 2, 6, 3, 5, 4]
    thresholds = [*range(0, 49, 8), None]
    order = [thresholds[(i+j) % 8] for i in range(8) for j in row]
    stats = {}
    samples = {k: [] for k in order[:8]}
    for (k, _), data, events in sessions(detail, order[:8], True):
        gc = sum(e[1] == 1 for e in events)
        assert gc == sum(e[1] == 5 for e in events) > 0
        moves = [e for e in events if e[1] in (6, 7) and e[4] != e[5]]
        stats[k] = (data[5], gc, sum(e[1] == 9 for e in events), len(moves),
                    max((e[0] for e in moves), default=0))
    for path in logs:
        for (k, _), data, events in sessions(path, order, True):
            assert not events and data[5] == stats[k][0]
            samples[k].append(data)
    out = csv.writer(sys.stdout, lineterminator="\n")
    out.writerow("threshold_KiB samples median_us q1_us q3_us mean_live_B final_B peak_B added_B gc pre_gc moves last_move_request".split())
    for k in thresholds:
        us, _, _, live, peak, _, mean = zip(*samples[k])
        q1, _, q3 = quantiles(us, method="inclusive")
        out.writerow([k if k is not None else "normal", len(us), median(us), q1, q3,
                      round(median(mean)), median(live), median(peak), *stats[k]])


def resize_stats(detail, *logs, epoch=False):
    if epoch:
        modes = {8: "always_shrink", 9: "always_keep", 0: "move_shrink", 1: "move_keep"}
    else:
        modes = {4: "copy_shrink", 5: "copy_keep", 0: "resize_shrink", 1: "resize_keep"}
    runs = iter(Path(detail).read_text().split("CAP ")[1:])
    stats = {}
    for key, _, events in sessions(detail, modes):
        gc = sum(e[1] == 1 for e in events)
        assert gc == sum(e[1] == 5 for e in events) > 0
        counts = []
        for kind in (6, 7):
            for grow in (True, False):
                changes = [e for e in events if e[1] == kind and (e[2] < e[3]) == grow]
                counts.extend([len(changes), sum(e[4] != e[5] for e in changes)])
        if epoch:
            # Edited XHono fixture, five Context property loads.
            guards = re.findall(
                r"GUARD row=564 ic=(\d+) attempts=(\d+) hits=(\d+) cold=(\d+) epoch=(\d+) shape=(\d+) other=(\d+)",
                next(runs))
            assert len(guards) == 5 and {int(g[0]) for g in guards} == {0, 1, 3, 4, 5}
            for _, attempts, *outcomes in guards:
                assert int(attempts) == key[1] == sum(map(int, outcomes))
            counts.extend(sum(map(int, col)) for col in list(zip(*guards))[1:])
        stats[key] = gc, *counts
    samples = {key: [] for key in stats}
    order = [list(modes)["ABCD".index(c)] for c in "ABDCBCADCDBADACB"]
    for path in logs:
        for key, data, events in sessions(path, order):
            assert not events
            samples[key].append(data)
    out = csv.writer(sys.stdout, lineterminator="\n")
    fields = "policy requests samples median_us q1_us q3_us final_B peak_B gc header_grow moved_hg header_shrink moved_hs value_grow moved_vg value_shrink moved_vs"
    if epoch:
        fields += " attempts hits cold epoch shape other"
    out.writerow(fields.split())
    for (k, n), rows in samples.items():
        us, _, _, live, peak = zip(*rows)
        q1, _, q3 = quantiles(us, method="inclusive")
        out.writerow([modes[k], n, len(us), median(us), q1, q3, median(live), median(peak), *stats[k, n]])


def main(detail, *logs):
    stats = {}
    for key, _, events in sessions(detail, range(4)):
        gc = sum(e[1] == 1 for e in events)
        assert gc == sum(e[1] == 5 for e in events) > 0
        pre = [e for e in events if e[1] == 9]
        moves = sum(e[1] in (6, 7) and e[4] != e[5] for e in events)
        stats[key] = gc, len(pre), sum(e[3] == 0 for e in pre), moves
    samples = {key: [] for key in stats}
    for path in logs:
        for key, data, events in sessions(path, list(map("ABCD".index, "ABDCBCADCDBADACB"))):
            assert not events
            samples[key].append(data)
    out = csv.writer(sys.stdout, lineterminator="\n")
    out.writerow("policy requests samples median_us bytes30 bytes60 final_bytes peak_bytes gc predicted cleared moves".split())
    for (k, n), rows in samples.items():
        out.writerow(["ABCD"[k], n, len(rows), *map(median, zip(*rows)), *stats[k, n]])


if __name__ == "__main__":
    if len(sys.argv) < 3 or (sys.argv[1].startswith("--") and len(sys.argv) < 4):
        raise SystemExit("usage: capacity-stats.py [--room|--resize|--epoch] detail.log timing.log [timing.log ...]")
    if sys.argv[1] in ("--resize", "--epoch"):
        resize_stats(*sys.argv[2:], epoch=sys.argv[1] == "--epoch")
    elif sys.argv[1] == "--room":
        sweep_stats(*sys.argv[2:])
    else:
        main(*sys.argv[1:])
