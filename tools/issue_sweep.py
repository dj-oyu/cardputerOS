"""Validate qissue captures and summarize matched, equal-work trials."""
from statistics import median

import cache_model as cm
import clock_lab
import factor_model as factor
import lab_model as lab
import qpu_compare as replay

AXES = ("sfu_distance", "path_mask", "target", "register_pct")
LEVELS = ((3, 4, 5, 7, 10, 15), (0, 4, 8, 16, 32, 64),
          (7, 8, 9, 63, 64, 65), (0, 20, 40, 60, 80, 100))


def validate(rows, obs):
    if len(obs) != 192 or len(rows) != 192:
        raise ValueError("incomplete qissue")
    work = {}
    for i, (p, r) in enumerate(zip(rows, obs)):
        rep, case = divmod(i, 48)
        axis, level = divmod((47-case if rep%2 else case)//2, 6)
        if ((r["i"], r["axis"], r["level"], r["rep"], r["words"]) !=
                (i, axis, level, rep, p["words"]) or p["width"] != (96, 256)[i%2]
                or p["lookups"] or p["qpu_valid_cycles"] != r["qpu_valid_cycles"]
                or r["qpu_fragment_cycles"] <= 0):
            raise ValueError(f"qissue mismatch at {i}")
        if work.setdefault((axis, p["width"]), p["qpu_valid_cycles"]) != p["qpu_valid_cycles"]:
            raise ValueError("different work within an axis")


def capture(root, mode, rows):
    d = root/mode
    if (d/"qreplay.bin").read_bytes() != (root/"250/qreplay.bin").read_bytes():
        raise ValueError("different qissue program")
    for name, marker in (("issue", "qissue done=192 rc=0"),
                         ("clock", "qclocklog done=192 dropped=0 errors=0")):
        if not (d/(name+".txt")).read_text().rstrip().endswith(marker):
            raise ValueError(f"incomplete {name} log")
    clock = lab.parse(d/"clock.txt", "qclock")
    summary = clock_lab.verify(clock, mode, [("issue", 192)])
    replay.write(d/"frequencies.csv", summary)
    obs = lab.parse(d/"issue.txt", "issue")
    validate(rows, obs)
    effects = []
    train = []
    for p, r in zip(rows, obs):
        train.append(dict(p, source="issue", icache_misses=p["i4"], textured_fills=0,
                          qpu_fragment_cycles_hw=r["qpu_fragment_cycles"]))
    for a, axis in enumerate(AXES):
        for size in (96, 256):
            for level, value in enumerate(LEVELS[a]):
                ids = [i for i, r in enumerate(obs) if r["axis"] == a and r["level"] == level
                       and rows[i]["width"] == size]
                cycles = [obs[i]["qpu_fragment_cycles"] for i in ids]
                effects.append(dict(axis=axis, width=size, value=value, cycles=median(cycles),
                                    low=min(cycles), high=max(cycles),
                                    misses=median(obs[i][cm.IC] for i in ids),
                                    render_us=median(clock[i]["us"] for i in ids),
                                    valid=obs[ids[0]]["qpu_valid_cycles"]))
    replay.write(d/"effects.csv", effects)
    return train
