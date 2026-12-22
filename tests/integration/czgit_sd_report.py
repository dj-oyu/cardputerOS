"""Summarize gitmeter ... sd output without touching a device."""
from argparse import ArgumentParser
from collections import defaultdict
import json
import math
from pathlib import Path
import statistics


def report(log):
    samples = defaultdict(list)
    pending = None
    previous = first = None
    # Older logs contain only SD. New logs pair it with cumulative SQLite
    # byte counts and the FatFs metadata window (512-byte sectors).
    fields = ("db", "journal", "syncs", "truncates", "meta_sectors")
    io = last_io = None
    done = False
    for line in log.splitlines():
        if line.startswith("MEASURE "):
            assert pending is None and previous
            _, name, us, size = line.split()
            pending = name, int(us), int(size)
        elif line.startswith("IO "):
            assert io is None
            io = {k: int(v) for k, v in (field.split("=") for field in line.split()[1:])}
            assert set(io) == set(fields)
        elif line.startswith("SD "):
            _, req, kib = line.split()
            current = int(req), int(kib)
            if previous:
                if pending is None:
                    name, us, size = ("first_branch" if samples["seed"] else "seed"), 0, 0
                else:
                    name, us, size = pending
                assert all(a >= b for a, b in zip(current, previous))
                samples[name].append(dict(us=us, output=size, requests=current[0]-previous[0],
                                          KiB=current[1]-previous[1]))
                assert (io is None) == (last_io is None)
                if io:
                    assert all(io[k] >= last_io[k] for k in fields)
                    samples[name][-1].update({k: io[k]-last_io[k] for k in fields})
            else:
                first = current
            last_io, io = io, None
            previous = current
            pending = None
        elif line.strip() == "METER_DONE 0":
            done = True
    assert done and previous and not pending
    assert sum(r["KiB"] for rows in samples.values() for r in rows) == previous[1]-first[1]
    assert sum(r["requests"] for rows in samples.values() for r in rows) == previous[0]-first[0]
    n = len(samples["save"])
    assert n >= 2 and all(len(samples[k]) == n for k in ("add", "commit", "status", "read"))
    assert all(len(samples[k]) == 1 for k in ("fsck", "seed", "first_branch"))
    assert len(samples["switch"]) == 12
    if "pending" in samples:
        assert all(len(samples[k]) == 1 for k in ("pending", "cached", "plan"))
        assert all(len(samples[k]) == 5 for k in ("branch", "attach", "detach", "delete",
                                                   "grep", "log", "ls", "diff"))
    # Keep the three operations paired per version, excluding creation of v0.
    rows = list(zip(samples["save"], samples["add"], samples["commit"]))[1:]
    edits = [{k: sum(op[k] for op in row) for k in ("us", "requests", "KiB") + (fields if last_io else ())} for row in rows]

    def summary(rows):
        return dict(count=len(rows), median_ms=statistics.median(r["us"] for r in rows)/1000,
                    p95_ms=sorted(r['us'] for r in rows)[math.ceil(.95*len(rows))-1]/1000,
                    total_KiB=sum(r["KiB"] for r in rows),
                    requests=sum(r["requests"] for r in rows),
                    **({k: sum(r[k] for r in rows) for k in fields} if last_io else {}))

    operations = {k: summary(v[1:] or v) for k, v in samples.items()
                  if k not in ("seed", "first_branch")}
    if "checkpoint" in samples:
        assert len(samples["checkpoint"]) == 1
        cp = samples["checkpoint"][0]
        # Account for deferred work exactly once, including WAL reset.
        operations["amortized"] = {k: (sum(r[k] for r in edits)+cp[k])/len(edits)
                                   for k in edits[0]}
    return dict(versions=n, total_KiB=previous[1]-first[1], requests=previous[0]-first[0],
                edits=summary(edits), operations=operations, samples=samples)


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    args = parser.parse_args()
    print(json.dumps(report(args.log.read_text()), indent=2))
