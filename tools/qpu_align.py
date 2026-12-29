"""Verify prefix-only QRP2 changes and compare steady GL render costs."""
import argparse
from collections import defaultdict
from pathlib import Path
import re
import struct

import clock_lab
import lab_model
import qpu_compare
import qpu_trace
import v3d_stalls

NOP = (1 << 60) | sum(39 << shift for shift in (38, 32, 18, 12))


def records(data):
    qpu_trace.unpack(data)
    at = 16
    while at < len(data):
        w, h, dst, vertices, program, n, u, t = struct.unpack_from("<8I", data, at)
        at += 32
        code = struct.unpack_from(f"<{n}Q", data, at)
        at += n*8
        end = at+4*u+8*t
        yield (w, h, dst, vertices, program, u, t, data[at:end]), code
        at = end


def verify(reference, data, pad):
    observed = list(records(data))
    if len(reference) != len(observed):
        raise ValueError("draw count mismatch")
    for i, ((inputs, code), (other, actual)) in enumerate(zip(reference, observed)):
        prefix = (NOP,)*pad if any(w >> 60 == 15 for w in code) else ()
        if inputs != other or actual != prefix + code:
            raise ValueError(f"unexpected shader or input change at {i}")


def capture(d, reference):
    pad = int(d.name[1:])
    verify(reference, (d/"qreplay.bin").read_bytes(), pad)
    request = (d/"request/log.txt").read_text()
    log = d/"log.txt"
    text = log.read_text()
    if (f"qalign pad={pad}" not in request or "== PASS:" not in text
            or re.findall(r"scene j=\d+ .*?diff=(\d+)", text) != ["0"]*10):
        raise ValueError(f"failed run {d}")
    clock = d/"clock.txt"
    if not clock.read_text().rstrip().endswith("qclocklog done=442 dropped=0 errors=0"):
        raise ValueError("missing clock samples")
    times = lab_model.parse(clock, "qclock")
    clock_lab.verify(times, "300", clock_lab.PHASES[-2:])
    draws = [(key, role, events) for key, role, events in v3d_stalls.parse(log)
             if key[-1] == "render"]
    draws.sort(key=lambda item: (item[0][0], item[0][1], 1-item[0][3], item[0][2], item[0][4]))
    if len(draws) != len(times):
        raise ValueError("clock count mismatch")
    groups = defaultdict(list)
    for ((app, start, frame, gl, order, shader, dst, phase), role, events), timing in zip(draws, times):
        if gl and frame and role != "mesh":
            for name in (role, "all"):
                groups[app, name].append(dict(zip(v3d_stalls.EVENTS, events), us=timing["us"]))
    return {k: {field: sum(x[field] for x in group) for field in group[0]}
            for k, group in groups.items()}


def evaluate(root, names):
    reference = list(records((root/"p0/qreplay.bin").read_bytes()))
    baseline = capture(root/"p0", reference)
    rows = []
    for name in names:
        results = capture(root/name, reference)
        if results.keys() != baseline.keys():
            raise ValueError("unmatched roles")
        for (app, role), metrics in sorted(results.items()):
            base = baseline[app, role]
            rows.append(dict(run=name, app=app, role=role, **metrics,
                             cycles_pct=100*(metrics["qpu_fragment_cycles"]/base["qpu_fragment_cycles"]-1),
                             us_pct=100*(metrics["us"]/base["us"]-1)))
    qpu_compare.write(root/"alignment.csv", rows)
    return rows


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("runs", nargs="*")
    args = parser.parse_args()
    for r in evaluate(args.root, args.runs or [f"p{i}" for i in range(8)]+["r0"]):
        if r["role"] in ("all", "mirror", "landscape"):
            print(r["run"], r["app"], r["role"], round(r["cycles_pct"], 3), round(r["us_pct"], 3))
