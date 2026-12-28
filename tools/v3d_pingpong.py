#!/usr/bin/env python3
"""Measure V3D ping-pong, serial QPU and NEON via the Cardputer Zero console.

Example: python tools/v3d_pingpong.py --workers 2 --n 65536 --runs 20
All times are device-side microseconds. No firmware or SD updates are made.
"""
import argparse
import math
import re
import statistics
import sys

OPS = ("add", "sub", "mul", "min", "max", "and", "or", "xor")
FIELDS = ("neon_us", "serial_us", "ping_us", "prep_us", "wait_us")
ROW = re.compile(
    r"op=([a-z]+) n=([0-9]+) workers=([0-9]+) batches=([0-9]+) "
    + "".join(rf"{field}=([0-9]+) " for field in FIELDS)
    + r"checked=([0-9]+)"
)


def parse_run(output, workers, n):
    """Accept one complete, verified sweep of a single workload."""
    rows = {}
    batches = None
    for line in output.strip().splitlines():
        match = ROW.fullmatch(line)
        if not match:
            raise ValueError("malformed measurement or unexpected console output")
        op, *values = match.groups()
        if op not in OPS or op in rows:
            raise ValueError(f"unknown or duplicate operation {op}")
        size, width, count, *times, checked = map(int, values)
        if (size, width, checked) != (n, workers, n):
            raise ValueError(f"{op} returned n={size}, workers={width}, checked={checked}")
        if not 1 <= count <= n or (batches is not None and batches != count):
            raise ValueError(f"{op} returned inconsistent batch count {count}")
        batches = count
        rows[op] = times
    missing = [op for op in OPS if op not in rows]
    if missing:
        raise ValueError("missing operations " + ", ".join(missing))
    return batches, rows


def collect(port, workers, n, runs):
    samples = []
    batches = None
    for i in range(1, runs + 1):
        status, output = port.run(f"v3d gltest pingpong {workers} {n}", timeout=60)
        if status:
            raise ValueError(f"run {i} failed with device status {status}")
        try:
            count, rows = parse_run(output, workers, n)
        except ValueError as exc:
            raise ValueError(f"run {i} failed: {exc}") from exc
        if batches is not None and count != batches:
            raise ValueError(f"run {i} changed batch count from {batches} to {count}")
        batches = count
        samples.append(rows)
    return batches, samples


def summary(samples):
    """Median and nearest-rank p95 per field. Ratios compare medians."""
    yield "microseconds (median/p95), ratios >1 favor ping-pong"
    yield "op  " + "".join(f"{field:>16}" for field in FIELDS) + "   neon/ping serial/ping"
    for op in OPS:
        columns = zip(*(run[op] for run in samples))
        cells = []
        medians = []
        for values in columns:
            median = statistics.median(values)
            p95 = sorted(values)[math.ceil(0.95 * len(values)) - 1]
            medians.append(median)
            cells.append(f"{median:g}/{p95}")
        neon, serial, ping = medians[:3]
        # Short vectors can complete below the microsecond timer resolution.
        ratios = [f"{t / ping:.3f}" if t and ping else "n/a" for t in (neon, serial)]
        yield f"{op:<4}" + "".join(f"{cell:>16}" for cell in cells) + "".join(
            f"{ratio:>12}" for ratio in ratios)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--workers", type=int, choices=(1, 2, 4), default=2)
    parser.add_argument("--n", type=int, default=65536, help="elements, 1 to 65536")
    parser.add_argument("--runs", type=int, default=10, help="complete sweeps (default 10)")
    args = parser.parse_args()
    if not 1 <= args.n <= 65536 or args.runs < 1:
        parser.error("expected 1 <= n <= 65536 and positive runs")

    import czterm
    try:
        port = czterm.Port(wait=10)
        try:
            batches, samples = collect(port, args.workers, args.n, args.runs)
        finally:
            port.close()
    except (czterm.CzError, OSError, ValueError) as exc:
        print(f"pingpong: {exc}", file=sys.stderr)
        return 1
    print(f"n={args.n} workers={args.workers} batches={batches} runs={args.runs}")
    for line in summary(samples):
        print(line)
    return 0


if __name__ == "__main__":
    sys.exit(main())
